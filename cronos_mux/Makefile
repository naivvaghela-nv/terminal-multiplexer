# Preserve the original build and binary paths for existing checkouts.
all clean test test-tasks test-panes:
	$(MAKE) -C .. BUILD_DIR=cronos_mux $@

mux muxd:
	$(MAKE) -C .. BUILD_DIR=cronos_mux cronos_mux/$@

.PHONY: all clean test test-tasks test-panes mux muxd
