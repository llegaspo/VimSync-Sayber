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
