# Pane prototype

This is the earlier ncurses implementation. Its sessions run `/bin/bash`.
Build it from the repository root with GCC, GNU Make, and the ncurses
development headers.

```sh
make prototype
./prototype/mux new
```

Use `./prototype/mux list`, `./prototype/mux attach <id>`, and `./prototype/mux kill <id>` to manage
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

For live split panes and named tasks, see the [Cronos user guide](../docs/usage.md).
