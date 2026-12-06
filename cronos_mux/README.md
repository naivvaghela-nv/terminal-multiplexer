# Previous Cronos build path

From the repository root, `make -C cronos_mux` still produces
`./cronos_mux/mux` and `./cronos_mux/muxd`. New builds can use `make`
and `./build/mux`. Both entry points compile the sources in [src/](../src/).

- [Commands and shortcuts](../docs/usage.md)
- [Visible split panes](../docs/usage.md#visible-split-panes)
- [Named background tasks](../docs/usage.md#named-background-tasks)
- [Build dependencies and tests](../REPRODUCIBILITY.md)
