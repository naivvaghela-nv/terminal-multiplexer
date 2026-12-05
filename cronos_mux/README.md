# mux — Cronos Terminal Multiplexer (Project 1: Basic)

Minimal PTY-based terminal multiplexer. Manages multiple shell sessions
through a background daemon; sessions survive client disconnects.

## Build

    make

Produces two binaries: `mux` (client/CLI) and `muxd` (daemon). `muxd` is
auto-started by `mux` on first use — you don't run it directly.

## Usage

    ./mux create [name]   create a new session, attach immediately
    ./mux list            list all sessions
    ./mux attach <id>     attach to an existing session
    ./mux kill <id>       terminate a session

While attached:
    Ctrl-b d    detach (session keeps running in the background)
    Ctrl-b k    kill the current session
    Ctrl-b Ctrl-b    send a literal Ctrl-b to the shell

Use `MUX_SOCK=/path/to/mux.sock` on both programs to use a different
socket. The default is `~/.mux/mux.sock`.

## Architecture

- `muxd` (daemon): one process, forever running. Holds one `forkpty()`'d
  shell per session. `pselect()`-driven event loop over the listening
  socket, all session PTY master fds, and all client connections.
- `mux` (client): thin CLI. For `create`/`attach` it puts the local
  terminal into raw mode and relays bytes between stdin/stdout and the
  daemon until detach/kill/session-end.
- **Single framed socket per client connection** carries both control
  commands and PTY data (5-byte header: 1 type byte + 4-byte big-endian
  length, then payload). This was a deliberate choice over a dual
  cmd_fd/data_fd design: with two independent sockets there's no
  ordering guarantee between them, which is what causes the classic
  "data channel tears down before the shell prompt arrives" race. One
  ordered byte stream removes that race by construction.
- **Persistence**: the child shell is a real forked process owned by
  the daemon, independent of any client connection. Detaching just
  clears the session's `client_conn` pointer; the daemon keeps
  reading the PTY master fd and draining it into a 64KB ring
  buffer even with nobody attached, so the shell never blocks on a full
  pipe. Reattaching replays that ring buffer before resuming the live
  relay, so recent output isn't lost. The daemon releases the session
  slot after the PTY closes and sends any remaining output before closing
  an attached client connection.

## What's deliberately NOT here (base scope only)

No panes, no windows, no split layouts, no renaming, no custom keybinds,
no config file, no mouse/scroll handling, no session renaming. All
listed as "Phase 2 — Advanced features" in the problem statement —
build those on top of this base.

## Known simplifications to be aware of before you extend this

- Ring buffer replay on reattach is raw bytes, not a terminal-aware
  redraw — full-screen apps (vim, htop) will look wrong until they
  redraw themselves (e.g. on the next keypress or resize).
- `KILL` sends `SIGKILL` directly (no graceful `SIGTERM` grace period).
- Session slots are a fixed-size array (`MAX_SESSIONS` = 64,
  `MAX_CONNS` = 128 in `mux.h`) — fine for a base project, but not
  dynamically growable.
- The Unix socket uses filesystem permissions, with a private directory by
  default. A lock beside the socket serializes daemon startup.
