#!/bin/bash

PIDFILE=/tmp/scene.pids

launch() {
    setsid bash -c 'printf "%s\n" "$$" >> "$1"; shift; exec "$@"' \
        scene "$PIDFILE" "$@" >/dev/null 2>&1 &
    sleep 0.1
}

case $1 in
    start)
        : > "$PIDFILE"

        # Спящий процесс: S
        launch sleep 600

        # Остановленный процесс: T
        launch sleep 601
        mapfile -t pids < "$PIDFILE"
        kill -STOP "${pids[-1]}"

        # Сирота: внутренний sleep сам записывает свой PID
        setsid bash -c 'sleep 602 & echo $! >> /tmp/scene.pids' \
            >/dev/null 2>&1 &

        # Родитель будущего зомби
        launch python3 -c 'import os,time; pid=os.fork(); time.sleep(600) if pid>0 else os._exit(0)'

        # Нагрузка на CPU
        launch yes

        echo 'scene started'
        echo 'PIDs:'
        cat "$PIDFILE"
        ;;

    stop)
        while read -r p; do
            kill -CONT "$p" 2>/dev/null
            kill "$p" 2>/dev/null
        done < "$PIDFILE"

        rm -f "$PIDFILE"
        echo 'scene stopped'
        ;;

    *)
        echo 'usage: scene.sh start|stop' >&2
        exit 1
        ;;
esac
