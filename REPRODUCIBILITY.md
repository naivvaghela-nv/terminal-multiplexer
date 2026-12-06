# Reproducing the Linux build

The Linux CI workflow builds both implementations on Ubuntu 24.04. It also
checks shell creation and exit, named tasks, and split panes. The packages
below cover both builds and the Python integration tests. [CI workflow](.github/workflows/build.yml)

| Environment | Packages |
| --- | --- |
| Ubuntu 24.04 | `git`, `build-essential`, `libncurses-dev`, `libvterm-dev`, `python3` |
| Arch Linux | `git`, `base-devel`, `ncurses`, `libvterm`, `python` |

## Verify the current revision

From the repository root, export the tracked files for the revision you
want to test. `git rev-parse` prints the exact commit to include in a bug
report.

```sh
revision=$(git rev-parse HEAD)
printf '%s\n' "$revision"
build_dir=$(mktemp -d)
git archive "$revision" | tar -x -C "$build_dir"
make -C "$build_dir"
make -C "$build_dir" prototype
make -C "$build_dir" test
```

On success, the tests print `Named task lifecycle checks passed` and
`Visible split pane checks passed`. Each suite starts its own daemon on a
temporary Unix socket. The pane suite also opens a pseudo-terminal. Run
them in a Linux environment that permits both operations. Compiler and
library versions come from your distribution and can vary between builds.
CI also runs a shell creation and exit smoke test. [Workflow](.github/workflows/build.yml)

## Reproduce the first split-pane revision

Commit `26fbb5a` introduced visible split panes. That revision used the
previous layout and tracked compiled objects for the root prototype, so
force its rebuild when reproducing that version.

```sh
revision=26fbb5ab9a84d2c70f8415d470119c433879fa6b
build_dir=$(mktemp -d)
git archive "$revision" | tar -x -C "$build_dir"
make -B -C "$build_dir"
make -C "$build_dir/cronos_mux"
make -C "$build_dir/cronos_mux" test-tasks test-panes
```

## Report a failure

When reporting a problem, include the commit you tested, your distribution,
the first failing command, and its output. For a display issue, include
your terminal emulator, the value of `TERM`, and the keys that reproduce it.
[Report an issue](https://github.com/naivvaghela-nv/terminal-multiplexer/issues)
