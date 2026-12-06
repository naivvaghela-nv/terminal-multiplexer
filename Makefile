CC = cc
CFLAGS = -Wall -Wextra -std=c11 -D_GNU_SOURCE -g
LDLIBS = -lutil
BUILD_DIR ?= build

client_sources = src/client.c src/common.c
daemon_sources = src/daemon.c src/tasks.c src/panes.c src/common.c

all: $(BUILD_DIR)/mux $(BUILD_DIR)/muxd

$(BUILD_DIR):
	mkdir -p "$@"

$(BUILD_DIR)/mux: $(client_sources) src/mux.h | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o "$@" $(client_sources) $(LDLIBS)

$(BUILD_DIR)/muxd: $(daemon_sources) src/mux.h src/tasks.h src/panes.h | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o "$@" $(daemon_sources) $(LDLIBS) -lvterm

prototype:
	$(MAKE) -C prototype

test: test-tasks test-panes

test-tasks: all
	CRONOS_BIN_DIR="$(abspath $(BUILD_DIR))" python3 tests/named_tasks.py

test-panes: all
	CRONOS_BIN_DIR="$(abspath $(BUILD_DIR))" python3 tests/split_panes.py

clean:
	$(RM) "$(BUILD_DIR)/mux" "$(BUILD_DIR)/muxd"

.PHONY: all prototype test test-tasks test-panes clean
