CC      = cc
CFLAGS  = -Wall -Wextra -std=c11 -D_GNU_SOURCE -g
LDLIBS  = -lutil

all: mux muxd

mux: client.c common.c mux.h
	$(CC) $(CFLAGS) -o mux client.c common.c $(LDLIBS)

muxd: daemon.c tasks.c common.c mux.h tasks.h
	$(CC) $(CFLAGS) -o muxd daemon.c tasks.c common.c $(LDLIBS)

clean:
	rm -f mux muxd

test-tasks: all
	python3 tests/named_tasks.py

.PHONY: all clean test-tasks
