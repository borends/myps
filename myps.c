#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <ctype.h>
#include <unistd.h>
#include <signal.h>

typedef struct {
    int pid;
    int ppid;
    char state;
    long rss;
    double cpu;
    char name[64];
    char cmd[256];
} Proc;

static volatile sig_atomic_t stop_flag = 0;
static const char *progname;
static int sort_mode = 0;

static void on_sigint(int sig)
{
    (void)sig;
    stop_flag = 1;
}

static void usage(void)
{
    fprintf(stderr, "Usage: %s [-s STATES] [-p PID] [-t] [-w SEC] [-r] [-c]\n", progname);
}

static int is_number(const char *s)
{
    if (!*s)
        return 0;
    while (*s) {
        if (!isdigit((unsigned char)*s))
            return 0;
        s++;
    }
    return 1;
}

static int cmp_pid(const void *a, const void *b)
{
    const Proc *pa = a;
    const Proc *pb = b;
    return pa->pid - pb->pid;
}

static int cmp_sort(const void *a, const void *b)
{
    const Proc *pa = a;
    const Proc *pb = b;
    if (sort_mode == 1 && pa->rss != pb->rss)
        return pa->rss < pb->rss ? 1 : -1;
    if (sort_mode == 2 && pa->cpu != pb->cpu)
        return pa->cpu < pb->cpu ? 1 : -1;
    if (pa->pid != pb->pid)
        return pa->pid < pb->pid ? -1 : 1;
    return 0;
}

static int find_pid(Proc *a, int n, int pid)
{
    for (int i = 0; i < n; i++) {
        if (a[i].pid == pid)
            return i;
    }
    return -1;
}

static int read_status(Proc *p)
{
    char path[64];
    char line[512];
    FILE *f;

    snprintf(path, sizeof(path), "/proc/%d/status", p->pid);
    f = fopen(path, "r");
    if (!f)
        return -1;

    p->ppid = 0;
    p->rss = 0;
    p->state = '?';
    p->name[0] = '\0';

    while (fgets(line, sizeof(line), f)) {
        char *v;
        if (strncmp(line, "Name:", 5) == 0) {
            v = line + 5;
            while (*v == ' ' || *v == '\t')
                v++;
            v[strcspn(v, "\r\n")] = '\0';
            snprintf(p->name, sizeof(p->name), "%s", v);
        } else if (strncmp(line, "State:", 6) == 0) {
            v = line + 6;
            while (*v == ' ' || *v == '\t')
                v++;
            if (*v)
                p->state = *v;
        } else if (strncmp(line, "PPid:", 5) == 0) {
            p->ppid = atoi(line + 5);
        } else if (strncmp(line, "VmRSS:", 6) == 0) {
            p->rss = strtol(line + 6, NULL, 10);
        }
    }
    fclose(f);

    if (p->name[0] == '\0')
        snprintf(p->name, sizeof(p->name), "?");
    return 0;
}

static void read_cmd(Proc *p)
{
    char path[64];
    char buf[256];
    size_t n = 0;
    FILE *f;

    snprintf(path, sizeof(path), "/proc/%d/cmdline", p->pid);
    f = fopen(path, "rb");
    if (f) {
        n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
    }

    if (n == 0) {

        snprintf(p->cmd, sizeof(p->cmd), "[%s]", p->name);
    } else {
        for (size_t i = 0; i < n; i++) {
            if (buf[i] == '\0' || buf[i] == '\n')
                buf[i] = ' ';
        }
        while (n > 0 && buf[n - 1] == ' ')
            n--;
        buf[n] = '\0';
        if (n == 0)
            snprintf(p->cmd, sizeof(p->cmd), "[%s]", p->name);
        else
            snprintf(p->cmd, sizeof(p->cmd), "%s", buf);
    }

    if (strlen(p->cmd) > 60)
        p->cmd[60] = '\0';
}

static double read_uptime(void)
{
    FILE *f = fopen("/proc/uptime", "r");
    double up = 0;
    if (f) {
        if (fscanf(f, "%lf", &up) != 1)
            up = 0;
        fclose(f);
    }
    return up;
}

static void read_cpu(Proc *p, double uptime)
{
    char path[64];
    char line[1024];
    char *close_paren;
    char *tok;
    int field = 3;
    unsigned long long utime = 0, stime = 0, start = 0;
    long hz;
    double elapsed;
    FILE *f;

    p->cpu = 0;
    snprintf(path, sizeof(path), "/proc/%d/stat", p->pid);
    f = fopen(path, "r");
    if (!f)
        return;
    if (!fgets(line, sizeof(line), f)) {
        fclose(f);
        return;
    }
    fclose(f);

    close_paren = strrchr(line, ')');
    if (!close_paren)
        return;

    tok = strtok(close_paren + 2, " \n");
    while (tok) {
        if (field == 14)
            utime = strtoull(tok, NULL, 10);
        else if (field == 15)
            stime = strtoull(tok, NULL, 10);
        else if (field == 22)
            start = strtoull(tok, NULL, 10);
        field++;
        tok = strtok(NULL, " \n");
    }

    if (uptime <= 0)
        return;
    hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0)
        hz = 100;
    elapsed = uptime - (double)start / (double)hz;
    if (elapsed <= 0.01)
        return;
    p->cpu = 100.0 * (((double)(utime + stime)) / (double)hz) / elapsed;
}

static int collect(Proc **out, int *out_n)
{
    DIR *d = opendir("/proc");
    Proc *arr = NULL;
    int n = 0;
    int cap = 0;
    struct dirent *e;

    if (!d) {
        fprintf(stderr, "myps: cannot open /proc: %s\n", strerror(errno));
        return -1;
    }

    double uptime = read_uptime();

    while ((e = readdir(d)) != NULL) {
        Proc p;
        if (!is_number(e->d_name))
            continue;
        memset(&p, 0, sizeof(p));
        p.pid = atoi(e->d_name);
        if (read_status(&p) != 0)
            continue;
        read_cmd(&p);
        read_cpu(&p, uptime);

        if (n >= cap) {
            Proc *tmp;
            cap = cap ? cap * 2 : 128;
            tmp = realloc(arr, cap * sizeof(Proc));
            if (!tmp) {
                fprintf(stderr, "myps: out of memory\n");
                free(arr);
                closedir(d);
                return -1;
            }
            arr = tmp;
        }
        arr[n++] = p;
    }
    closedir(d);

    if (n > 1)
        qsort(arr, n, sizeof(Proc), sort_mode ? cmp_sort : cmp_pid);
    *out = arr;
    *out_n = n;
    return 0;
}

static void print_table(Proc *a, int n, const char *states, int target, int has_target)
{
    int shown = 0;

    if (sort_mode == 2)
        printf("%6s %6s %s %6s %10s %-15s %s\n", "PID", "PPID", "S", "%CPU", "RSS(KiB)", "NAME", "CMD");
    else
        printf("%6s %6s %s %10s %-15s %s\n", "PID", "PPID", "S", "RSS(KiB)", "NAME", "CMD");
    for (int i = 0; i < n; i++) {
        if (has_target && a[i].pid != target)
            continue;
        if (states && !strchr(states, a[i].state))
            continue;
        if (sort_mode == 2)
            printf("%6d %6d %c %6.1f %10ld %-15s %s\n",
                   a[i].pid, a[i].ppid, a[i].state, a[i].cpu, a[i].rss, a[i].name, a[i].cmd);
        else
            printf("%6d %6d %c %10ld %-15s %s\n",
                   a[i].pid, a[i].ppid, a[i].state, a[i].rss, a[i].name, a[i].cmd);
        shown++;
    }
    printf("Total: %d\n", shown);
    fflush(stdout);
}

static void print_tree_rec(Proc *a, int n, int idx, int depth, int *visited)
{
    visited[idx] = 1;
    for (int i = 0; i < depth * 2; i++)
        putchar(' ');
    printf("%d %s", a[idx].pid, a[idx].name);
    if (a[idx].state == 'T' || a[idx].state == 'Z')
        printf(" [%c]", a[idx].state);
    printf("\n");

    for (int i = 0; i < n; i++) {
        if (!visited[i] && a[i].ppid == a[idx].pid)
            print_tree_rec(a, n, i, depth + 1, visited);
    }
}

static void print_tree(Proc *a, int n)
{
    int *visited = calloc(n ? n : 1, sizeof(int));
    if (!visited)
        return;

    for (int i = 0; i < n; i++) {
        if (visited[i])
            continue;
        if (a[i].ppid == 0 || a[i].ppid == a[i].pid ||
            find_pid(a, n, a[i].ppid) == -1)
            print_tree_rec(a, n, i, 0, visited);
    }

    for (int i = 0; i < n; i++) {
        if (!visited[i])
            print_tree_rec(a, n, i, 0, visited);
    }
    free(visited);
}

int main(int argc, char **argv)
{
    char *states = NULL;
    int target = -1;
    int has_target = 0;
    int tree = 0;
    int watch = 0;
    int opt;

    progname = argv[0];

    while ((opt = getopt(argc, argv, "s:p:tw:rc")) != -1) {
        switch (opt) {
        case 's':
            states = optarg;
            break;
        case 'p':
            has_target = 1;
            target = atoi(optarg);
            break;
        case 't':
            tree = 1;
            break;
        case 'r':
            sort_mode = 1;
            break;
        case 'c':
            sort_mode = 2;
            break;
        case 'w': {
            char *end = NULL;
            long v = strtol(optarg, &end, 10);
            if (!end || *end != '\0' || v <= 0) {
                usage();
                return 2;
            }
            watch = (int)v;
            break;
        }
        default:
            usage();
            return 2;
        }
    }
    if (optind < argc) {
        usage();
        return 2;
    }

    if (tree)
        sort_mode = 0;
    if (!tree && watch > 0) {
        signal(SIGINT, on_sigint);

        while (!stop_flag) {
            Proc *a = NULL;
            int n = 0;
            int left;

            if (collect(&a, &n) != 0)
                return 1;
            if (has_target && find_pid(a, n, target) == -1) {
                fprintf(stderr, "myps: process %d not found\n", target);
                free(a);
                return 3;
            }
            printf("\033[H\033[J");
            print_table(a, n, states, target, has_target);
            free(a);

            left = watch;
            while (left > 0 && !stop_flag) {
                int r = sleep((unsigned)left);
                if (r == 0)
                    break;
                left = r;
            }
        }
        fprintf(stderr, "bye\n");
        return 130;
    }

    {
        Proc *a = NULL;
        int n = 0;

        if (collect(&a, &n) != 0)
            return 1;

        if (tree) {
            print_tree(a, n);
            free(a);
            return 0;
        }

        if (has_target && find_pid(a, n, target) == -1) {
            fprintf(stderr, "myps: process %d not found\n", target);
            free(a);
            return 3;
        }

        print_table(a, n, states, target, has_target);
        free(a);
        return 0;
    }
}
