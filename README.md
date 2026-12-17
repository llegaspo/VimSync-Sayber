# VimSync-Sayber

A CMSC 137 networking course project for collaborative text editing in Vim.
Each Vim connects to a TCP server to share changes to a document.

## Server and files on disk

The server uses `poll()` to handle up to **32 connected clients**. A 33rd client
receives `FAILURE: Server is full` before its connection closes. Each client opens
one file. See [server.c](src/server.c) and [document.c](src/document.c).

- Files must already exist and contain at most **256 KiB (262144 bytes)** of UTF-8
  text. Empty files and files without a final newline are supported. Line endings
  must be consistently LF or CRLF; NUL bytes, invalid UTF-8 and bare CR are refused.
- Paths must be absolute, inside the shared folder, and at most 4095 bytes long.
  Subfolders are supported. Empty path components, `.` and `..`, tabs and line
  breaks in names are refused.
- Symlinks, including folders in the path, hard links, directories, pipes and
  other nonregular files are refused. Any path component beginning with
  `.vimsync-` is reserved, including the history folder and temporary files.

Before a changed save, the server checks that another program has not changed the
file. Changed saves to read-only files are refused. It writes a temporary file in
the same folder, keeps the file's read, write and execute permissions, calls
`fsync()`, renames it over the shared file, then calls `fsync()` on the folder.
Only then does the writer receive `SAVED`; other clients sharing the file receive
`STATE`.

Recovery copies are stored beside each file in `.vimsync-history/<name>/`:

- `previous` receives the current text before a changed edit is saved. The next
  changed save replaces this copy.
- A separate `conflict-*` copy also keeps that text when an edit based on an older
  revision replaces it. The incoming edit becomes the whole file, even if the two
  clients edited different lines. Later saves do not replace these conflict copies.

Identical text adds no history. Empty saves leave a zero-byte file, with the old
text in `previous`. The saved file and history copies survive a server restart.
When the server is full, a message is rejected or an outgoing queue fills, it logs
the client socket number and reason to standard error.

## Wire, launcher and setup

The wire code moves messages between the editors and the server over TCP, and
the launcher starts Vim with the plugin loaded. The source files are
`src/protocol.c`, `src/protocol.h`, `src/network.c`, `src/network.h`, and
`src/launcher.c`.

### Setting up a clean checkout

On Ubuntu 24.04, install the compiler, Make, Vim with Lua support, and the
Lua headers that the plugin is built against.

```sh
sudo apt install build-essential vim-nox pkg-config liblua5.1-0-dev
```

- Vim must use UTF-8. If the terminal has no UTF-8 locale (`echo $LANG` prints
  nothing or `C`), Vim starts in `latin1` and refuses to connect with "Set the
  editor encoding to utf-8 before connecting". Set `LANG=C.UTF-8` first, or
  add `set encoding=utf-8` to your `~/.vimrc`.
- Vim needs `+lua`. On Ubuntu 24.04, `vim-nox` embeds Lua 5.1, so `make`
  needs `pkg-config` and `liblua5.1-0-dev`. Without them it stops with
  "Install pkg-config and the lua5.1 development files". If your Vim embeds
  LuaJIT instead (`vim --version` lists `-lluajit-5.1`), install
  `libluajit-5.1-dev`.
- Addresses use a numeric IP, not a host name: `127.0.0.1:/path` works, while
  `localhost:/path` is accepted by the launcher but fails to connect.

### Running the demo on two laptops

Both laptops need a clone built with `make`, as described above. Only the
server laptop needs the shared file. Both laptops must be on the same network,
and the protocol sends plain text, so use a network you trust.

1. On the server laptop, find its LAN address. The first address printed is
   usually the right one, for example `192.168.1.123`.

   ```sh
   hostname -I
   ```

2. On the server laptop, create a folder that holds only the group's files,
   put the shared file in it, and print the file's absolute path. The file
   starts with the three lines that the demo script below uses.

   ```sh
   mkdir -p ~/course-share
   printf 'one\ntwo\nthree\n' > ~/course-share/notes.txt
   realpath ~/course-share/notes.txt
   ```

3. On the server laptop, start the server on its LAN address. It prints
   `VimSync listening on 192.168.1.123 port 4545, serving ...` and keeps
   running until Ctrl-C. Use `-b 0.0.0.0` to listen on every network the
   laptop is connected to.

   ```sh
   ./build/vimsync-server -b 192.168.1.123 ~/course-share
   ```

4. If the server laptop runs the `ufw` firewall (`sudo ufw status` prints
   `Status: active`), allow the port.

   ```sh
   sudo ufw allow 4545/tcp
   ```

5. On the client laptop, start Vim with the server's address and the absolute
   path printed in step 2. The path is the file's location on the server
   laptop, so write it out in full instead of using `~`. The server laptop can
   join the same file from a second terminal with the same command.

   ```sh
   ./build/vimsync 192.168.1.123:/home/user/course-share/notes.txt
   ```

6. Type in either Vim. The other Vim shows the change within a moment, even
   before Escape or `:w`. Use `:wq` to save and close the shared tab, and
   Ctrl-C in the server's terminal to stop the server.

The server uses TCP port 4545 by default. To use another port, start the
server with `-p 5050` and add the port to the address, as in
`192.168.1.123:5050:/home/user/course-share/notes.txt`.

### Classroom demo script

The demo takes about five minutes. It uses the server laptop and two Vims,
called A and B, started as in steps 3 to 5 above. A can run in a second
terminal on the server laptop. Both Vims open the same `notes.txt` from step
2, which starts with the lines `one`, `two` and `three`. Before the class,
run the whole script once, then create the file again and remove the old
conflict copies, so the demo starts from the same three lines.

```sh
printf 'one\ntwo\nthree\n' > ~/course-share/notes.txt
rm -rf ~/course-share/.vimsync-history
```

1. **Live updates.** In A, press `i` and type `Hello ` at the start of line 1.
   Do not press Escape yet. B shows `Hello one` while A is still in Insert
   mode. Press Escape in A.
2. **Both directions.** In B, press `G` to go to the last line, press `o`
   and type `four`, then press Escape. The line appears at the end of the
   file in A. Without `G`, the new line goes below line 1 and the lines in
   the next step move down.
3. **One conflict on purpose.** In the server's terminal, press Ctrl-Z to
   pause the server. Within the next ten seconds, type `2GA from A` in A to
   add ` from A` to the end of `two`, and `3GA from B` in B to add ` from B`
   to the end of `three`, and press Escape in both. Then type `fg`
   and press Enter in the server's terminal. Both edits were based on the same
   revision, so the one the server reads second replaces the whole file, and
   the other change leaves the shared text. Keep the pause under ten seconds,
   because each Vim waits at most that long for the server to answer an edit
   before it disconnects.
4. **Nothing is lost.** The Vim whose change stayed in the file prints
   `VimSync recovery draft: /tmp/vimsync-draft-...` at the bottom, because
   the other change reached it before its own edit was saved. The draft keeps
   that Vim's text. The other Vim's change is in a conflict copy on the server
   laptop, next to `previous`, the text before the last save.

   ```sh
   ls ~/course-share/.vimsync-history/notes.txt/
   cat ~/course-share/.vimsync-history/notes.txt/conflict-*
   ```

5. **Status.** Run `:VimSyncStatus` in each Vim. Both print `Connected`,
   and both show the same text, so the conflict is over and the editors are
   still in sync.
6. **Save and quit.** Run `:wq` in both Vims to save and close the shared tab.
   Vim stays open with an empty tab, so run `:qa` to exit it. Press Ctrl-C in
   the server's terminal to stop the server, and run
   `cat ~/course-share/notes.txt` to show the final text.

### Troubleshooting the LAN demo

These are the messages we saw while testing the steps above, what caused each
one, and how to fix it. Vim prints its messages at the bottom of the screen.
When the launcher cannot connect, Vim first prints `Error detected while
processing command line` and asks you to press Enter.

- `Open request: Connection refused` in Vim. Nothing is
  listening on that address and port. The usual cause is a server started
  without `-b`, which listens only on `127.0.0.1` and prints
  `VimSync listening on 127.0.0.1 port 4545`. Restart it with `-b` and the
  server laptop's LAN address, or `-b 0.0.0.0`. Also check that the address
  and port typed in Vim match the ones the server printed.
- `Open request: Connection timed out` in Vim, about five seconds after
  starting. The address is reachable, but nothing answers. A
  firewall on the server laptop is dropping the connection; allow the port as
  in step 4.
- `Open file: No such file or directory` in Vim. The
  folder is right but the file name is not. Copy the path printed by
  `realpath` in step 2.
- `Choose an absolute file path inside the shared folder` in Vim. The path is outside the folder given to the server.
  Shared files must be inside that folder.
- `vimsync: "...:~/notes.txt" is not a valid address.` from the launcher. The
  path must start with `/`. Write the full path from step 2 instead of `~`.
- `TCP listener: Address already in use` from the server. Another server is
  already using the port, often one left running in another terminal. Stop it
  with Ctrl-C, or start the new one with another port such as `-p 5050`.
- `TCP listener: Cannot assign requested address` from the server. The
  address after `-b` does not belong to this laptop. Run `hostname -I` again,
  because the LAN address can change after reconnecting to Wi-Fi.
- `Lock shared directory: Resource temporarily unavailable` from the server.
  Another server is already serving the same folder. Use that server, or stop
  it first.

### One EDIT and its SAVED reply, byte by byte

Every message starts with a 12-byte header, followed by the text. These bytes
were captured with `sudo tcpdump -i lo -X port 4545` while one Vim editor
opened a file containing `hi` and a newline, added `!` at the end of the line,
and saved with `:w`.

The editor sends an EDIT with its whole new text, based on revision 1:

```text
56 53 01 02 00 00 00 04 00 00 00 01 68 69 21 0a
```

| Bytes | Value | Meaning |
| --- | --- | --- |
| `56 53` | `V` `S` | Magic letters, so the server can spot garbage |
| `01` | 1 | Protocol version |
| `02` | 2 | Type: EDIT (1 OPEN, 2 EDIT, 3 STATE, 4 SAVED, 5 FAILURE) |
| `00 00 00 04` | 4 | Text length in bytes, big-endian |
| `00 00 00 01` | 1 | The revision this edit is based on, big-endian |
| `68 69 21 0a` | `hi!\n` | The text, with no `\0` at the end |

The server saves the file and replies to the editor with SAVED:

```text
56 53 01 04 00 00 00 04 00 00 00 02 68 69 21 0a
```

| Bytes | Value | Meaning |
| --- | --- | --- |
| `56 53` | `V` `S` | Magic letters |
| `01` | 1 | Protocol version |
| `04` | 4 | Type: SAVED |
| `00 00 00 04` | 4 | Text length in bytes |
| `00 00 00 02` | 2 | The new revision now on disk |
| `68 69 21 0a` | `hi!\n` | The saved text |

TCP is a stream of bytes, so one `read()` can return half of a message or two
messages together. `next_message()` in `src/protocol.c` keeps the received
bytes in a queue and only takes a message out once the length in its header
says all of it has arrived.

## How synchronization works

VimSync checks the shared buffer every 75 ms and keeps one edit in flight.
Each edit carries the full buffer and the last known server revision. After
`SAVED`, the next edit uses the revision in that reply. Other editors receive
the updated text in a `STATE` message.

`:w` waits up to 10 seconds for the server to acknowledge pending edits.
Deleting every line with `ggdG` saves a zero-byte file. If a save times out or
the connection fails, VimSync disconnects and tries to save pending text in a
private `vimsync-draft-*` file. The buffer stays available for a local save.

The server keeps the latest accepted edit in the shared file. It stores
displaced text from a stale edit in a conflict copy under `.vimsync-history/`.
VimSync also saves a local draft before a peer update replaces unsent text.

### Editing the shared buffer

The C plugin uses `call_vim()` in [editor.c](src/editor.c) to call Vim
functions through Lua. It reads and updates the shared buffer by number, so
you can switch tabs without sending the contents of another buffer.

**Cursor movement.** If your cursor is on `two` on line 2 and a teammate
adds a line at the top, your cursor follows `two` to line 3. Press `A`,
type `!`, then press Escape. The line now reads `two!`. VimSync skips
matching lines at the start and end of the buffer so Vim can move the
cursor when lines are inserted or deleted above it.

**Undo.** Pressing `u` immediately after a teammate adds a line leaves that
line in place. VimSync temporarily sets the shared buffer's `undolevels`
to `-1` while applying the change, then restores the previous setting.
**This clears your earlier undo history in that buffer.** You can undo
your own edits since the update. In the example above, `u` removes the
`!` and leaves your teammate's new line intact.

**Line endings.** Vim's `getbufline()` returns lines without their endings.
`editor_read_buffer()` uses `fileformat` to put back LF (`unix`) or CRLF
(`dos`) and `endofline` to decide whether the last line gets a newline.
If an update contains no line break, VimSync keeps the buffer's existing
`fileformat`. A CRLF file that shrinks to just `a` still uses CRLF when
you add the next line.

## Verification

From the project root, run the full suite with the dependencies listed
under [Setting up a clean checkout](#setting-up-a-clean-checkout).

```sh
make test
```

This builds the project and starts a TCP server on `127.0.0.1`. The suite
checks wire framing, file validation, saves, and recovery after a disconnect.
It launches two Vims through `./build/vimsync` in pseudo-terminals and checks
that typing reaches the other editor before the writer leaves Insert mode.
It also checks CRLF line endings, undo after a teammate's edit, and cursor
movement when a teammate inserts a line above it.

To measure simultaneous typing, install `tmux` and run this after `make test`.

```sh
time ./tests/typing-race.sh
```

Each Vim types 30 keys on a different line at 10 keys per second. The script
reports how many of each Vim's keys remain in the shared file. It counts
local drafts and server conflict copies without reading their contents.

On `main` at `71a84cf`, the suite passed **20 times in a row**. The shared
file kept **90 of 180 keys** across three timed runs. In a separate check
with 60 distinct characters, we found 30 in the shared file and the other
30 in local drafts. See the [full results](docs/verification.md#final-verification)
for the versions and per-run counts.
