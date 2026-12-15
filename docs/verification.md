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

## Simultaneous typing before the fixes

On 2026-12-15, we ran `time ./tests/typing-race.sh` three times against the
`main` build at `c421b17`. Each run started a fresh server and two Vims on
the same machine. Each Vim typed 30 keys on its own line at 10 keys per
second. After both saves finished, the script counted the keys left in the
shared file and the recovery files created during that run.

| Run | A kept | B kept | Total kept | Local drafts | Server conflict copies | Elapsed |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 15/30 | 15/30 | 30/60 | 29 | 1 | 3.309 s |
| 2 | 13/30 | 18/30 | 31/60 | 28 | 2 | 3.383 s |
| 3 | 17/30 | 15/30 | 32/60 | 28 | 2 | 3.379 s |

The shared file kept 93 of 180 keys across the three runs. A draft or
conflict copy can contain several keys, and the same key can appear in
multiple copies.
