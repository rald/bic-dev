# bic

A lightweight Windows terminal IRC client written in C using Winsock2 and `curses` (e.g., PDCurses).

- **Version:** `0.1.0`
- **Default Server:** `irc.libera.chat:6667`

## Features

- **Terminal UI:** Split chat area and input bar with color-coded output for incoming chat (white), outgoing messages (green), status notices (yellow), and the input bar (black on cyan).
- **Dynamic Resizing & Wrapping:** Automatically detects Windows console resizes, reflows chat history with word wrapping, and maintains scroll position.
- **Scrollback Buffer:** Stores up to `1024` history entries (`8192` wrapped lines) with `PgUp` / `PgDn` navigation and an on-screen scroll indicator.
- **Input Editing & History:** Full cursor navigation and editing with up to `200` saved input entries. Draft text is preserved when browsing history.
- **Non-Blocking Networking:** Uses `select()` and non-blocking Winsock2 sockets with a `16 KB` outbound send queue and automatic `PING`/`PONG` replies.
- **Automatic Message Splitting:** Splits outgoing messages at word boundaries to stay within the `512`-byte IRC line limit.
- **IRC Event Formatting:** Cleanly formats `PRIVMSG`, `JOIN`, `PART`, `QUIT`, `NICK` (automatically updates your tracked nickname), and `KICK` events.
- **Grouped `NAMES` Listing:** Collects `353`/`366` replies and sorts users by rank (`~` Owners, `&` Admins, `@` Ops, `%` Half-ops, `+` Voiced, and regular Users), alphabetically within each group.
- **Text Sanitization:** Strips mIRC color codes (`0x03`), converts tabs to spaces, and replaces non-printable ASCII characters with `?`.

## Command-Line Arguments

```text
bic [-h host] [-p port] [-n nick] [-k pass] [-v]
```

| Flag | Argument | Description | Default |
| :--- | :--- | :--- | :--- |
| `-h` | `<host>` | IRC server hostname or IP address. | `irc.libera.chat` |
| `-p` | `<port>` | IRC server port. | `6667` |
| `-n` | `<nick>` | Nickname to register with. | `bic-user-XXXX` (random hex) |
| `-k` | `<pass>` | Server password (sent via `PASS`). | None |
| `-v` | — | Print the version (`bic 0.1.0`) and exit. | — |

## Interactive Commands

Lines starting with `:` are treated as commands. Plain text is sent to the active target (channel or user).

| Command | Description |
| :--- | :--- |
| `:j <channel>` | Join a channel and set it as the active target. |
| `:l [channel]` | Leave (part) a channel. Defaults to the active target if omitted. |
| `:m <target> <message>` | Send a private message (`PRIVMSG`) without changing the active target. |
| `:s <target>` | Set the active target (channel or nickname). |
| `:c` | Clear the chat history and refresh the screen. |
| `:q [reason]` | Disconnect from the server and exit (default reason: `Leaving`). |
| `:<raw command>` | Send any other raw IRC protocol line directly to the server. |

## Keyboard Controls

| Key | Action |
| :--- | :--- |
| `Enter` | Send message or execute command |
| `Up` / `Down` | Browse input history |
| `Left` / `Right` | Move cursor in input line |
| `Home` / `End` | Jump to start/end of input line |
| `Backspace` / `Delete` | Delete character before/at cursor |
| `PgUp` / `PgDn` | Scroll chat history up/down |

## Building (Windows)

Compile `bic.c` with a Windows C compiler and link against Winsock2 (`ws2_32`) and a `curses` implementation (such as PDCurses):

```sh
gcc bic.c -o bic.exe -lpdcurses -lws2_32
```