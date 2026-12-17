#define _WIN32_WINNT 0x0600
#include <curses.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_HISTORY 500
#define MAX_WRAPPED_LINES 4096
#define INPUT_BUF_SIZE 1024
#define MAX_INPUT_HISTORY 200
#define SEND_BUF_SIZE 16384
#define IRC_MAX_LINE 512
#define IRC_MAX_PAYLOAD (IRC_MAX_LINE - 2)

typedef struct {
    char text[1024];
    short pair;
} ChatEntry;

typedef struct {
    char text[512];
    short pair;
} WrappedLine;

typedef struct {
    char entries[MAX_INPUT_HISTORY][INPUT_BUF_SIZE];
    int count;
    int start; /* oldest entry index */
    int pos;   /* -1 = live/draft input; 0..count-1 = age from newest (0 = newest) */
    char draft[INPUT_BUF_SIZE];
    int draft_len;
} InputHistory;

typedef struct {
    char buf[SEND_BUF_SIZE];
    int len; /* unsent bytes currently buffered at buf[0..len-1] */
} SendQueue;

const char *server   = "irc.libera.chat";
const char *port     = "6667";
char nick_buf[32]    = "bic-user-0000";
const char *nick     = nick_buf;
char target_buf[128] = "#pantasya";
const char *chan     = target_buf;
const char *chan_key = NULL;
const char *pass     = NULL;

static ChatEntry history_buf[MAX_HISTORY];
static int history_count = 0;
static int history_start = 0;
static int scroll_offset = 0; /* 0 = live bottom; >0 = visual rows scrolled up */

static WrappedLine wrapped_buf[MAX_WRAPPED_LINES];
static int wrapped_count = 0;

static SendQueue send_q;

#define MAX_NAMES_NICKS 512
#define MAX_NICK_TOKEN 128

static char names_buf_chan[128] = {0};
static char names_buf_nicks[MAX_NAMES_NICKS][MAX_NICK_TOKEN];
static int names_buf_count = 0;

static void reset_names_buffer(void) {
    names_buf_chan[0] = '\0';
    names_buf_count = 0;
}

static void add_names_token(const char *tok) {
    if (!tok || tok[0] == '\0' || names_buf_count >= MAX_NAMES_NICKS) {
        return;
    }
    snprintf(names_buf_nicks[names_buf_count],
             sizeof(names_buf_nicks[names_buf_count]), "%s", tok);
    names_buf_count++;
}


static WINDOW *ui_input_win = NULL;
static int ui_max_x = 80;
static const char *ui_input_buf = "";
static int ui_input_len = 0;
static int ui_input_cursor = 0;

static void sync_ui_input_state(WINDOW *input_win, int max_x,
                                 const char *buf, int len, int cursor) {
    ui_input_win = input_win;
    ui_max_x = max_x;
    ui_input_buf = buf ? buf : "";
    ui_input_len = len;
    ui_input_cursor = cursor;
}

enum {
    PAIR_CHAT = 1,
    PAIR_INPUT = 2,
    PAIR_SELF = 3,
    PAIR_STATUS = 4
};

/* ---------------- Input History Helpers ---------------- */

static void input_history_init(InputHistory *ih) {
    memset(ih, 0, sizeof(*ih));
    ih->pos = -1;
}

static const char *input_history_get_by_age(const InputHistory *ih, int age) {
    if (!ih || age < 0 || age >= ih->count) {
        return "";
    }
    int idx = (ih->start + ih->count - 1 - age) % MAX_INPUT_HISTORY;
    return ih->entries[idx];
}

static void input_history_record(InputHistory *ih, const char *line) {
    if (!ih || !line || line[0] == '\0') {
        return;
    }
    if (ih->count > 0 && strcmp(input_history_get_by_age(ih, 0), line) == 0) {
        ih->pos = -1;
        ih->draft[0] = '\0';
        ih->draft_len = 0;
        return;
    }

    int idx = (ih->start + ih->count) % MAX_INPUT_HISTORY;
    if (ih->count < MAX_INPUT_HISTORY) {
        ih->count++;
    } else {
        ih->start = (ih->start + 1) % MAX_INPUT_HISTORY;
    }
    snprintf(ih->entries[idx], sizeof(ih->entries[idx]), "%s", line);
    ih->pos = -1;
    ih->draft[0] = '\0';
    ih->draft_len = 0;
}

static void apply_text_to_input_buf(const char *src, char *input_buf,
                                    int *input_len, int *input_cursor) {
    snprintf(input_buf, INPUT_BUF_SIZE, "%s", src ? src : "");
    *input_len = (int)strlen(input_buf);
    *input_cursor = *input_len;
}

static int input_history_step_up(InputHistory *ih, char *input_buf,
                                 int *input_len, int *input_cursor) {
    if (!ih || ih->count <= 0) {
        return 0;
    }
    if (ih->pos == -1) {
        int copy_len = *input_len;
        if (copy_len >= INPUT_BUF_SIZE) {
            copy_len = INPUT_BUF_SIZE - 1;
        }
        memcpy(ih->draft, input_buf, (size_t)copy_len);
        ih->draft[copy_len] = '\0';
        ih->draft_len = copy_len;
        ih->pos = 0;
    } else if (ih->pos + 1 < ih->count) {
        ih->pos++;
    } else {
        return 0;
    }

    apply_text_to_input_buf(input_history_get_by_age(ih, ih->pos),
                            input_buf, input_len, input_cursor);
    return 1;
}

static int input_history_step_down(InputHistory *ih, char *input_buf,
                                   int *input_len, int *input_cursor) {
    if (!ih || ih->pos < 0) {
        return 0;
    }
    ih->pos--;
    if (ih->pos >= 0) {
        apply_text_to_input_buf(input_history_get_by_age(ih, ih->pos),
                                input_buf, input_len, input_cursor);
    } else {
        apply_text_to_input_buf(ih->draft, input_buf, input_len, input_cursor);
        *input_len = ih->draft_len;
        if (*input_cursor > *input_len) {
            *input_cursor = *input_len;
        }
    }
    return 1;
}

/* ---------------- ASCII Display Helpers ---------------- */

static int ascii_is_printable(unsigned char c) {
    return (c >= 0x20 && c <= 0x7E);
}

static int ascii_display_cols(const char *s, int byte_len) {
    if (!s || byte_len <= 0) {
        return 0;
    }
    return byte_len;
}

static int ascii_prefix_bytes_for_cols(const char *s, int len, int max_cols) {
    if (!s || len <= 0 || max_cols <= 0) {
        return 0;
    }
    return (len < max_cols) ? len : max_cols;
}

static void draw_ascii_at(WINDOW *win, int y, int x, const char *str, int max_bytes, int use_move) {
    if (!win || !str) {
        return;
    }
    int len = (int)strlen(str);
    if (max_bytes >= 0 && max_bytes < len) {
        len = max_bytes;
    }
    if (len <= 0) {
        return;
    }
    if (use_move) {
        mvwaddnstr(win, y, x, str, len);
    } else {
        waddnstr(win, str, len);
    }
}

/* ---------------- Console & Layout Helpers ---------------- */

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
        return 78;
    }
    int wy = 0, wx = 0;
    getmaxyx(chat_win, wy, wx);
    (void)wy;
    int w = wx - 2;
    return (w > 2) ? w : 2;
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

static void wrap_entry_into(short pair, const char *text, int max_cols) {
    if (max_cols < 2) {
        max_cols = 2;
    }

    if (!text || text[0] == '\0') {
        push_wrapped_chunk(pair, "", 0);
        return;
    }

    int total = (int)strlen(text);
    int pos = 0;

    while (pos < total) {
        int cols = 0;
        int i = pos;
        int last_space_idx = -1;
        int last_space_cols = 0;

        while (i < total) {
            unsigned char c = (unsigned char)text[i];
            if (cols + 1 > max_cols && cols > 0) {
                break;
            }
            if (c == ' ') {
                last_space_idx = i;
                last_space_cols = cols;
            }
            cols++;
            i++;
        }

        if (i >= total) {
            push_wrapped_chunk(pair, text + pos, total - pos);
            break;
        }

        if (last_space_idx > pos && last_space_cols > 0) {
            int seg_len = last_space_idx - pos;
            push_wrapped_chunk(pair, text + pos, seg_len);
            pos = last_space_idx + 1;
            while (pos < total && text[pos] == ' ') {
                pos++;
            }
        } else {
            int seg_len = (i > pos) ? (i - pos) : 1;
            push_wrapped_chunk(pair, text + pos, seg_len);
            pos += seg_len;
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
        int max_line_cols = (wx > 2) ? (wx - 2) : 1;
        int line_len = (int)strlen(wrapped_buf[i].text);
        int fit_bytes = ascii_prefix_bytes_for_cols(wrapped_buf[i].text, line_len, max_line_cols);
        int used_cols = (fit_bytes > 0) ? ascii_display_cols(wrapped_buf[i].text, fit_bytes) : 0;

        if (has_colors()) {
            wattron(chat_win, COLOR_PAIR(wrapped_buf[i].pair));
        }
        if (fit_bytes > 0) {
            draw_ascii_at(chat_win, row, 0, wrapped_buf[i].text, fit_bytes, 1);
        }
        if (has_colors()) {
            wattroff(chat_win, COLOR_PAIR(wrapped_buf[i].pair));
            wattron(chat_win, COLOR_PAIR(PAIR_CHAT));
        }
        if (wx > used_cols + 1) {
            mvwhline(chat_win, row, used_cols, ' ', wx - used_cols - 1);
        }
        if (has_colors()) {
            wattroff(chat_win, COLOR_PAIR(PAIR_CHAT));
        }
        row++;
    }

    if (scroll_offset > 0 && wy > 1 && wx > 1) {
        char bar[128];
        snprintf(bar, sizeof(bar), "[Scrolled up %d | PgUp/PgDn]", scroll_offset);
        if (has_colors()) {
            wattron(chat_win, COLOR_PAIR(PAIR_STATUS));
        }
        mvwhline(chat_win, wy - 1, 0, ' ', wx - 1);
        mvwaddnstr(chat_win, wy - 1, 0, bar, wx - 2);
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
        clearok(curscr, TRUE);
        touchwin(chat_win);
        render_chat_window(chat_win);
    }
}

static void generate_default_nick(char *buf, size_t size) {
    unsigned int hex4 = (unsigned int)(rand() & 0xFFFF);
    snprintf(buf, size, "bic-user-%04X", hex4);
}

static void print_usage(const char *prog) {
    printf("Usage: %s [-s server] [-p port] [-n nick] [-c channel] [-k key] [-P password] [-h]\n", prog);
    printf("  -s <server>    IRC server host (default: irc.libera.chat)\n");
    printf("  -p <port>      IRC server port (default: 6667)\n");
    printf("  -n <nick>      Nickname (default: bic-user-XXXX random 4-digit hex)\n");
    printf("  -c <channel>   Channel to join (default: #pantasya)\n");
    printf("  -k <key>       Channel key for joining password-protected channels\n");
    printf("  -P <password>  Server connection password (PASS)\n");
    printf("  -h, --help     Show this help message\n");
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
    if (has_colors()) {
        wbkgd(input_win, COLOR_PAIR(PAIR_INPUT));
    }
    werase(input_win);
    if (max_x <= 0) {
        return;
    }
    if (has_colors()) {
        wattron(input_win, COLOR_PAIR(PAIR_INPUT));
        mvwhline(input_win, 0, 0, ' ', max_x);
    }
    touchwin(input_win);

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

    int avail_cols = max_x - prompt_len;
    if (avail_cols < 1) {
        avail_cols = 1;
    }

    int cursor_col_in_buf = ascii_display_cols(buf, cursor);
    int start_col = 0;
    if (cursor_col_in_buf >= avail_cols) {
        start_col = cursor_col_in_buf - avail_cols + 1;
    }
    if (start_col < 0) {
        start_col = 0;
    }

    int start_byte = ascii_prefix_bytes_for_cols(buf, len, start_col);
    int vis_bytes = ascii_prefix_bytes_for_cols(buf + start_byte, len - start_byte, avail_cols);

    if (vis_bytes > 0) {
        draw_ascii_at(input_win, 0, prompt_len, buf + start_byte, vis_bytes, 1);
    }

    int cur_col = prompt_len + (cursor_col_in_buf - start_col);
    if (cur_col < prompt_len) {
        cur_col = prompt_len;
    }
    if (cur_col >= max_x) {
        cur_col = max_x - 1;
    }
    if (has_colors()) {
        wattroff(input_win, COLOR_PAIR(PAIR_INPUT));
    }
    wmove(input_win, 0, cur_col);
    wnoutrefresh(input_win);
    doupdate();
}

static void append_chat_line(WINDOW *chat_win, short pair, const char *text) {
    char clean[1024];
    size_t j = 0;
    if (text) {
        for (size_t i = 0; text[i] != '\0' && j < sizeof(clean) - 1; ) {
            unsigned char c = (unsigned char)text[i];

            /* Strip mIRC color codes: 0x03 followed by up to 2 digits and optional ,2 digits */
            if (c == 0x03) {
                i++;
                int fg = 0;
                while (fg < 2 && text[i] >= '0' && text[i] <= '9') {
                    i++;
                    fg++;
                }
                if (fg > 0 && text[i] == ',' && text[i + 1] >= '0' && text[i + 1] <= '9') {
                    i++; /* skip ',' */
                    int bg = 0;
                    while (bg < 2 && text[i] >= '0' && text[i] <= '9') {
                        i++;
                        bg++;
                    }
                }
                continue;
            }

            /* Convert tabs to a single space */
            if (c == '\t') {
                clean[j++] = ' ';
                i++;
                continue;
            }

            /* Replace control characters, DEL, and non-ASCII bytes with '?' */
            if (!ascii_is_printable(c)) {
                clean[j++] = '?';
                i++;
                continue;
            }

            clean[j++] = (char)c;
            i++;
        }
    }
    clean[j] = '\0';

    record_history(pair, clean, chat_win);

    if (!chat_win) {
        return;
    }
    render_chat_window(chat_win);
    if (ui_input_win) {
        redraw_input_line(ui_input_win, ui_max_x, ui_input_buf, ui_input_len, ui_input_cursor);
    } else {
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

    scrollok(*chat_win, FALSE);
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
    record_history(PAIR_STATUS, note, *chat_win);

    rebuild_wrapped_lines(*chat_win);
    render_chat_window(*chat_win);
    redraw_input_line(*input_win, *max_x, input_buf, input_len, input_cursor);
}

/* ---------------- Partial Send & Receive Helpers ---------------- */

/* Returns 1 if flushed (or empty), 0 if would block / still pending, -1 on fatal error. */
static int flush_send_queue(SOCKET sock, WINDOW *chat_win) {
    while (send_q.len > 0) {
        int sent = send(sock, send_q.buf, send_q.len, 0);
        if (sent > 0) {
            if (sent < send_q.len) {
                memmove(send_q.buf, send_q.buf + sent, (size_t)(send_q.len - sent));
            }
            send_q.len -= sent;
        } else if (sent == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
                return 0;
            }
            append_status(chat_win, "[send() failed: %d]", err);
            return -1;
        } else {
            return 0;
        }
    }
    return 1;
}

/* Appends raw bytes to send_q and attempts an immediate partial/full flush. */
static int enqueue_and_flush(SOCKET sock, WINDOW *chat_win, const char *data, int len) {
    if (!data || len <= 0) {
        return 1;
    }
    if (send_q.len + len > (int)sizeof(send_q.buf)) {
        if (flush_send_queue(sock, chat_win) < 0) {
            return -1;
        }
        int avail = (int)sizeof(send_q.buf) - send_q.len;
        if (avail <= 0) {
            append_status(chat_win, "[Send buffer full; dropping outbound chunk]");
            return -1;
        }
        if (len > avail) {
            len = avail;
        }
    }

    memcpy(send_q.buf + send_q.len, data, (size_t)len);
    send_q.len += len;

    return flush_send_queue(sock, chat_win);
}

static void send_raw_line(SOCKET sock, WINDOW *chat_win, const char *line) {
    if (!line) {
        return;
    }
    char sanitized[IRC_MAX_PAYLOAD + 1];
    size_t j = 0;
    for (size_t i = 0; line[i] != '\0' && j < IRC_MAX_PAYLOAD; i++) {
        unsigned char c = (unsigned char)line[i];
        if (ascii_is_printable(c)) {
            sanitized[j++] = (char)c;
        }
    }
    sanitized[j] = '\0';

    char wire[IRC_MAX_LINE + 1];
    int n = snprintf(wire, sizeof(wire), "%s\r\n", sanitized);
    if (n > 0 && n < (int)sizeof(wire)) {
        enqueue_and_flush(sock, chat_win, wire, n);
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

static const char *skip_irc_tags_and_prefix(const char *line,
                                            char *sender, size_t sender_size) {
    const char *p = line;
    snprintf(sender, sender_size, "unknown");

    if (*p == '@') {
        const char *sp = strchr(p, ' ');
        if (!sp) {
            return NULL;
        }
        p = sp + 1;
        while (*p == ' ') {
            p++;
        }
    }

    if (*p == ':') {
        p++;
        const char *sp = strchr(p, ' ');
        if (!sp) {
            return NULL;
        }
        const char *bang = p;
        while (bang < sp && *bang != '!') {
            bang++;
        }
        size_t nlen = (size_t)(bang - p);
        if (nlen == 0) {
            nlen = (size_t)(sp - p);
        }
        if (nlen >= sender_size) {
            nlen = sender_size - 1;
        }
        memcpy(sender, p, nlen);
        sender[nlen] = '\0';

        p = sp + 1;
        while (*p == ' ') {
            p++;
        }
    }

    return p;
}

static int try_format_privmsg(const char *line, char *out, size_t out_size) {
    char sender[128];
    const char *p = skip_irc_tags_and_prefix(line, sender, sizeof(sender));
    if (!p || strncmp(p, "PRIVMSG ", 8) != 0) {
        return 0;
    }

    p += 8;
    while (*p == ' ') {
        p++;
    }

    const char *target_end = strchr(p, ' ');
    if (!target_end) {
        return 0;
    }

    char target[128];
    size_t tlen = (size_t)(target_end - p);
    if (tlen == 0 || tlen >= sizeof(target)) {
        return 0;
    }
    memcpy(target, p, tlen);
    target[tlen] = '\0';

    const char *msg = target_end + 1;
    while (*msg == ' ') {
        msg++;
    }
    if (*msg == ':') {
        msg++;
    }

    if (target[0] == '#') {
        snprintf(out, out_size, "--> %s <%s> %s", target, sender, msg);
    } else {
        snprintf(out, out_size, "--> %s <%s> %s", nick, sender, msg);
    }
    return 1;
}

static int try_format_join(const char *line, char *out, size_t out_size) {
    char sender[128];
    const char *p = skip_irc_tags_and_prefix(line, sender, sizeof(sender));
    if (!p || strncmp(p, "JOIN ", 5) != 0) {
        return 0;
    }

    p += 5;
    while (*p == ' ') {
        p++;
    }
    if (*p == ':') {
        p++;
    }
    if (*p == '\0') {
        return 0;
    }

    char channel[128];
    size_t clen = 0;
    while (p[clen] != '\0' && p[clen] != ' ' && clen < sizeof(channel) - 1) {
        clen++;
    }
    if (clen == 0) {
        return 0;
    }
    memcpy(channel, p, clen);
    channel[clen] = '\0';

    snprintf(out, out_size, "--> %s * %s has joined", channel, sender);
    return 1;
}

static int try_format_part(const char *line, char *out, size_t out_size) {
    char sender[128];
    const char *p = skip_irc_tags_and_prefix(line, sender, sizeof(sender));
    if (!p || strncmp(p, "PART ", 5) != 0) {
        return 0;
    }

    p += 5;
    while (*p == ' ') {
        p++;
    }
    if (*p == ':') {
        p++;
    }
    if (*p == '\0') {
        return 0;
    }

    char channel[128];
    size_t clen = 0;
    while (p[clen] != '\0' && p[clen] != ' ' && clen < sizeof(channel) - 1) {
        clen++;
    }
    if (clen == 0) {
        return 0;
    }
    memcpy(channel, p, clen);
    channel[clen] = '\0';

    p += clen;
    while (*p == ' ') {
        p++;
    }
    if (*p == ':') {
        p++;
    }

    const char *reason = (*p != '\0') ? p : "Left";
    snprintf(out, out_size, "--> %s * %s has left (%s)", channel, sender, reason);
    return 1;
}

static int try_format_quit(const char *line, char *out, size_t out_size) {
    char sender[128];
    const char *p = skip_irc_tags_and_prefix(line, sender, sizeof(sender));
    if (!p || strncmp(p, "QUIT", 4) != 0) {
        return 0;
    }

    p += 4;
    if (*p != '\0' && *p != ' ') {
        return 0;
    }
    while (*p == ' ') {
        p++;
    }
    if (*p == ':') {
        p++;
    }

    const char *reason = (*p != '\0') ? p : "Quit";
    snprintf(out, out_size, "--> * %s has quit (%s)", sender, reason);
    return 1;
}

static int try_format_nick(const char *line, char *out, size_t out_size) {
    char sender[128];
    const char *p = skip_irc_tags_and_prefix(line, sender, sizeof(sender));
    if (!p || strncmp(p, "NICK", 4) != 0) {
        return 0;
    }

    p += 4;
    if (*p != '\0' && *p != ' ') {
        return 0;
    }
    while (*p == ' ') {
        p++;
    }
    if (*p == ':') {
        p++;
    }
    if (*p == '\0') {
        return 0;
    }

    char new_nick[128];
    size_t nlen = 0;
    while (p[nlen] != '\0' && p[nlen] != ' ' && p[nlen] != '\r' && p[nlen] != '\n' &&
           nlen < sizeof(new_nick) - 1) {
        nlen++;
    }
    if (nlen == 0) {
        return 0;
    }
    memcpy(new_nick, p, nlen);
    new_nick[nlen] = '\0';

    if (nick && strcmp(sender, nick) == 0) {
        set_nick(new_nick);
    }

    snprintf(out, out_size, "--> * %s is now known as %s", sender, new_nick);
    return 1;
}

static int try_format_kick(const char *line, char *out, size_t out_size) {
    char kicker[128];
    const char *p = skip_irc_tags_and_prefix(line, kicker, sizeof(kicker));
    if (!p || strncmp(p, "KICK ", 5) != 0) {
        return 0;
    }

    p += 5;
    while (*p == ' ') {
        p++;
    }
    if (*p == '\0') {
        return 0;
    }

    char channel[128];
    size_t clen = 0;
    while (p[clen] != '\0' && p[clen] != ' ' && clen < sizeof(channel) - 1) {
        clen++;
    }
    if (clen == 0) {
        return 0;
    }
    memcpy(channel, p, clen);
    channel[clen] = '\0';

    p += clen;
    while (*p == ' ') {
        p++;
    }
    if (*p == '\0') {
        return 0;
    }

    char kicked[128];
    size_t klen = 0;
    while (p[klen] != '\0' && p[klen] != ' ' && klen < sizeof(kicked) - 1) {
        klen++;
    }
    if (klen == 0) {
        return 0;
    }
    memcpy(kicked, p, klen);
    kicked[klen] = '\0';

    p += klen;
    while (*p == ' ') {
        p++;
    }
    if (*p == ':') {
        p++;
    }

    const char *reason = (*p != '\0') ? p : "Kicked";
    snprintf(out, out_size, "--> %s * %s was kicked by %s (%s)",
             channel, kicked, kicker, reason);
    return 1;
}

#if defined(_WIN32)
#define NAMES_STRCASECMP _stricmp
#else
#define NAMES_STRCASECMP strcasecmp
#endif

static int names_rank_order(const char *tok) {
    if (!tok || tok[0] == '\0') {
        return 99;
    }
    switch ((unsigned char)tok[0]) {
        case '~': return 0;
        case '&': return 1;
        case '@': return 2;
        case '%': return 3;
        case '+': return 4;
        default:  return 5;
    }
}

static const char *names_bare_nick(const char *tok) {
    if (!tok) {
        return "";
    }
    if (names_rank_order(tok) < 5) {
        return tok + 1;
    }
    return tok;
}

static int compare_names_tokens(const void *a, const void *b) {
    const char *sa = (const char *)a;
    const char *sb = (const char *)b;

    int ra = names_rank_order(sa);
    int rb = names_rank_order(sb);
    if (ra != rb) {
        return (ra < rb) ? -1 : 1;
    }

    int cmp = NAMES_STRCASECMP(names_bare_nick(sa), names_bare_nick(sb));
    if (cmp != 0) {
        return cmp;
    }
    return strcmp(sa, sb);
}

static void flush_names_pretty(WINDOW *chat_win) {
    const char *label = (names_buf_chan[0] != '\0') ? names_buf_chan : chan;
    if (!label || label[0] == '\0') {
        label = "(channel)";
    }

    if (names_buf_count <= 0) {
        append_status(chat_win, "[NAMES %s: no users listed]", label);
        reset_names_buffer();
        return;
    }

    qsort(names_buf_nicks, (size_t)names_buf_count,
          sizeof(names_buf_nicks[0]), compare_names_tokens);

    append_status(chat_win, "[NAMES %s (%d)]", label, names_buf_count);

    int i = 0;
    while (i < names_buf_count) {
        int rank = names_rank_order(names_buf_nicks[i]);
        int start = i;
        while (i < names_buf_count && names_rank_order(names_buf_nicks[i]) == rank) {
            i++;
        }
        int group_count = i - start;

        const char *group_name = "Users";
        switch (rank) {
            case 0: group_name = "Owners (~)";   break;
            case 1: group_name = "Admins (&)";   break;
            case 2: group_name = "Ops (@)";      break;
            case 3: group_name = "Half-ops (%)"; break;
            case 4: group_name = "Voiced (+)";   break;
            default: group_name = "Users";       break;
        }

        char row[512];
        int n = snprintf(row, sizeof(row), "  [%s %d] ", group_name, group_count);
        size_t pos = (n > 0 && (size_t)n < sizeof(row)) ? (size_t)n : 0;

        for (int g = start; g < i; g++) {
            const char *bare = names_bare_nick(names_buf_nicks[g]);
            int has_item = (g > start);
            size_t need = strlen(bare) + (has_item ? 2 : 0);

            if (pos + need >= sizeof(row) - 1) {
                append_chat_line(chat_win, PAIR_CHAT, row);
                n = snprintf(row, sizeof(row), "    %s", bare);
                pos = (n > 0 && (size_t)n < sizeof(row)) ? (size_t)n : 0;
            } else {
                if (has_item) {
                    pos += (size_t)snprintf(row + pos, sizeof(row) - pos, ", ");
                }
                pos += (size_t)snprintf(row + pos, sizeof(row) - pos, "%s", bare);
            }
        }

        if (pos > 0) {
            append_chat_line(chat_win, PAIR_CHAT, row);
        }
    }

    reset_names_buffer();
}

static int try_handle_names_numeric(WINDOW *chat_win, const char *line) {
    char prefix_sender[128];
    const char *p = skip_irc_tags_and_prefix(line, prefix_sender, sizeof(prefix_sender));
    if (!p) {
        return 0;
    }

    if (strncmp(p, "353 ", 4) == 0) {
        p += 4;
        while (*p == ' ') p++;

        const char *sp = strchr(p, ' ');
        if (!sp) return 1;
        p = sp + 1;
        while (*p == ' ') p++;

        if (*p == '=' || *p == '*' || *p == '@') {
            p++;
            while (*p == ' ') p++;
        }

        sp = strchr(p, ' ');
        if (!sp) return 1;
        size_t clen = (size_t)(sp - p);
        if (clen > 0 && clen < sizeof(names_buf_chan)) {
            if (names_buf_chan[0] != '\0' &&
                strncmp(names_buf_chan, p, clen) != 0 &&
                names_buf_count > 0) {
                flush_names_pretty(chat_win);
            }
            memcpy(names_buf_chan, p, clen);
            names_buf_chan[clen] = '\0';
        }

        p = sp + 1;
        while (*p == ' ') p++;
        if (*p == ':') p++;

        while (*p != '\0') {
            while (*p == ' ') p++;
            if (*p == '\0') break;
            const char *end = p;
            while (*end != '\0' && *end != ' ') end++;
            size_t tlen = (size_t)(end - p);
            if (tlen > 0 && tlen < MAX_NICK_TOKEN) {
                char tok[MAX_NICK_TOKEN];
                memcpy(tok, p, tlen);
                tok[tlen] = '\0';
                add_names_token(tok);
            }
            p = end;
        }
        return 1;
    }

    if (strncmp(p, "366 ", 4) == 0) {
        p += 4;
        while (*p == ' ') p++;
        const char *sp = strchr(p, ' ');
        if (sp) {
            p = sp + 1;
            while (*p == ' ') p++;
            const char *cend = p;
            while (*cend != '\0' && *cend != ' ') cend++;
            size_t clen = (size_t)(cend - p);
            if (clen > 0 && clen < sizeof(names_buf_chan) && names_buf_chan[0] == '\0') {
                memcpy(names_buf_chan, p, clen);
                names_buf_chan[clen] = '\0';
            }
        }
        flush_names_pretty(chat_win);
        return 1;
    }

    return 0;
}

static void handle_irc_line(SOCKET sock, WINDOW *chat_win, char *line) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
        line[--len] = '\0';
    }
    if (len == 0) {
        return;
    }

    if (try_handle_names_numeric(chat_win, line)) {
        return;
    }

    char formatted[1024];
    const char *display = formatted;
    if (!try_format_privmsg(line, formatted, sizeof(formatted)) &&
        !try_format_join(line, formatted, sizeof(formatted)) &&
        !try_format_part(line, formatted, sizeof(formatted)) &&
        !try_format_quit(line, formatted, sizeof(formatted)) &&
        !try_format_nick(line, formatted, sizeof(formatted)) &&
        !try_format_kick(line, formatted, sizeof(formatted))) {
        snprintf(formatted, sizeof(formatted), "--> %s", line);
    }

    append_chat_line(chat_win, PAIR_CHAT, display);

    if (strncmp(line, "PING ", 5) == 0) {
        char pong[1040];
        snprintf(pong, sizeof(pong), "PONG %s", line + 5);
        send_raw_line(sock, chat_win, pong);
        char pong_out[1060];
        snprintf(pong_out, sizeof(pong_out), "<-- %s", pong);
        append_chat_line(chat_win, PAIR_SELF, pong_out);
    }
}

static void send_privmsg_chunked(SOCKET sock, WINDOW *chat_win,
                                 const char *target, const char *text,
                                 int log_as_direct_pm) {
    if (!target || target[0] == '\0' || !text || text[0] == '\0') {
        return;
    }

    int prefix_len = (int)strlen("PRIVMSG ") + (int)strlen(target) + (int)strlen(" :");
    int max_msg_bytes = IRC_MAX_PAYLOAD - prefix_len;
    if (max_msg_bytes < 1) {
        append_status(chat_win, "[Target name too long to send PRIVMSG]");
        return;
    }

    int total = (int)strlen(text);
    int pos = 0;

    while (pos < total) {
        int rem = total - pos;
        int chunk_len = rem;

        if (rem > max_msg_bytes) {
            int cut = max_msg_bytes;
            int last_space = -1;
            for (int i = cut - 1; i > 0; i--) {
                if (text[pos + i] == ' ') {
                    last_space = i;
                    break;
                }
            }
            if (last_space > 0) {
                chunk_len = last_space;
            } else {
                chunk_len = cut;
            }
        }

        char part[IRC_MAX_PAYLOAD + 1];
        if (chunk_len >= (int)sizeof(part)) {
            chunk_len = (int)sizeof(part) - 1;
        }
        memcpy(part, text + pos, (size_t)chunk_len);
        part[chunk_len] = '\0';

        char wire[IRC_MAX_PAYLOAD + 1];
        int wlen = snprintf(wire, sizeof(wire), "PRIVMSG %s :%s", target, part);
        if (wlen > 0 && wlen < (int)sizeof(wire)) {
            send_raw_line(sock, chat_win, wire);
        }

        char line_out[1280];
        if (log_as_direct_pm) {
            snprintf(line_out, sizeof(line_out), "<-- %s -> %s: %s", nick, target, part);
        } else {
            snprintf(line_out, sizeof(line_out), "<-- %s <%s> %s", chan, nick, part);
        }
        append_chat_line(chat_win, PAIR_SELF, line_out);

        pos += chunk_len;
        while (pos < total && text[pos] == ' ') {
            pos++;
        }
    }
}

/* Returns 1 if the client should quit, 0 otherwise. */
static int handle_user_input(SOCKET sock, WINDOW *chat_win,
                             InputHistory *ih, const char *input) {
    scroll_offset = 0;
    input_history_record(ih, input);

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

        if (strcmp(cmd, "c") == 0) {
            history_count = 0;
            history_start = 0;
            wrapped_count = 0;
            scroll_offset = 0;
            if (chat_win) {
                clearok(curscr, TRUE);
                touchwin(chat_win);
                render_chat_window(chat_win);
            }
            return 0;
        }

        if (strncmp(cmd, "e ", 2) == 0) {
            const char *arg = cmd + 2;
            while (*arg == ' ') arg++;
            if (*arg != '\0' && *chan != '\0') {
                send_privmsg_chunked(sock, chat_win, chan, arg, 0);
            }
            return 0;
        }

        if (strncmp(cmd, "j ", 2) == 0) {
            const char *arg = cmd + 2;
            while (*arg == ' ') arg++;
            if (*arg != '\0') {
                char wire[256];
                snprintf(wire, sizeof(wire), "JOIN %s", arg);
                send_raw_line(sock, chat_win, wire);

                char target_only[128];
                const char *sp = strchr(arg, ' ');
                if (sp) {
                    size_t tlen = (size_t)(sp - arg);
                    if (tlen >= sizeof(target_only)) {
                        tlen = sizeof(target_only) - 1;
                    }
                    memcpy(target_only, arg, tlen);
                    target_only[tlen] = '\0';
                    set_target(target_only);
                } else {
                    set_target(arg);
                }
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
                send_raw_line(sock, chat_win, wire);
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
                    send_privmsg_chunked(sock, chat_win, dest, text, 1);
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
                send_raw_line(sock, chat_win, wire);
                set_nick(arg);
                append_status(chat_win, "[Nickname set to %s]", nick);
            }
            return 0;
        }

        if (strncmp(cmd, "t ", 2) == 0) {
            const char *arg = cmd + 2;
            while (*arg == ' ') arg++;
            if (*arg != '\0' && *chan != '\0') {
                char wire[1040];
                snprintf(wire, sizeof(wire), "TOPIC %s :%s", chan, arg);
                send_raw_line(sock, chat_win, wire);
                char line_out[1280];
                snprintf(line_out, sizeof(line_out), "<-- %s", wire);
                append_chat_line(chat_win, PAIR_SELF, line_out);
            }
            return 0;
        }

        if (strcmp(cmd, "q") == 0 || strncmp(cmd, "q ", 2) == 0) {
            const char *reason = (cmd[1] == ' ') ? cmd + 2 : "Leaving";
            while (*reason == ' ') reason++;
            char wire[320];
            snprintf(wire, sizeof(wire), "QUIT :%s", *reason ? reason : "Leaving");
            send_raw_line(sock, chat_win, wire);
            flush_send_queue(sock, chat_win);
            return 1;
        }

        if (strcmp(cmd, "NAMES") == 0 || strcmp(cmd, "names") == 0) {
            if (*chan != '\0') {
                char wire[256];
                snprintf(wire, sizeof(wire), "NAMES %s", chan);
                send_raw_line(sock, chat_win, wire);
                char line_out[280];
                snprintf(line_out, sizeof(line_out), "<-- %s", wire);
                append_chat_line(chat_win, PAIR_SELF, line_out);
                return 0;
            }
        }

        send_raw_line(sock, chat_win, cmd);
        char raw_out[1060];
        snprintf(raw_out, sizeof(raw_out), "<-- %s", cmd);
        append_chat_line(chat_win, PAIR_SELF, raw_out);
        return 0;
    }

    if (*chan != '\0') {
        send_privmsg_chunked(sock, chat_win, chan, input, 0);
    } else {
        append_status(chat_win, "[No active target; use :j #channel or :s target]");
    }
    return 0;
}

int main(int argc, char *argv[]) {
    setlocale(LC_ALL, "C");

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
        } else if (strcmp(argv[i], "-k") == 0 && i + 1 < argc) {
            chan_key = argv[++i];
        } else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pass = argv[++i];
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
    scrollok(chat_win, FALSE);
    keypad(input_win, TRUE);
    nodelay(input_win, TRUE);

    init_ui_colors(chat_win, input_win);
    append_status(chat_win, "Connected to %s:%s as %s (target %s)", server, port, nick, chan);

    char input_buf[INPUT_BUF_SIZE] = {0};
    int input_len = 0;
    int input_cursor = 0;
    InputHistory input_hist;
    input_history_init(&input_hist);
    memset(&send_q, 0, sizeof(send_q));
    sync_ui_input_state(input_win, max_x, input_buf, input_len, input_cursor);
    redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);

    u_long mode = 1;
    ioctlsocket(sock, FIONBIO, &mode);

    char init_msgs[1280];
    int pos = 0;
    if (pass && pass[0] != '\0') {
        pos += snprintf(init_msgs + pos, sizeof(init_msgs) - (size_t)pos, "PASS %s\r\n", pass);
    }
    if (chan_key && chan_key[0] != '\0') {
        pos += snprintf(
            init_msgs + pos,
            sizeof(init_msgs) - (size_t)pos,
            "NICK %s\r\nUSER %s 0 * :MinGW User\r\nJOIN %s %s\r\n",
            nick,
            nick,
            chan,
            chan_key
        );
    } else {
        pos += snprintf(
            init_msgs + pos,
            sizeof(init_msgs) - (size_t)pos,
            "NICK %s\r\nUSER %s 0 * :MinGW User\r\nJOIN %s\r\n",
            nick,
            nick,
            chan
        );
    }
    if (pos > 0 && pos < (int)sizeof(init_msgs)) {
        enqueue_and_flush(sock, chat_win, init_msgs, pos);
    }

    char recv_buf[512];
    char line_buf[IRC_MAX_LINE + 1] = {0};
    int line_len = 0;

    while (1) {
        sync_ui_input_state(input_win, max_x, input_buf, input_len, input_cursor);
        int cur_r = 0, cur_c = 0;
        if (is_termresized() || (get_console_rows_cols(&cur_r, &cur_c) && (cur_r != max_y || cur_c != max_x))) {
            handle_window_resize(&chat_win, &input_win, &max_y, &max_x,
                                 input_buf, input_len, input_cursor);
        }

        fd_set readfds;
        fd_set writefds;
        FD_ZERO(&readfds);
        FD_ZERO(&writefds);
        FD_SET(sock, &readfds);
        if (send_q.len > 0) {
            FD_SET(sock, &writefds);
        }

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 10000;

        int ready = select(0, &readfds, (send_q.len > 0) ? &writefds : NULL, NULL, &tv);
        if (ready == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err != WSAEINTR) {
                append_status(chat_win, "[select() failed: %d]", err);
                break;
            }
        } else {
            if (send_q.len > 0 && FD_ISSET(sock, &writefds)) {
                if (flush_send_queue(sock, chat_win) < 0) {
                    break;
                }
            }

            if (FD_ISSET(sock, &readfds)) {
                int bytes = recv(sock, recv_buf, sizeof(recv_buf) - 1, 0);
                if (bytes > 0) {
                    for (int i = 0; i < bytes; i++) {
                        char c = recv_buf[i];
                        if (c == '\n') {
                            if (line_len > 0 && line_buf[line_len - 1] == '\r') {
                                line_len--;
                            }
                            line_buf[line_len] = '\0';
                            handle_irc_line(sock, chat_win, line_buf);
                            line_len = 0;
                        } else {
                            if (line_len >= IRC_MAX_LINE) {
                                if (line_len > 0 && line_buf[line_len - 1] == '\r') {
                                    line_len--;
                                }
                                line_buf[line_len] = '\0';
                                handle_irc_line(sock, chat_win, line_buf);
                                line_len = 0;
                            }
                            line_buf[line_len++] = c;
                        }
                    }
                } else if (bytes == 0 || (bytes == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK)) {
                    append_status(chat_win, "[Disconnected from server]");
                    break;
                }
            }
        }

        int ch = wgetch(input_win);
        if (ch != ERR) {
            int is_key = (ch >= KEY_MIN);
            if (is_key && ch == KEY_RESIZE) {
                handle_window_resize(&chat_win, &input_win, &max_y, &max_x,
                                     input_buf, input_len, input_cursor);
                continue;
            }
            if (is_key && ch == KEY_PPAGE) {
                int step = get_chat_visible_rows(chat_win) - 1;
                if (step < 1) step = 1;
                scroll_chat(chat_win, step);
                if (input_win) {
                    touchwin(input_win);
                }
                redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);
                continue;
            }
            if (is_key && ch == KEY_NPAGE) {
                int step = get_chat_visible_rows(chat_win) - 1;
                if (step < 1) step = 1;
                scroll_chat(chat_win, -step);
                if (input_win) {
                    touchwin(input_win);
                }
                redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);
                continue;
            }

            int dirty = 0;
            if (!is_key && (ch == '\n' || ch == '\r')) {
                if (input_len > 0) {
                    int should_quit = handle_user_input(sock, chat_win, &input_hist, input_buf);
                    input_len = 0;
                    input_cursor = 0;
                    input_buf[0] = '\0';
                    if (should_quit) {
                        break;
                    }
                }
                dirty = 1;
            } else if (is_key && ch == KEY_UP) {
                if (input_history_step_up(&input_hist, input_buf, &input_len, &input_cursor)) {
                    dirty = 1;
                }
            } else if (is_key && ch == KEY_DOWN) {
                if (input_history_step_down(&input_hist, input_buf, &input_len, &input_cursor)) {
                    dirty = 1;
                }
            } else if (is_key && ch == KEY_LEFT) {
                if (input_cursor > 0) {
                    input_cursor--;
                    dirty = 1;
                }
            } else if (is_key && ch == KEY_RIGHT) {
                if (input_cursor < input_len) {
                    input_cursor++;
                    dirty = 1;
                }
            } else if (is_key && ch == KEY_HOME) {
                if (input_cursor != 0) {
                    input_cursor = 0;
                    dirty = 1;
                }
            } else if (is_key && ch == KEY_END) {
                if (input_cursor != input_len) {
                    input_cursor = input_len;
                    dirty = 1;
                }
            } else if (is_key && ch == KEY_DC) {
                if (input_cursor < input_len) {
                    memmove(&input_buf[input_cursor],
                            &input_buf[input_cursor + 1],
                            (size_t)(input_len - input_cursor));
                    input_len--;
                    input_hist.pos = -1;
                    dirty = 1;
                }
            } else if ((!is_key && (ch == 127 || ch == 8)) || (is_key && ch == KEY_BACKSPACE)) {
                if (input_cursor > 0) {
                    memmove(&input_buf[input_cursor - 1],
                            &input_buf[input_cursor],
                            (size_t)(input_len - input_cursor + 1));
                    input_cursor--;
                    input_len--;
                    input_hist.pos = -1;
                    dirty = 1;
                }
            } else if (!is_key && ascii_is_printable((unsigned char)ch)) {
                if (input_len + 1 < INPUT_BUF_SIZE - 1) {
                    memmove(&input_buf[input_cursor + 1],
                            &input_buf[input_cursor],
                            (size_t)(input_len - input_cursor + 1));
                    input_buf[input_cursor] = (char)ch;
                    input_cursor++;
                    input_len++;
                    input_hist.pos = -1;
                    dirty = 1;
                }
            }

            if (dirty) {
                redraw_input_line(input_win, max_x, input_buf, input_len, input_cursor);
            }
        }
    }

    sync_ui_input_state(NULL, max_x, "", 0, 0);
    if (input_win) {
        werase(input_win);
        wrefresh(input_win);
        delwin(input_win);
    }
    if (chat_win) {
        werase(chat_win);
        wrefresh(chat_win);
        delwin(chat_win);
    }
    clear();
    refresh();
    endwin();

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != INVALID_HANDLE_VALUE && hOut != NULL) {
        CONSOLE_SCREEN_BUFFER_INFO csbi;
        if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
            DWORD cells = (DWORD)csbi.dwSize.X * (DWORD)csbi.dwSize.Y;
            DWORD written = 0;
            COORD origin = { 0, 0 };
            FillConsoleOutputCharacterA(hOut, ' ', cells, origin, &written);
            FillConsoleOutputAttribute(hOut, csbi.wAttributes, cells, origin, &written);
            SetConsoleCursorPosition(hOut, origin);
        }
    }

    closesocket(sock);
    WSACleanup();
    return 0;
}
