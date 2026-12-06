# Cronos terminal multiplexer

[![Linux build](https://github.com/naivvaghela-nv/terminal-multiplexer/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/naivvaghela-nv/terminal-multiplexer/actions/workflows/build.yml)

Cronos is a Linux terminal multiplexer written in C. Keep a build running
in a named task, edit in one pane, and watch output in another. Detach and
reattach to the same shells and layout, or read the build logs and exit
status from another terminal.

[User guide](docs/usage.md) · [Architecture](docs/architecture.md) · [Reproducibility](REPRODUCIBILITY.md)

## Quick start with Cronos

Cronos needs a C compiler, glibc development headers, GNU Make, and the
libvterm development package. Start from a fresh clone with these commands.

```sh
git clone https://github.com/naivvaghela-nv/terminal-multiplexer.git
cd terminal-multiplexer
make
./build/mux create demo
```

Run `sleep 60` in the new shell. Press `Ctrl+B`, release it, then press `d` to
detach while the shell keeps running. Back in your original terminal, list
the sessions and reattach using the ID shown by `list`.

```sh
./build/mux list
./build/mux attach 1
```

`1` is an example session ID. Type `exit` in the attached shell to end the
session, or run `./build/mux kill <id>` from another terminal.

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
./build/mux run build -- make -B
./build/mux status build
./build/mux logs build --since-last-view
```

To repeat the build in its original directory, run
`./build/mux run build --again`. [Named task commands](docs/usage.md#named-background-tasks)

## Reproduce the build and tests

Run `make test` from the repository root to exercise the named-task and
split-pane commands. For package names, clean-build steps, and expected
output, see the [reproducibility guide](REPRODUCIBILITY.md).

## Repository contents

| Path | Purpose |
| --- | --- |
| [src/](src/) | Cronos client, daemon, pane rendering, and named tasks |
| [tests/](tests/) | Integration tests for the CLI, shell panes, and background tasks |
| [docs/usage.md](docs/usage.md) | Commands, keyboard shortcuts, and socket configuration |
| [docs/architecture.md](docs/architecture.md) | How the client, daemon, PTYs, and terminal protocol work together |
| [REPRODUCIBILITY.md](REPRODUCIBILITY.md) | Dependencies, clean builds, and verification steps |
| [prototype/](prototype/) | Earlier ncurses implementation, with its own build and usage guide |
| [cronos_mux/](cronos_mux/) | Compatibility entry point for the previous build path |

## Roadmap

- Per-pane scrollback and copy mode.
- Configurable shortcuts, session names, and pane titles.
- Mouse-based pane focus.
