# Verification results

On 2026-12-15, both commands passed on `main` at
`c421b178837af469b7dde3148703c0a5856896b7`.

- GCC 16.2.1 (20260810)
- Vim 9.2, patches 1–1453, built by Arch Linux
- Vim's embedded Lua 5.5 (`lua5.5` package version 5.5.1)

| Command | Result |
| --- | --- |
| `make -j4 -B test` | Rebuilt the project and passed the full suite. |
| `make test` | Passed the full suite again. |

`tests/test.c` covers wire framing and loopback TCP, document saves and
recovery, server replies and persistence across restart, and plugin loading
through the launcher. The two-Vim test checks that the receiving Vim sees edits
while the writer is still in Insert mode, that shorter edits replace the whole
buffer, and that LF and CRLF line endings round-trip.
