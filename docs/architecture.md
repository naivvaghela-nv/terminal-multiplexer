# How Cronos works

```text
terminal ↔ mux client ↔ Unix socket ↔ muxd daemon ↔ PTY ↔ shell
```

The daemon owns the pseudo-terminals (PTYs). Detaching closes the client
connection while the shells keep running. Reattaching opens a connection
to the same daemon and session.

## Source map

| Source | Responsibility |
| --- | --- |
| [client.c](../src/client.c) | CLI, keyboard shortcuts, raw terminal mode, and resize events |
| [daemon.c](../src/daemon.c) | Socket connections, session lifetime, and the event loop |
| [panes.c](../src/panes.c) | Shell PTYs, split layout, input focus, and screen rendering with libvterm |
| [tasks.c](../src/tasks.c) | Named background commands, output capture, and exit status |
| [common.c](../src/common.c) and [mux.h](../src/mux.h) | Message framing, socket paths, and bounded output history |

## Session and task state

The client and daemon use one ordered connection for control messages and
terminal data. Each frame starts with a one-byte type and a four-byte
big-endian payload length. The daemon uses `pselect()` to wait for socket
traffic, PTY activity, and child process events.

Before the first split, the daemon keeps a 64 KiB ring of raw output for
reattachment. The first split initializes the original pane from that ring.
After splitting, the daemon maintains each visible screen with libvterm,
including while detached. The PID in `list` belongs to the focused shell.
Sessions last as long as the daemon and their shells are running.
The daemon supports up to 64 sessions and 128 client connections.
The kill command sends `SIGKILL`.

Named tasks run as separate child processes. The daemon captures combined
standard output and standard error through a pipe and records the exit code
or terminating signal. Each task retains up to 64 KiB of output in memory.
[Task commands and retention limits](usage.md#named-background-tasks)
