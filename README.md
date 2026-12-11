# VimSync-Sayber

A CMSC 137 networking course project for collaborative text editing in Vim and
Neovim. Editors connect to a TCP server to share changes to a document.

## Server and files on disk

The server handles client connections, saves document changes, and keeps recovery
copies. The planned source files are `src/server.c`, `src/server.h`,
`src/server_main.c`, `src/document.c`, and `src/document.h`.

Tests will cover saving an empty document and reopening it after a server restart.
