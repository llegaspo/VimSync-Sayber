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

## Simultaneous typing after the save changes

On 2026-12-15, we repeated `time ./tests/typing-race.sh` three times on
`2e30e65eb2d7efc81c72d6f3890a97bc16f32d5f`, the merge of PR #26.
The script and typing rate were the same as in the first three runs.

| Run | A kept | B kept | Total kept | Local drafts | Server conflict copies | Elapsed |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 22/30 | 7/30 | 29/60 | 28 | 3 | 3.340 s |
| 2 | 5/30 | 22/30 | 27/60 | 30 | 4 | 3.334 s |
| 3 | 4/30 | 25/30 | 29/60 | 30 | 1 | 3.332 s |

The shared file kept 85 of 180 keys across these runs, compared with 93 of
180 in the earlier runs. Checking whether every displaced key is recoverable
requires reading the drafts and conflict copies.

## Final verification

On 2026-12-17, we tested `main` at
`71a84cf9ce5d8b53add7386d2e9ef17ff8777899` after the team rehearsal.

- GCC 16.2.1 (20260810) and GNU Make 4.4.1
- Vim 9.2, patches 1–1453, built by Arch Linux
- Vim's embedded Lua 5.5 (`lua5.5` package version 5.5.1)
- tmux 3.8a

After a full rebuild with `make -B all build/test-suite`, `make test` passed
20 times in a row. All 20 runs produced the same 23 `PASS` lines, including
the checks for CRLF, undo after a teammate's edit, and cursor movement when
a teammate inserts a line above it.

We ran `time ./tests/typing-race.sh` three times on the same build. Each Vim
typed 30 keys at 10 keys per second on its own line.

| Run | A kept | B kept | Total kept | Local drafts | Server conflict copies | Elapsed |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 2/30 | 28/30 | 30/60 | 29 | 1 | 3.371 s |
| 2 | 28/30 | 2/30 | 30/60 | 30 | 0 | 3.362 s |
| 3 | 29/30 | 1/30 | 30/60 | 30 | 0 | 3.363 s |

The shared file kept 90 of 180 keys across the three runs. The script
counted recovery files without checking their contents.

In a separate run, we used 60 distinct characters so we could check each
one. A typed `A–Z` and `0–3`, and B typed `a–z` and `4–7`. The shared file
kept all 30 of A's characters. We found all 30 of B's characters in the
30 local drafts. The server created no conflict copies in that run.
