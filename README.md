# VimSync-Sayber

A CMSC 137 networking course project for collaborative text editing in Vim and
Neovim. Editors connect to a TCP server to share changes to a document.

## Server and files on disk

The server handles client connections, saves document changes, and keeps recovery
copies. The planned source files are `src/server.c`, `src/server.h`,
`src/server_main.c`, `src/document.c`, and `src/document.h`.

Tests will cover saving an empty document and reopening it after a server restart.

## Wire, launcher and setup

The wire code moves messages between the editors and the server over TCP, and
the launcher starts Vim with the plugin loaded. The source files are
`src/protocol.c`, `src/protocol.h`, `src/network.c`, `src/network.h`, and
`src/launcher.c`.

### Setting up a clean checkout

These steps were checked on a fresh clone on Ubuntu 24.04 with Vim 9.1
(`vim-nox`, which embeds LuaJIT) and GCC 13.

```sh
sudo apt install build-essential pkg-config libluajit-5.1-dev vim-nox
export LANG=C.UTF-8      # or any other UTF-8 locale, see below
make
make test                # runs the tests in Vim over real TCP
```

- Vim must use UTF-8. If the terminal has no UTF-8 locale (`echo $LANG` prints
  nothing or `C`), Vim starts in `latin1` and refuses to connect with "Set the
  editor encoding to utf-8 before connecting", which also makes `make test`
  fail. Set `LANG=C.UTF-8` first, or add `set encoding=utf-8` to your
  `~/.vimrc`.
- Vim needs `+lua`. `vim-nox` on Debian and Ubuntu embeds LuaJIT, so
  `libluajit-5.1-dev` is enough. The Makefile asks Vim which Lua it has, so no
  extra option is needed.
- Addresses use a numeric IP, not a host name: `127.0.0.1:/path` works, while
  `localhost:/path` is accepted by the launcher but fails to connect.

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
