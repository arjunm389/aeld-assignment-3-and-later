CC = $(CROSS_COMPILE)gcc
CFLAGS = -g -Wall -Werror -pthread

.PHONY: all default clean

all: aesdsocket

default: all

aesdsocket: aesdsocket.c
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

clean:
	rm -f aesdsocket
