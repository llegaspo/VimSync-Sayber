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

Before a changed save, the server keeps the old text in
`.vimsync-history/<name>/previous` beside the shared file. Each changed save
replaces that copy. Identical text adds no history. Empty saves leave a
zero-byte file. The saved file and the previous copy survive a server restart.
An edit based on an older version gets a retry before anything is written.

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

**Run `make` on both laptops using the same version of the code.** Restart
the server and reopen both Vims. Version 2 adds the edit position to messages
and cannot talk to version 1. Only the server laptop needs the shared file.
Both laptops must be on the same network. Choose a trusted network because
VimSync sends plain text.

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
2, which starts with the lines `one`, `two` and `three`.

1. **Live updates.** In A, press `i` and type `Hello ` at the start of line 1.
   Do not press Escape yet. B shows `Hello one` while A is still in Insert
   mode. Press Escape in A.
2. **Both directions.** In B, press `G` to go to the last line, press `o`
   and type `four`, then press Escape. The line appears at the end of the
   file in A. Without `G`, the new line goes below line 1 and the lines in
   the next step move down.
3. **Type together.** In A, type `2GA from A` to add ` from A` to line 2.
   At the same time, type `3GA from B` in B. Press Escape in both.
   Both Vims should show `two from A` and `three from B`.
4. **Keep your place.** In B, type `2G0li` to enter Insert mode between the
   `t` and `w` of `two`. In A, type `2G0iZ` and press Escape. Wait until B
   shows `Ztwo from A`. Type `!` in B and press Escape. Both editors should
   show `Zt!wo from A`. The insertion point followed the original `w`.
5. **Status.** Run `:VimSyncStatus` in each Vim. Both should print `Connected`.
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

Every message starts with a 16-byte header, followed by its text. In this
example, a Vim opens a file containing `hi` and a newline, adds `!` at byte
offset 2 and saves with `:w`.

The editor sends an EDIT with its whole new text, based on revision 1:

```text
56 53 02 02 00 00 00 04 00 00 00 01 00 00 00 02 68 69 21 0a
```

| Bytes | Value | Meaning |
| --- | --- | --- |
| `56 53` | `V` `S` | Magic letters, so the server can spot garbage |
| `02` | 2 | Protocol version |
| `02` | 2 | Type: EDIT (1 OPEN, 2 EDIT, 3 STATE, 4 SAVED, 5 FAILURE, 6 RETRY) |
| `00 00 00 04` | 4 | Text length in bytes, big-endian |
| `00 00 00 01` | 1 | The revision this edit is based on, big-endian |
| `00 00 00 02` | 2 | Edit position in bytes, counted from zero |
| `68 69 21 0a` | `hi!\n` | The text, with no `\0` at the end |

The server saves the file and replies to the editor with SAVED:

```text
56 53 02 04 00 00 00 04 00 00 00 02 00 00 00 00 68 69 21 0a
```

| Bytes | Value | Meaning |
| --- | --- | --- |
| `56 53` | `V` `S` | Magic letters |
| `02` | 2 | Protocol version |
| `04` | 4 | Type: SAVED |
| `00 00 00 04` | 4 | Text length in bytes |
| `00 00 00 02` | 2 | The new revision now on disk |
| `00 00 00 00` | 0 | SAVED has no edit position |
| `68 69 21 0a` | `hi!\n` | The saved text |

TCP is a stream of bytes, so one `read()` can return half of a message or two
messages together. `next_message()` in `src/protocol.c` keeps the received
bytes in a queue and only takes a message out once the length in its header
says all of it has arrived.

## How synchronization works

Vim shows your typing immediately. Every 75 ms the plugin checks the buffer
and reads incoming updates. It groups your changes until you pause for about
300 ms. If you keep typing, it sends a batch about once a second. For example,
typing `hello` with 150 ms between keys sends the word in one update.
`:w` skips the delay and waits for the server to confirm the save.

Each batch sends the full text, the revision it started from and the byte
where the change begins. Vim waits for the server's reply before sending
another batch. The position distinguishes typing an `a` at the start
of `aaa` from typing one at the end.

The server accepts edits in the order it receives them. It sends `SAVED` to
the writer and the new text and edit position in `STATE` to everyone else.
If another Vim has already typed something, it keeps that input and moves it
to the right place in the new text. If its old edit was already on the way,
the server replies `RETRY`, and Vim sends the combined text at the new revision.

[edit.c](src/edit.c) adjusts the position of each pending insertion or
deletion using the edits the server accepted first. An earlier insertion at
or before that position moves it right by the inserted byte count. An
earlier deletion to its left moves it back by the removed byte count. If the
deletion covers the position, it moves to the start of the deleted text.
Overlapping deletions remove the same text only once.

When both people start typing at the same spot, the server decides which
first batch goes first. Each Vim then keeps its cursor beside its own saved
text while the user stays in Insert mode. For example, if A starts with
`qeq` and B adds `321` there, A can keep typing before B's digits. If A's
first batch arrived first, their next batches can produce `qeqeqe321321`.
Escape ends that preference. Each batch still represents one changed range,
so edits far apart in the same batch can look like a larger replacement.

`:w` waits up to 10 seconds for the server to acknowledge pending edits.
Deleting every line with `ggdG` saves a zero-byte file. If a save times out or
the connection fails, VimSync disconnects and tries to save pending text in a
private `vimsync-draft-*` file. The buffer stays available for a local save.

### Editing the shared buffer

The C plugin uses `call_vim()` in [editor.c](src/editor.c) to call Vim
functions through Lua. It reads and updates the shared buffer by number, so
you can switch tabs without sending the contents of another buffer.

**Cursor movement.** Teammate edits move your cursor using the same byte
positions, including across lines. If someone inserts text exactly at your
cursor, it moves past that text unless you are continuing your own typing
there. You can still move the cursor yourself.

**Undo.** Pressing `u` immediately after a teammate adds a line leaves that
line in place. VimSync temporarily sets the shared buffer's `undolevels`
to `-1` while applying the change, then restores the previous setting.
**This clears your earlier undo history in that buffer.** You can undo
your own edits made since the update.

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
It also checks typing in bursts, continuous typing, immediate saves, retries,
simultaneous edits, CRLF line endings, undo and cursor movement within and
across lines.

To measure simultaneous typing, install `tmux` and run this after `make test`.

```sh
time ./tests/typing-race.sh
```

Each Vim types 30 keys on a different line at 10 keys per second. The script
checks the file against both expected lines and fails if a key is missing,
duplicated or on the wrong line. It also counts drafts and conflict copies.

The [earlier verification results](docs/verification.md#final-verification)
cover the original sync behavior on `main` at `71a84cf`.
