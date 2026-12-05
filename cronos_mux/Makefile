CC      = cc
CFLAGS  = -Wall -Wextra -std=c11 -D_GNU_SOURCE -g
LDLIBS  = -lutil

all: mux muxd

mux: client.c common.c mux.h
	$(CC) $(CFLAGS) -o mux client.c common.c $(LDLIBS)

muxd: daemon.c common.c mux.h
	$(CC) $(CFLAGS) -o muxd daemon.c common.c $(LDLIBS)

clean:
	rm -f mux muxd

.PHONY: all clean
