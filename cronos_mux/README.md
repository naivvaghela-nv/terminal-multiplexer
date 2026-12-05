# Cronos

Cronos is the base multiplexer in this repository. Each session runs one
shell in its own PTY. Detach at any time and reattach later to recover the
shell state and recent output.

## Build and run

On Linux, build with GNU Make, a C compiler, and glibc development headers.
Run these commands from `cronos_mux/`.

```sh
make
./mux create demo
```

`make` builds `mux` and `muxd`. Keep both binaries in the same directory
so the client can start the daemon automatically.

| Command | Action |
| --- | --- |
| `./mux create [name]` | Create and attach to a session. Quote names that contain spaces. |
| `./mux list` | Show active sessions and their IDs. |
| `./mux attach <id>` | Reattach to a detached session. |
| `./mux kill <id>` | Terminate a session. |

| While attached | Action |
| --- | --- |
| `Ctrl+B`, then `d` | Detach and leave the shell running. |
| `Ctrl+B`, then `k` | Terminate the current session. |
| `Ctrl+B`, then `Ctrl+B` | Pass a literal `Ctrl+B` to the shell. |

## Shell and socket

New sessions use the daemon's `SHELL` environment variable, with
`/bin/bash` as the fallback. Cronos listens on `~/.mux/mux.sock` by
default. To run a separate daemon, set `MUX_SOCK` to a different path and
use the same value for each related command. For debugging, run
`./muxd -f` in the foreground with that environment.

## Implementation

- [`client.c`](client.c) starts or connects to the daemon and relays terminal input, output, and resize events.
- [`daemon.c`](daemon.c) owns the shells and PTYs. Its `pselect()` loop handles session requests, terminal I/O, and child exits.
- [`common.c`](common.c) and [`mux.h`](mux.h) implement the shared protocol. Each frame has a one-byte type, a four-byte big-endian payload length, and a payload.

The daemon keeps a 64 KiB ring buffer for each session, including while
the client is detached. Reattaching replays raw output bytes. Full-screen
programs may need a redraw. Sessions last as long as the daemon and their
shells are running. The daemon supports up to 64 sessions and 128 client
connections, and the kill command sends `SIGKILL`.

See the [repository overview](../README.md) for the pane prototype.
