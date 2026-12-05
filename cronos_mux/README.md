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

## Named background tasks

Run a command from the directory where you would normally run the build.
The client returns once the daemon has launched the task. Open another
terminal on the same machine and use the same socket to check its result.

```sh
./mux run build -- make -j4
./mux status build
./mux logs build
./mux logs build --since-last-view
./mux run build --again
```

- `status` lists all tasks. Each row shows the name, state, elapsed seconds,
  and exit code or signal. A task shows `draining` if the command has
  exited and its output pipe is still open.
- `logs` prints a snapshot of combined stdout and stderr. Each successful
  read advances a cursor shared across terminals for that task. When output
  rolls past the 64 KiB buffer, the client reports the missing byte count
  on stderr.
- `--again` runs the saved arguments in the original directory and starts
  a fresh log. A completed name can also be reused for a different command.
  Names are 1–63 ASCII letters, digits, dots, underscores, or hyphens.
- Tasks inherit the daemon's environment and read stdin from `/dev/null`.
  Pass build-specific variables explicitly, for example
  `./mux run debug -- env CFLAGS=-g make`. Use `sh -c '...'` when the
  command needs shell syntax such as a pipeline.
- Results live in daemon memory. At 64 task records, a new name reuses
  the oldest completed run's slot. A daemon restart clears the history.

If an older daemon is serving your default socket, use a fresh `MUX_SOCK`
for the updated build. Keep that setting in each terminal accessing the tasks.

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
