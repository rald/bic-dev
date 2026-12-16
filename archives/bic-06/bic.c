#define _WIN32_WINNT 0x0600
#include <winsock2.h>
#include <ws2tcpip.h>
#include <curses.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_HISTORY 500
#define MAX_WRAPPED_LINES 4096

typedef struct {
    char text[640];
    short pair;
} ChatEntry;

typedef struct {
    char text[256];
    short pair;
} WrappedLine;

const char *server   = "irc.libera.chat";
const char *port     = "6667";
char nick_buf[32]    = "bic-user-0000";
const char *nick     = nick_buf;
char target_buf[128] = "#pantasya";
const char *chan     = target_buf;

static ChatEntry history_buf[MAX_HISTORY];
static int history_count = 0;
static int history_start = 0;
static int scroll_offset = 0; /* 0 = live bottom; >0 = visual rows scrolled up */

static WrappedLine wrapped_buf[MAX_WRAPPED_LINES];
static int wrapped_count = 0;

enum {
    PAIR_CHAT = 1,
    PAIR_INPUT = 2,
    PAIR_SELF = 3,
    PAIR_STATUS = 4
};

static int get_console_rows_cols(int *out_rows, int *out_cols) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut == INVALID_HANDLE_VALUE || hOut == NULL) {
        return 0;
    }

    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (!GetConsoleScreenBufferInfo(hOut, &csbi)) {
        return 0;
    }

    int win_rows = (int)(csbi.srWindow.Bottom - csbi.srWindow.Top + 1);
    int win_cols = (int)(csbi.srWindow.Right - csbi.srWindow.Left + 1);

    if (win_rows <= 0 || win_cols <= 0) {
        return 0;
    }

    *out_rows = win_rows;
    *out_cols = win_cols;
    return 1;
}

static int get_wrap_width(WINDOW *chat_win) {
    if (!chat_win) {
        return 79;
    }
    int wy = 0, wx = 0;
    getmaxyx(chat_win, wy, wx);
    (void)wy;
    int w = wx - 1;
    return (w > 1) ? w : 1;
}

static void push_wrapped_chunk(short pair, const char *src, int len) {
    if (len < 0) {
        len = 0;
    }
    int max_seg = (int)sizeof(wrapped_buf[0].text) - 1;
    if (len > max_seg) {
        len = max_seg;
    }

    int idx;
    if (wrapped_count < MAX_WRAPPED_LINES) {
        idx = wrapped_count++;
    } else {
        memmove(&wrapped_buf[0], &wrapped_buf[1],
                sizeof(WrappedLine) * (MAX_WRAPPED_LINES - 1));
        idx = MAX_WRAPPED_LINES - 1;
    }

    if (len > 0) {
        memcpy(wrapped_buf[idx].text, src, (size_t)len);
    }
    wrapped_buf[idx].text[len] = '\0';
    wrapped_buf[idx].pair = pair;
}

static void wrap_entry_into(short pair, const char *text, int width) {
    if (width < 1) {
        width = 1;
    }
    int max_seg = (int)sizeof(wrapped_buf[0].text) - 1;
    if (width > max_seg) {
        width = max_seg;
    }

    if (!text || text[0] == '\0') {
        push_wrapped_chunk(pair, "", 0);
        return;
    }

    int total = (int)strlen(text);
    int pos = 0;

    while (pos < total) {
        if (total - pos <= width) {
            push_wrapped_chunk(pair, text + pos, total - pos);
            break;
        }

        int break_at = -1;
        for (int i = pos + width; i > pos; i--) {
            if (text[i] == ' ') {
                break_at = i;
                break;
            }
        }

        if (break_at > pos) {
            int seg_len = break_at - pos;
            while (seg_len > 0 && text[pos + seg_len - 1] == ' ') {
                seg_len--;
            }
            push_wrapped_chunk(pair, text + pos, seg_len);
            pos = break_at + 1;
            while (pos < total && text[pos] == ' ') {
                pos++;
            }
        } else {
            push_wrapped_chunk(pair, text + pos, width);
            pos += width;
            while (pos < total && text[pos] == ' ') {
                pos++;
            }
        }
    }
}

static void rebuild_wrapped_lines(WINDOW *chat_win) {
    int width = get_wrap_width(chat_win);
    wrapped_count = 0;

    for (int i = 0; i < history_count; i++) {
        int idx = (history_start + i) % MAX_HISTORY;
        wrap_entry_into(history_buf[idx].pair, history_buf[idx].text, width);
    }
}

static void record_history(short pair, const char *text, WINDOW *chat_win) {
    int idx = (history_start + history_count) % MAX_HISTORY;
    if (history_count < MAX_HISTORY) {
        history_count++;
    } else {
        history_start = (history_start + 1) % MAX_HISTORY;
    }
    snprintf(history_buf[idx].text, sizeof(history_buf[idx].text), "%s", text);
    history_buf[idx].pair = pair;

    int prev_wrapped = wrapped_count;
    wrap_entry_into(pair, history_buf[idx].text, get_wrap_width(chat_win));
    int added_rows = wrapped_count - prev_wrapped;
    if (added_rows < 1) {
        added_rows = 1;
    }

    if (scroll_offset > 0) {
        scroll_offset += added_rows;
        if (scroll_offset >= wrapped_count) {
            scroll_offset = (wrapped_count > 0) ? wrapped_count - 1 : 0;
        }
    }
}

static int get_chat_visible_rows(WINDOW *chat_win) {
    if (!chat_win) {
        return 1;
    }
    int wy = 0, wx = 0;
    getmaxyx(chat_win, wy, wx);
    (void)wx;
    int rows = (scroll_offset > 0) ? (wy - 1) : wy;
    return (rows > 1) ? rows : 1;
}

static int get_max_scroll_offset(WINDOW *chat_win) {
    int vis = get_chat_visible_rows(chat_win);
    int max_off = wrapped_count - vis;
    return (max_off > 0) ? max_off : 0;
}

static void render_chat_window(WINDOW *chat_win) {
    if (!chat_win) {
        return;
    }
    int wy = 0, wx = 0;
    getmaxyx(chat_win, wy, wx);
    if (wy <= 0 || wx <= 0) {
        return;
    }

    if (has_colors()) {
        wbkgd(chat_win, COLOR_PAIR(PAIR_CHAT));
    }
    werase(chat_win);

    int max_off = get_max_scroll_offset(chat_win);
    if (scroll_offset > max_off) {
        scroll_offset = max_off;
    }

    int vis_rows = (scroll_offset > 0 && wy > 1) ? (wy - 1) : wy;
    int end_i = wrapped_count - scroll_offset;
    if (end_i < 0) {
        end_i = 0;
    }
    int start_i = end_i - vis_rows;
    if (start_i < 0) {
        start_i = 0;
    }

    int row = 0;
    for (int i = start_i; i < end_i && row < vis_rows; i++) {
        if (has_colors()) {
            wattron(chat_win, COLOR_PAIR(wrapped_buf[i].pair));
        }
        mvwaddnstr(chat_win, row, 0, wrapped_buf[i].text, wx - 1);
        if (has_colors()) {
            wattroff(chat_win, COLOR_PAIR(wrapped_buf[i].pair));
        }
        row++;
    }

    if (scroll_offset > 0 && wy > 1) {
        char bar[128];
        snprintf(bar, sizeof(bar), "[Scrolled up %d | PgUp/PgDn/Wheel]", scroll_offset);
        if (has_colors()) {
            wattron(chat_win, COLOR_PAIR(PAIR_STATUS));
        }
        mvwhline(chat_win, wy - 1, 0, ' ', wx);
        mvwaddnstr(chat_win, wy - 1, 0, bar, wx - 1);
        if (has_colors()) {
            wattroff(chat_win, COLOR_PAIR(PAIR_STATUS));
        }
    }

    wnoutrefresh(chat_win);
}

static void scroll_chat(WINDOW *chat_win, int delta_lines) {
    if (!chat_win || wrapped_count <= 0) {
        return;
    }
    int next = scroll_offset + delta_lines;
    int max_off = get_max_scroll_offset(chat_win);
    if (next < 0) {
        next = 0;
    }
    if (next > max_off) {
        next = max_off;
    }
    if (next != scroll_offset) {
        scroll_offset = next;
        render_chat_window(chat_win);
        doupdate();
    }
}

/* Consumes Win32 MOUSE_WHEELED events so PDCurses does not drop or misread them.
 * Returns 1 if the chat view scrolled, 0 otherwise. */
static int poll_win32_mouse_wheel(WINDOW *chat_win) {
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn == INVALID_HANDLE_VALUE || hIn == NULL) {
        return 0;
    }

    int scrolled = 0;
    while (1) {
        DWORD count = 0;
        if (!GetNumberOfConsoleInputEvents(hIn, &count) || count == 0) {
            break;
        }

        INPUT_RECORD rec;
        DWORD peeked = 0;
        if (!PeekConsoleInput(hIn, &rec, 1, &peeked) || peeked == 0) {
            break;
        }

        if (rec.EventType == MOUSE_EVENT &&
            (rec.Event.MouseEvent.dwEventFlags & MOUSE_WHEELED)) {
            DWORD read_cnt = 0;
            ReadConsoleInput(hIn, &rec, 1, &read_cnt);
            SHORT delta = (SHORT)HIWORD(rec.Event.MouseEvent.dwButtonState);
            if (delta != 0) {
                int notches = delta / WHEEL_DELTA;
                if (notches == 0) {
                    notches = (delta > 0) ? 1 : -1;
                }
                scroll_chat(chat_win, notches * 3);
                scrolled = 1;
            }
        } else {
            break;
        }
    }
    return scrolled;
}

static void generate_default_nick(char *buf, size_t size) {
    unsigned int hex4 = (unsigned int)(rand() & 0xFFFF);
    snprintf(buf, size, "bic-user-%04X", hex4);
}

static void print_usage(const char *prog) {
    printf("Usage: %s [-s server] [-p port] [-n nick] [-c channel] [-h]\n", prog);
    printf("  -s <server>   IRC server host (default: irc.libera.chat)\n");
    printf("  -p <port>     IRC server port (default: 6667)\n");
    printf("  -n <nick>     Nickname (default: bic-user-XXXX random 4-digit hex)\n");
    printf("  -c <channel>  Channel to join (default: #pantasya)\n");
    printf("  -h, --help    Show this help message\n");
}

static void init_ui_colors(WINDOW *chat_win, WINDOW *input_win) {
    if (!has_colors()) {
        return;
    }
    start_color();

    init_pair(PAIR_CHAT, COLOR_WHITE, COLOR_BLACK);
    init_pair(PAIR_INPUT, COLOR_BLACK, COLOR_CYAN);
    init_pair(PAIR_SELF, COLOR_GREEN, COLOR_BLACK);
    init_pair(PAIR_STATUS, COLOR_YELLOW, COLOR_BLACK);

    wbkgd(chat_win, COLOR_PAIR(PAIR_CHAT));
    wbkgd(input_win, COLOR_PAIR(PAIR_INPUT));
    werase(chat_win);
    werase(input_win);
}

static void redraw_input_line(WINDOW *input_win, int max_x,
                              const char *buf, int len, int cursor) {
    if (!input_win) {
        return;
    }
    werase(input_win);
    if (max_x <= 0) {
        return;
    }

    if (cursor < 0) {
        cursor = 0;
    }
    if (cursor > len) {
        cursor = len;
    }

    const char *prompt = "> ";
    int prompt_len = (int)strlen(prompt);
    if (max_x <= prompt_len) {
        mvwaddnstr(input_win, 0, 0, prompt, max_x);
        wmove(input_win, 0, max_x - 1);
        wnoutrefresh(input_win);
        doupdate();
        return;
    }

    mvwaddnstr(input_win, 0, 0, prompt, prompt_len);

    int avail = max_x - prompt_len;
    int start = 0;
    if (cursor - start >= avail) {
        start = cursor - avail + 1;
    }
    if (cursor < start) {
        start = cursor;
    }
    if (start < 0) {
        start = 0;
    }
    if (len > avail && start + avail > len) {
        int max_start = len - avail;
        if (cursor <= max_start) {
            start = cursor;
        }
    }

    int visible_len = len - start;
    if (visible_len > avail) {
        visible_len = avail;
    }
    if (visible_len > 0) {
        mvwaddnstr(input_win, 0, prompt_len, buf + start, visible_len);
    }

    int cur_col = prompt_len + (cursor - start);
    if (cur_col < prompt_len) {
        cur_col = prompt_len;
    }
    if (cur_col >= max_x) {
        cur_col = max_x - 1;
    }
    wmove(input_win, 0, cur_col);
    wnoutrefresh(input_win);
    doupdate();
}

static void append_chat_line(WINDOW *chat_win, short pair, const char *text) {
    char clean[640];
    size_t j = 0;
    if (text) {
        for (size_t i = 0; text[i] != '\0' && j < sizeof(clean) - 1; i++) {
            if (text[i] != '\r' && text[i] != '\n') {
                clean[j++] = text[i];
            }
        }
    }
    clean[j] = '\0';

    int before_wrapped = wrapped_count;
    record_history(pair, clean, chat_win);
    int added_wrapped = wrapped_count - before_wrapped;
    if (added_wrapped < 1) {
        added_wrapped = 1;
    }

    if (!chat_win) {
        return;
    }
    if (scroll_offset == 0) {
        int wy = 0, wx = 0;
        getmaxyx(chat_win, wy, wx);
        if (wy > 0 && wx > 0 && wrapped_count > 0) {
            int start_i = wrapped_count - added_wrapped;
            if (start_i < 0) {
                start_i = 0;
            }
            if (has_colors()) {
                wattron(chat_win, COLOR_PAIR(pair));
            }
            for (int i = start_i; i < wrapped_count; i++) {
                waddnstr(chat_win, wrapped_buf[i].text, wx - 1);
                waddch(chat_win, '\n');
            }
            if (has_colors()) {
                wattroff(chat_win, COLOR_PAIR(pair));
            }
            wnoutrefresh(chat_win);
            doupdate();
        }
    } else {
        render_chat_window(chat_win);
        doupdate();
    }
}

static void append_status(WINDOW *chat_win, const char *fmt, ...) {
    char msg[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    append_chat_line(chat_win, PAIR_STATUS, msg);
}

static void handle_window_resize(WINDOW **chat_win, WINDOW **input_win,
                                 int *max_y, int *max_x,
                                 const char *input_buf, int input_len,
                                 int input_cursor) {
    int win_rows = 0, win_cols = 0;
    if (get_console_rows_cols(&win_rows, &win_cols)) {
        resize_term(win_rows, win_cols);
    } else {
        resize_term(0, 0);
    }

    getmaxyx(stdscr, *max_y, *max_x);
    if (*max_y < 2 || *max_x < 1) {
        return;
    }

    clearok(curscr, TRUE);

    if (*input_win) {
        delwin(*input_win);
        *input_win = NULL;
    }
    if (*chat_win) {
        delwin(*chat_win);
        *chat_win = NULL;
    }

    *chat_win = newwin(*max_y - 1, *max_x, 0, 0);
    *input_win = newwin(1, *max_x, *max_y - 1, 0);
    if (!*chat_win || !*input_win) {
        return;
    }

    scrollok(*chat_win, TRUE);
    keypad(*input_win, TRUE);
    nodelay(*input_win, TRUE);

    if (has_colors()) {
        wbkgd(*chat_win, COLOR_PAIR(PAIR_CHAT));
        wbkgd(*input_win, COLOR_PAIR(PAIR_INPUT));
    }
    werase(*chat_win);
    werase(*input_win);

    char note[128];
    snprintf(note, sizeof(note), "[Resized to %dx%d]", *max_x, *max_y);
    int idx = (history_start + history_count) % MAX_HISTORY;
    if (history_count < MAX_HISTORY) {
        history_count++;
    } else {
        history_start = (history_start + 1) % MAX_HISTORY;
    }
    snprintf(history_buf[idx].text, sizeof(history_buf[idx].text), "%s", note);
    history_buf[idx].pair = PAIR_STATUS;

    rebuild_wrapped_lines(*chat_win);
    render_chat_window(*chat_win);
    redraw_input_line(*input_win, *max_x, input_buf, input_len, input_cursor);
}

static void send_raw_line(SOCKET sock, const char *line) {
    char wire[540];
    int n = snprintf(wire, sizeof(wire), "%s\r\n", line);
    if (n > 0 && n < (int)sizeof(wire)) {
        send(sock, wire, n, 0);
    }
}

static void set_target(const char *new_target) {
    if (new_target && new_target[0] != '\0') {
        snprintf(target_buf, sizeof(target_buf), "%s", new_target);
        chan = target_buf;
    }
}

static void set_nick(const char *new_nick) {
    if (new_nick && new_nick[0] != '\0') {
        snprintf(nick_buf, sizeof(nick_buf), "%s", new_nick);
        nick = nick_buf;
    }
}

static int try_format_privmsg(const char *line, char *out, size_t out_size) {
    const char *p = line;

    if (*p == '@') {
        const char *sp = strchr(p, ' ');
        if (!sp) {
            return 0;
        }
        p = sp + 1;
        while (*p == ' ') {
            p++;
        }
    }

    char sender[128] = "unknown";
    if (*p == ':') {
        p++;
        const char *sp = strchr(p, ' ');
        if (!sp) {
            return 0;
        }
        const char *bang = p;
        while (bang < sp && *bang != '!') {
            bang++;
        }
        size_t nlen = (size_t)(bang - p);
        if (nlen == 0) {
            nlen = (size_t)(sp - p);
        }
        if (nlen >= sizeof(sender)) {
            nlen = sizeof(sender) - 1;
        }
        memcpy(sender, p, nlen);
        sender[nlen] = '\0';

        p = sp + 1;
        while (*p == ' ') {
            p++;
        }
    }

    if (strncmp(p, "PRIVMSG ", 8) != 0) {
        return 0;
    }
    p += 8;
    while (*p == ' ') {
        p++;
    }

    const char *target_end = strchr(p, ' ');
    if (!target_end || *p != '#') {
        return 0;
    }

    char channel[128];
    size_t clen = (size_t)(target_end - p);
    if (clen == 0 || clen >= sizeof(channel)) {
        return 0;
    }
    memcpy(channel, p, clen);
    channel[clen] = '\0';

    const char *msg = target_end + 1;
    while (*msg == ' ') {
        msg++;
    }
    if (*msg == ':') {
        msg++;
    }

    snprintf(out, out_size, "%s <%s> %s", channel, sender, msg);
    return 1;
}

static void handle_irc_line(SOCKET sock, WINDOW *chat_win, char *line) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
        line[--len] = '\0';
    }
    if (len == 0) {
        return;
    }

    char formatted[640];
    const char *display = line;
    if (try_format_privmsg(line, formatted, sizeof(formatted))) {
        display = formatted;
    }

    append_chat_line(chat_win, PAIR_CHAT, display);

    if (strncmp(line, "PING ", 5) == 0) {
        char pong[540];
        snprintf(pong, sizeof(pong), "PONG %s", line + 5);
        send_raw_line(sock, pong);
    }
}

/* Returns 1 if the client should quit, 0 otherwise. */
static int handle_user_input(SOCKET sock, WINDOW *chat_win, const char *input) {
    scroll_offset = 0;

    if (input[0] == ':') {
        const char *cmd = input + 1;
        while (*cmd == ' ' || *cmd == '\t') {
            cmd++;
        }
        if (*cmd == '\0') {
            render_chat_window(chat_win);
            doupdate();
            return 0;
        }

        if (strncmp(cmd, "j ", 2) == 0) {
            const char *arg = cmd + 2;
            while (*arg == ' ') arg++;
            if (*arg != '\0') {
                char wire[256];
                snprintf(wire, sizeof(wire), "JOIN %s", arg);
                send_raw_line(sock, wire);
                set_target(arg);
                append_status(chat_win, "[Joined %s]", chan);
            }
            return 0;
        }

        if (strncmp(cmd, "l", 1) == 0 && (cmd[1] == '\0' || cmd[1] == ' ')) {
            const char *arg = cmd + 1;
            while (*arg == ' ') arg++;
            const char *part_target = (*arg != '\0') ? arg : chan;
            if (*part_target != '\0') {
                char wire[256];
                snprintf(wire, sizeof(wire), "PART %s", part_target);
                send_raw_line(sock, wire);
                append_status(chat_win, "[Left %s]", part_target);
            }
            return 0;
        }

        if (strncmp(cmd, "m ", 2) == 0) {
            const char *p = cmd + 2;
            while (*p == ' ') p++;
            const char *space = strchr(p, ' ');
            if (space && space[1] != '\0') {
                char dest[128];
                size_t dlen = (size_t)(space - p);
                if (dlen >= sizeof(dest)) {
                    dlen = sizeof(dest) - 1;
                }
                memcpy(dest, p, dlen);
                dest[dlen] = '\0';

                const char *text = space + 1;
                while (*text == ' ') text++;
                if (*text != '\0') {
                    char wire[540];
                    snprintf(wire, sizeof(wire), "PRIVMSG %s :%s", dest, text);
                    send_raw_line(sock, wire);

                    char line_out[640];
                    snprintf(line_out, sizeof(line_out), "%s -> %s: %s", nick, dest, text);
                    append_chat_line(chat_win, PAIR_SELF, line_out);
                }
            }
            return 0;
        }

        if (strncmp(cmd, "s ", 2) == 0) {
            const char *arg = cmd + 2;
            while (*arg == ' ') arg++;
            if (*arg != '\0') {
                set_target(arg);
                append_status(chat_win, "[Active target: %s]", chan);
            }
            return 0;
        }

        if (strncmp(cmd, "n ", 2) == 0) {
            const char *arg = cmd + 2;
            while (*arg == ' ') arg++;
            if (*arg != '\0') {
                char wire[128];
                snprintf(wire, sizeof(wire), "NICK %s", arg);
                send_raw_line(sock, wire);
                set_nick(arg);
                append_status(chat_win, "[Nickname set to %s]", nick);
            }
            return 0;
        }

        if (strncmp(cmd, "t ", 2) == 0) {
            const char *arg = cmd + 2;
            while (*arg == ' ') arg++;
            if (*arg != '\0' && *chan != '\0') {
                char wire[540];
                snprintf(wire, sizeof(wire), "TOPIC %s :%s", chan, arg);
                send_raw_line(sock, wire);
            }
            return 0;
        }

        if (strcmp(cmd, "q") == 0 || strncmp(cmd, "q ", 2) == 0) {
            const char *reason = (cmd[1] == ' ') ? cmd + 2 : "Leaving";
            while (*reason == ' ') reason++;
            char wire[320];
            snprintf(wire, sizeof(wire), "QUIT :%s", *reason ? reason : "Leaving");
            send_raw_line(sock, wire);
            return 1;
        }

        send_raw_line(sock, cmd);
        return 0;
    }

    if (strcmp(input, "/quit") == 0) {
        send_raw_line(sock, "QUIT :Leaving");
        return 1;
    }

    if (*chan != '\0') {
        char wire[540];
        snprintf(wire, sizeof(wire), "PRIVMSG %s :%s", chan, input);
        send_raw_line(sock, wire);

        char line_out[640];
        snprintf(line_out, sizeof(line_out), "%s: %s", nick, input);
        append_chat_line(chat_win, PAIR_SELF, line_out);
    } else {
        append_status(chat_win, "[No active target; use :j #channel or :s target]");
    }
    return 0;
}

int main(int argc, char *argv[]) {
    srand((unsigned int)time(NULL));
    generate_default_nick(nick_buf, sizeof(nick_buf));

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            server = argv[++i];
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = argv[++i];
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            set_nick(argv[++i]);
        } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            set_target(argv[++i]);
        } else {
            fprintf(stderr, "Unknown or incomplete option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return 1;
    }

    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    int gai_err = getaddrinfo(server, port, &hints, &res);
    if (gai_err != 0 || res == NULL) {
        fprintf(stderr, "getaddrinfo failed: %s\n", gai_strerror(gai_err));
        WSACleanup();
        return 1;
    }

    SOCKET sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock == INVALID_SOCKET) {
        freeaddrinfo(res);
        fprintf(stderr, "socket() failed: %d\n", WSAGetLastError());
        WSACleanup();
        return 1;
    }

    if (connect(sock, res->ai_addr, (int)res->ai_addrlen) == SOCKET_ERROR) {
        fprintf(stderr, "connect() failed: %d\n", WSAGetLastError());
        freeaddrinfo(res);
        closesocket(sock);
        WSACleanup();
        return 1;
    }
    freeaddrinfo(res);

    initscr();
    cbreak();
    noecho();
    nodelay(stdscr, TRUE);

    int max_y, max_x;
    getmaxyx(stdscr, max_y, max_x);
    if (max_y < 2 || max_x < 1) {
        endwin();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    WINDOW *chat_win = newwin(max_y - 1, max_x, 0, 0);
    WINDOW *input_win = newwin(1, max_x, max_y - 1, 0);
    scrollok(chat_win, TRUE);
    keypad(input_win, TRUE);
    nodelay(input_win, TRUE);

    init_ui_colors(chat_win, input_win);
    append_status(chat_win, "Connected to %s:%s as %s (target %s)", server, port, nick, chan);

    char input_buf[256] = {0};
    int input_len = 0;
    int input_cursor = 0;
    redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);

    u_long mode = 1;
    ioctlsocket(sock, FIONBIO, &mode);

    char init_msgs[1024];
    int written = snprintf(
        init_msgs,
        sizeof(init_msgs),
        "NICK %s\r\nUSER %s 0 * :MinGW User\r\nJOIN %s\r\n",
        nick,
        nick,
        chan
    );
    if (written > 0 && written < (int)sizeof(init_msgs)) {
        send(sock, init_msgs, written, 0);
    }

    char recv_buf[512];
    char line_buf[1024] = {0};
    int line_len = 0;

    while (1) {
        int cur_r = 0, cur_c = 0;
        if (is_termresized() || (get_console_rows_cols(&cur_r, &cur_c) && (cur_r != max_y || cur_c != max_x))) {
            handle_window_resize(&chat_win, &input_win, &max_y, &max_x,
                                 input_buf, input_len, input_cursor);
        }

        if (poll_win32_mouse_wheel(chat_win)) {
            redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);
        }

        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 10000;

        int ready = select(0, &readfds, NULL, NULL, &tv);
        if (ready == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err != WSAEINTR) {
                append_status(chat_win, "[select() failed: %d]", err);
                break;
            }
        } else if (ready > 0 && FD_ISSET(sock, &readfds)) {
            int bytes = recv(sock, recv_buf, sizeof(recv_buf) - 1, 0);
            if (bytes > 0) {
                for (int i = 0; i < bytes; i++) {
                    char c = recv_buf[i];
                    if (c == '\n') {
                        line_buf[line_len] = '\0';
                        handle_irc_line(sock, chat_win, line_buf);
                        line_len = 0;
                    } else if (line_len < (int)sizeof(line_buf) - 1) {
                        line_buf[line_len++] = c;
                    } else {
                        line_buf[line_len] = '\0';
                        handle_irc_line(sock, chat_win, line_buf);
                        line_len = 0;
                        line_buf[line_len++] = c;
                    }
                }
            } else if (bytes == 0 || (bytes == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK)) {
                append_status(chat_win, "[Disconnected from server]");
                break;
            }
        }

        int ch = wgetch(input_win);
        if (ch != ERR) {
            if (ch == KEY_RESIZE) {
                handle_window_resize(&chat_win, &input_win, &max_y, &max_x,
                                     input_buf, input_len, input_cursor);
                continue;
            }
            if (ch == KEY_PPAGE) {
                int step = get_chat_visible_rows(chat_win) - 1;
                if (step < 1) step = 1;
                scroll_chat(chat_win, step);
                redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);
                continue;
            }
            if (ch == KEY_NPAGE) {
                int step = get_chat_visible_rows(chat_win) - 1;
                if (step < 1) step = 1;
                scroll_chat(chat_win, -step);
                redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);
                continue;
            }

            int dirty = 0;
            if (ch == '\n' || ch == '\r') {
                if (input_len > 0) {
                    int should_quit = handle_user_input(sock, chat_win, input_buf);
                    input_len = 0;
                    input_cursor = 0;
                    input_buf[0] = '\0';
                    if (should_quit) {
                        break;
                    }
                }
                dirty = 1;
            } else if (ch == KEY_LEFT) {
                if (input_cursor > 0) {
                    input_cursor--;
                    dirty = 1;
                }
            } else if (ch == KEY_RIGHT) {
                if (input_cursor < input_len) {
                    input_cursor++;
                    dirty = 1;
                }
            } else if (ch == KEY_HOME) {
                if (input_cursor != 0) {
                    input_cursor = 0;
                    dirty = 1;
                }
            } else if (ch == KEY_END) {
                if (input_cursor != input_len) {
                    input_cursor = input_len;
                    dirty = 1;
                }
            } else if (ch == KEY_DC) {
                if (input_cursor < input_len) {
                    memmove(&input_buf[input_cursor],
                            &input_buf[input_cursor + 1],
                            (size_t)(input_len - input_cursor));
                    input_len--;
                    input_buf[input_len] = '\0';
                    dirty = 1;
                }
            } else if (ch == 127 || ch == 8 || ch == KEY_BACKSPACE) {
                if (input_cursor > 0) {
                    memmove(&input_buf[input_cursor - 1],
                            &input_buf[input_cursor],
                            (size_t)(input_len - input_cursor + 1));
                    input_cursor--;
                    input_len--;
                    dirty = 1;
                }
            } else if (input_len < 254 && ch >= 32 && ch <= 126) {
                memmove(&input_buf[input_cursor + 1],
                        &input_buf[input_cursor],
                        (size_t)(input_len - input_cursor + 1));
                input_buf[input_cursor] = (char)ch;
                input_cursor++;
                input_len++;
                dirty = 1;
            }

            if (dirty) {
                redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);
            }
        }
    }

    if (input_win) {
        delwin(input_win);
    }
    if (chat_win) {
        delwin(chat_win);
    }
    endwin();
    closesocket(sock);
    WSACleanup();
    return 0;
}