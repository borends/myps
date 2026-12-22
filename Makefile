CC = gcc
CFLAGS = -Wall -Wextra

all: myps

myps: myps.c
	$(CC) $(CFLAGS) -o myps myps.c

clean:
	rm -f myps
