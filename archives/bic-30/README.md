# bic

A lightweight, single-file terminal IRC client for Windows written in C using **Winsock2** and **PDCurses**.

## Features

- **Full UTF-8 & Wide-Character Support:** Renders CJK characters, diacritics, and UTF-16 surrogate pairs (emojis) with accurate column-width calculation and word wrapping.
- **Emoji Shortcode Expansion:** Automatically expands common shortcodes (e.g., `:smile:`, `:rocket:`, `:fire:`) into UTF-8 emojis when sending messages.
- **Responsive TUI:** Dynamically handles terminal resizing, re-wrapping chat history on the fly.
- **Scrollback & Input History:**
  - Scroll through up to 500 chat history entries (4,096 wrapped lines) using `PgUp` / `PgDn`.
  - Cycle through previously sent commands and messages using `Up` / `Down` arrow keys while preserving in-progress drafts.
- **Minimalist `:command` Interface:** Inspired by modal editors, using `:` prefixes for client actions and raw IRC commands.

---

## Prerequisites & Building

### Requirements
- **OS:** Windows (Windows Vista or later, `_WIN32_WINNT 0x0600`)
- **Compiler:** MinGW-w64 (`gcc`)
- **Libraries:**
  - [PDCurses](https://pdcurses.org/) compiled with wide-character support (`PDC_WIDE`)
  - Winsock2 (`ws2_32`, included with MinGW-w64)

### Build with `make`
By default, the `Makefile` looks for PDCurses in `C:/projects/pdcurses`. You can override `PDC_PREFIX` if yours is installed elsewhere:

```sh
make
# Or specify a custom PDCurses path:
make PDC_PREFIX=/path/to/pdcurses
```

### Manual Compilation
```sh
gcc -g -Wall -Wextra -DPDC_WIDE -D_WIN32_WINNT=0x0600 \
    -I"C:/projects/pdcurses/include" bic.c -o bic.exe \
    -static -L"C:/projects/pdcurses/lib" -lpdcurses -lws2_32
```

---

## Usage

```sh
bic.exe [-s server] [-p port] [-n nick] [-c channel] [-k key] [-P password] [-h]
```

### Command-Line Options

| Flag | Description | Default |
| :--- | :--- | :--- |
| `-s <server>` | IRC server hostname | `irc.libera.chat` |
| `-p <port>` | IRC server port | `6667` |
| `-n <nick>` | Nickname | `bic-user-XXXX` (random 4-digit hex) |
| `-c <channel>` | Initial channel to join | `#pantasya` |
| `-k <key>` | Channel key (password) for protected channels | *(none)* |
| `-P <password>` | Server connection password (`PASS`) | *(none)* |
| `-h`, `--help` | Display usage information and exit | — |

---

## Client Commands

Any text not starting with `:` is sent directly as a `PRIVMSG` to the currently active channel or target. Commands begin with `:`:

| Command | Description |
| :--- | :--- |
| `:j <channel> [key]` | Join a channel (with optional key) and set it as the active target. |
| `:l [channel]` | Leave (part) the specified channel, or the active channel if omitted. |
| `:s <target>` | Switch the active target (channel or user) without sending a `JOIN`. |
| `:m <target> <msg>` | Send a direct private message to a user or channel. |
| `:n <newnick>` | Change your nickname. |
| `:t <topic>` | Set the topic for the active channel. |
| `:e <shortcode>` | Send a single emoji shortcode (e.g., `:e rocket`) to the active target. |
| `:c` | Clear the chat screen and history buffer. |
| `:q [reason]` | Quit the IRC server (with an optional quit message) and exit. |
| `:<RAW IRC>` | Any unrecognized `:<command>` is sent verbatim to the server (e.g., `:WHOIS nick`, `:LIST`). |

---

## Keyboard Controls

| Key | Action |
| :--- | :--- |
| `Enter` | Send message or execute command |
| `Up` / `Down` | Navigate sent input history |
| `Left` / `Right` | Move cursor by UTF-8 character |
| `Home` / `End` | Jump to start or end of input line |
| `Backspace` / `Delete` | Delete UTF-8 character before or at cursor |
| `PgUp` / `PgDn` | Scroll chat history up or down by one page |

---

## Supported Emoji Shortcodes

Shortcodes are automatically expanded in messages, private messages (`:m`), and topics (`:t`):

| Shortcode | Emoji | Shortcode | Emoji |
| :--- | :---: | :--- | :---: |
| `:smile:` | 😄 | `:grin:` | 😁 |
| `:joy:` | 😂 | `:wink:` | 😉 |
| `:heart:` | ❤️ | `:thumbsup:` / `:+1:` | 👍 |
| `:wave:` | 👋 | `:fire:` | 🔥 |
| `:rocket:` | 🚀 | `:sob:` | 😭 |
| `:thinking:` | 🤔 | `:check:` | ✅ |
| `:x:` | ❌ | `:skull:` | 💀 |
| `:eyes:` | 👀 | | |