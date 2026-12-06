# Cronos terminal multiplexer

[![Linux build](https://github.com/naivvaghela-nv/terminal-multiplexer/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/naivvaghela-nv/terminal-multiplexer/actions/workflows/build.yml)

Cronos is a Linux terminal multiplexer written in C. Keep a build running
in a named task, edit in one pane, and watch output in another. Detach and
reattach to the same shells and layout, or read the build logs and exit
status from another terminal.

| Version | Start a session | What to explore |
| --- | --- | --- |
| [Cronos](cronos_mux/README.md) | `./cronos_mux/mux create demo` | Live split panes, detachable shells, and named background tasks |
| Pane prototype (repository root) | `./mux new` | Pane layout, focus switching, and session management |

## Quick start with Cronos

Cronos needs a C compiler, glibc development headers, GNU Make, and the
libvterm development package. Start from a fresh clone with these commands.

```sh
git clone https://github.com/naivvaghela-nv/terminal-multiplexer.git
cd terminal-multiplexer
make -C cronos_mux
./cronos_mux/mux create demo
```

Run `sleep 60` in the new shell. Press `Ctrl+B`, release it, then press `d` to
detach while the shell keeps running. Back in your original terminal, list
the sessions and reattach using the ID shown by `list`.

```sh
./cronos_mux/mux list
./cronos_mux/mux attach 1
```

`1` is an example session ID. Type `exit` in the attached shell to end the
session, or run `./cronos_mux/mux kill <id>` from another terminal.

## Split the terminal

Inside a Cronos session, press `Ctrl+B`, release it, then press `|` for
side-by-side shells or `-` for stacked shells. Each split opens a shell in
the new pane. Run `top` there, switch back with `Ctrl+B` then `o`, and
continue typing while both panes update. Detach with `Ctrl+B` then `d`
and reattach to the same session ID to restore the layout.

## Run a build in the background

From the repository root, launch a named build and check on it from another
terminal.

```sh
./cronos_mux/mux run build -- make -C cronos_mux -B
./cronos_mux/mux status build
./cronos_mux/mux logs build --since-last-view
```

To repeat the build in its original directory, run
`./cronos_mux/mux run build --again`. [Named task commands](cronos_mux/README.md#named-background-tasks)

## Reproduce the build and tests

The Linux CI workflow builds both implementations on Ubuntu 24.04. It also
checks shell creation and exit, named tasks, and split panes. The packages
below cover both builds and the Python integration tests. [CI workflow](.github/workflows/build.yml)

| Environment | Packages |
| --- | --- |
| Ubuntu 24.04 | `git`, `build-essential`, `libncurses-dev`, `libvterm-dev`, `python3` |
| Arch Linux | `git`, `base-devel`, `ncurses`, `libvterm`, `python` |

From the repository root, export the revision you want to verify into a
temporary directory. The example pins the commit that introduced visible
panes. Set `revision=HEAD` to test your current commit. The root prototype
includes compiled objects, so `make -B` forces a rebuild from source.

```sh
revision=26fbb5ab9a84d2c70f8415d470119c433879fa6b
build_dir=$(mktemp -d)
git archive "$revision" | tar -x -C "$build_dir"
make -B -C "$build_dir"
make -C "$build_dir/cronos_mux"
make -C "$build_dir/cronos_mux" test-tasks test-panes
```

On success, the tests print `Named task lifecycle checks passed` and
`Visible split pane checks passed`. Each suite starts its own daemon on a
temporary Unix socket. The pane suite also opens a pseudo-terminal. Run
them in a Linux environment that permits both operations. The source
revision is pinned above. Compiler and library versions come from your
distribution and can vary between builds.

When reporting a problem, include the commit you tested, your distribution,
the first failing command, and its output. For a display issue, include
your terminal emulator, the value of `TERM`, and the keys that reproduce it.
[Report an issue](https://github.com/naivvaghela-nv/terminal-multiplexer/issues)

## Try the pane prototype

The root build uses GCC, GNU Make, and the ncurses development headers and
library. Its sessions run `/bin/bash`. Use `make -B` to rebuild the root
binary and object files from source.

```sh
make -B
./mux new
```

Use `./mux list`, `./mux attach <id>`, and `./mux kill <id>` to manage
sessions from another terminal. The client renders the focused session's
output. The prototype uses `/tmp/mux.sock` and writes daemon diagnostics
to `/tmp/mux.log`.

All keys below follow the `Ctrl+B` prefix.

| Key | Action |
| --- | --- |
| `d` | Detach from the current session |
| `-` | Split the active pane into top and bottom panes |
| <kbd>\|</kbd> | Split the active pane into left and right panes |
| `o` or `Tab` | Focus the next pane |
| `p` | Focus the previous pane |
| `x` | Close the active pane |
| `c` | Create and attach to another session |
| `n` | Switch to the next session |
| `?` | Show keybindings |

## How it works

```text
Terminal ↔ mux client ↔ Unix socket ↔ daemon ↔ PTY ↔ shell
```

The daemon owns the PTYs, so the shells can outlive their client
connections. The client sets the terminal to raw mode, forwards keystrokes
and window-size changes, and displays shell output. In Cronos, one framed
connection carries both control messages and PTY data in order. Before the
first split, the daemon keeps the latest 64 KiB of raw output for replay.
After splitting, it maintains each pane's screen so reattaching restores
the layout and its contents.

| Source | Role |
| --- | --- |
| [`cronos_mux/`](cronos_mux/) | Cronos client, daemon, frame parser, and transport helpers |
| [`client.c`](client.c), [`daemon.c`](daemon.c) | Pane prototype's client and event loop |
| [`session.c`](session.c), [`pane.c`](pane.c) | Pane prototype's PTY lifecycle, layout, and focus |

## Roadmap

- Per-pane scrollback and copy mode.
- Configurable shortcuts, session names, and pane titles.
- Mouse-based pane focus.
