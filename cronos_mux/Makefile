CC      = cc
CFLAGS  = -Wall -Wextra -std=c11 -D_GNU_SOURCE -g
LDLIBS  = -lutil

all: mux muxd

mux: client.c common.c mux.h
	$(CC) $(CFLAGS) -o mux client.c common.c $(LDLIBS)

muxd: daemon.c tasks.c panes.c common.c mux.h tasks.h panes.h
	$(CC) $(CFLAGS) -o muxd daemon.c tasks.c panes.c common.c $(LDLIBS) -lvterm

clean:
	rm -f mux muxd

test-tasks: all
	python3 tests/named_tasks.py

test-panes: all
	python3 tests/split_panes.py

.PHONY: all clean test-tasks test-panes
