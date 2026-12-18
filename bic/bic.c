#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <curses.h>
#include <locale.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#define BIC_VERSION "0.1.0"
#define MAX_HIST 1024
#define MAX_WRAP 8192
#define IN_SZ 1024
#define IH_MAX 200
#define SEND_SZ 16384
#define IRC_LINE 512
#define IRC_PAY (IRC_LINE - 2)
#define NAMES_MAX 512
#define NICK_TOK 128

enum { P_CHAT = 1, P_IN, P_SELF, P_STAT };

typedef struct { char t[1024]; short p; } Entry;
typedef struct { char t[512]; short p; } WLine;
typedef struct { char e[IH_MAX][IN_SZ], draft[IN_SZ]; int cnt, start, pos, dlen; } IHist;
typedef struct { char b[SEND_SZ]; int len; } SQ;

/* Connection & UI state */
static const char *srv = "irc.libera.chat", *prt = "6667", *pass = NULL;
static char nbuf[32] = "bic-user-0000", tbuf[128] = "";
static const char *nick = nbuf, *chan = tbuf, *u_buf = "";
static Entry hbuf[MAX_HIST]; static int hcnt, hstart;
static WLine wbuf[MAX_WRAP]; static int wcnt, soff;
static WINDOW *u_in; static int u_mx = 80, u_len, u_cur, u_sc;
static SQ sq;
static char nchan[128], nnicks[NAMES_MAX][NICK_TOK]; static int ncnt;

/* String & input helpers */
static int is_asc(unsigned char c) { return c >= 0x20 && c <= 0x7E; }
static int is_word_ch(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
static int word_left(const char *b, int cur) {
    while (cur > 0 && !is_word_ch((unsigned char)b[cur - 1])) cur--;
    while (cur > 0 &&  is_word_ch((unsigned char)b[cur - 1])) cur--;
    return cur;
}
static int word_right(const char *b, int len, int cur) {
    while (cur < len &&  is_word_ch((unsigned char)b[cur])) cur++;
    while (cur < len && !is_word_ch((unsigned char)b[cur])) cur++;
    return cur;
}
static const char *sp_skip(const char *p) { while (p && *p == ' ') p++; return p; }
static int tok_cpy(const char *p, char *o, size_t n, size_t *olen) {
    size_t k = 0;
    while (p[k] && p[k] != ' ' && p[k] != '\r' && p[k] != '\n' && k + 1 < n) k++;
    if (!k) return 0;
    memcpy(o, p, k); o[k] = '\0';
    if (olen) *olen = k;
    return 1;
}
static void set_str(char *dst, size_t n, const char *s, const char **alias) {
    if (s && *s) { snprintf(dst, n, "%s", s); if (alias) *alias = dst; }
}
static void sanitize(const char *s, char *d, size_t n) {
    size_t j = 0; if (!d || !n) return;
    for (size_t i = 0; s && s[i] && j + 1 < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x03) {
            i++; int f = 0;
            while (f < 2 && s[i] >= '0' && s[i] <= '9') { i++; f++; }
            if (f && s[i] == ',' && s[i + 1] >= '0' && s[i + 1] <= '9') {
                i++; int b = 0; while (b < 2 && s[i] >= '0' && s[i] <= '9') { i++; b++; }
            }
            i--; continue;
        }
        d[j++] = (c == '\t') ? ' ' : (is_asc(c) ? (char)c : '?');
    }
    d[j] = '\0';
}

/* Now-playing reader (%TEMP%\bmp.txt) */
static int read_now_playing(char *dst, size_t n) {
    if (!dst || n < 2) return 0;
    char dir[MAX_PATH] = {0}, path[MAX_PATH * 2] = {0};
    DWORD dl = GetTempPathA(sizeof(dir), dir);
    if (dl > 0 && dl < sizeof(dir)) {
        snprintf(path, sizeof(path), "%sbmp.txt", dir);
    } else {
        const char *env_temp = getenv("TEMP");
        if (!env_temp || !*env_temp) return 0;
        size_t el = strlen(env_temp);
        char sep = (env_temp[el - 1] == '\\' || env_temp[el - 1] == '/') ? '\0' : '\\';
        snprintf(path, sizeof(path), "%s%c%s", env_temp, sep ? sep : ' ', "bmp.txt");
        if (!sep) snprintf(path, sizeof(path), "%sbmp.txt", env_temp);
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    char raw[512] = {0};
    char *ok = fgets(raw, sizeof(raw), fp);
    fclose(fp);
    if (!ok) return 0;

    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == '\r' || raw[len - 1] == '\n')) raw[--len] = '\0';
    raw[len] = '\0';

    const char *p = sp_skip(raw);
    if (!*p) return 0;
    sanitize(p, dst, n);
    return dst[0] != '\0';
}

/* Console & curses layout helpers */
static void query_win_size(int *rows, int *cols) {
    HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE); CONSOLE_SCREEN_BUFFER_INFO cs;
    if (ho != INVALID_HANDLE_VALUE && ho && GetConsoleScreenBufferInfo(ho, &cs)) {
        int r = cs.srWindow.Bottom - cs.srWindow.Top + 1, c = cs.srWindow.Right - cs.srWindow.Left + 1;
        if (r > 0 && c > 0) { *rows = r; *cols = c; return; }
    }
    getmaxyx(stdscr, *rows, *cols);
}
static int wrap_w(WINDOW *w) { int y = 0, x = 0; if (!w) return 78; getmaxyx(w, y, x); (void)y; return x > 4 ? x - 2 : 2; }
static int vis_rows(WINDOW *w) { int y = 0, x = 0; if (!w) return 1; getmaxyx(w, y, x); (void)x; int r = soff > 0 ? y - 1 : y; return r > 1 ? r : 1; }
static int max_soff(WINDOW *w) { int m = wcnt - vis_rows(w); return m > 0 ? m : 0; }

static void push_wrap(short p, const char *s, int len) {
    if (len < 0) len = 0;
    if (len >= (int)sizeof(wbuf[0].t)) len = (int)sizeof(wbuf[0].t) - 1;
    int i = wcnt < MAX_WRAP ? wcnt++ : (memmove(wbuf, wbuf + 1, sizeof(WLine) * (MAX_WRAP - 1)), MAX_WRAP - 1);
    if (len > 0) memcpy(wbuf[i].t, s, (size_t)len);
    wbuf[i].t[len] = '\0'; wbuf[i].p = p;
}
static void wrap_text(short p, const char *t, int cols) {
    if (cols < 2) cols = 2;
    if (!t || !*t) { push_wrap(p, "", 0); return; }
    int tot = (int)strlen(t), pos = 0;
    while (pos < tot) {
        int i = pos, sp = -1;
        while (i < tot && i - pos < cols) { if (t[i] == ' ') sp = i; i++; }
        if (i >= tot) { push_wrap(p, t + pos, tot - pos); break; }
        int seg = (sp > pos) ? (sp - pos) : (i > pos ? i - pos : 1);
        push_wrap(p, t + pos, seg); pos += seg;
        while (pos < tot && t[pos] == ' ') pos++;
    }
}
static void rebuild_wrap(WINDOW *w) {
    int ww = wrap_w(w); wcnt = 0;
    for (int i = 0; i < hcnt; i++) { Entry *e = &hbuf[(hstart + i) % MAX_HIST]; wrap_text(e->p, e->t, ww); }
}
static void rec_hist(short p, const char *t, WINDOW *w) {
    int i = hcnt < MAX_HIST ? (hstart + hcnt++) % MAX_HIST : (hstart = (hstart + 1) % MAX_HIST, (hstart + MAX_HIST - 1) % MAX_HIST);
    snprintf(hbuf[i].t, sizeof(hbuf[i].t), "%s", t); hbuf[i].p = p;
    int prev = wcnt; wrap_text(p, hbuf[i].t, wrap_w(w));
    int add = wcnt - prev; if (add < 1) add = 1;
    if (soff > 0) { soff += add; if (soff >= wcnt) soff = wcnt > 0 ? wcnt - 1 : 0; }
}

static void draw_in(WINDOW *w, int mx, const char *b, int len, int cur) {
    if (!w || mx <= 0) return;
    if (cur < 0) cur = 0;
    if (cur > len) cur = len;

    const char *pr = "> ";
    int pl = 2;
    if (mx <= pl) {
        if (has_colors()) wattron(w, COLOR_PAIR(P_IN));
        mvwaddnstr(w, 0, 0, pr, mx);
        if (has_colors()) wattroff(w, COLOR_PAIR(P_IN));
        wmove(w, 0, mx - 1);
        wnoutrefresh(w);
        doupdate();
        return;
    }

    int av = mx - pl;
    if (cur < u_sc) u_sc = cur;
    if (cur >= u_sc + av) u_sc = cur - av + 1;
    if (len < av) u_sc = 0;
    else if (u_sc > len - av + 1) u_sc = len - av + 1;
    if (u_sc < 0) u_sc = 0;

    int vis = len - u_sc;
    if (vis > av) vis = av;

    if (has_colors()) wattron(w, COLOR_PAIR(P_IN));
    mvwaddnstr(w, 0, 0, pr, pl);
    if (vis > 0) mvwaddnstr(w, 0, pl, b + u_sc, vis);
    if (vis < av) mvwhline(w, 0, pl + vis, ' ', av - vis);
    if (has_colors()) wattroff(w, COLOR_PAIR(P_IN));

    int cc = pl + cur - u_sc;
    if (cc < pl) cc = pl;
    if (cc >= mx) cc = mx - 1;
    curs_set(1);
    wmove(w, 0, cc);
    wnoutrefresh(w);
    doupdate();
}
static void render_chat(WINDOW *w) {
    if (!w) return;
    int wy = 0, wx = 0; getmaxyx(w, wy, wx);
    if (wy <= 0 || wx <= 0) return;
    if (has_colors()) wbkgd(w, COLOR_PAIR(P_CHAT));
    werase(w);
    int mo = max_soff(w); if (soff > mo) soff = mo;
    int vr = (soff > 0 && wy > 1) ? wy - 1 : wy, end_i = wcnt - soff;
    if (end_i < 0) end_i = 0;
    int start_i = end_i - vr; if (start_i < 0) start_i = 0;
    for (int i = start_i, r = 0; i < end_i && r < vr; i++, r++) {
        int fit = (int)strlen(wbuf[i].t), mc = wx > 2 ? wx - 2 : 1;
        if (fit > mc) fit = mc;
        if (has_colors()) wattron(w, COLOR_PAIR(wbuf[i].p));
        if (fit > 0) mvwaddnstr(w, r, 0, wbuf[i].t, fit);
        if (has_colors()) { wattroff(w, COLOR_PAIR(wbuf[i].p)); wattron(w, COLOR_PAIR(P_CHAT)); }
        if (wx > fit + 1) mvwhline(w, r, fit, ' ', wx - fit - 1);
        if (has_colors()) wattroff(w, COLOR_PAIR(P_CHAT));
    }
    if (soff > 0 && wy > 1 && wx > 1) {
        char b[128]; snprintf(b, sizeof(b), "[Scrolled up %d | PgUp/PgDn]", soff);
        if (has_colors()) wattron(w, COLOR_PAIR(P_STAT));
        mvwhline(w, wy - 1, 0, ' ', wx - 1); mvwaddnstr(w, wy - 1, 0, b, wx - 2);
        if (has_colors()) wattroff(w, COLOR_PAIR(P_STAT));
    }
    wnoutrefresh(w);
}
static void sync_ui(WINDOW *w) { if (!w) return; render_chat(w); if (u_in) draw_in(u_in, u_mx, u_buf, u_len, u_cur); else doupdate(); }
static void add_line(WINDOW *w, short p, const char *t) { char c[1024]; sanitize(t, c, sizeof(c)); rec_hist(p, c, w); sync_ui(w); }
static void add_stat(WINDOW *w, const char *fmt, ...) { char m[512]; va_list a; va_start(a, fmt); vsnprintf(m, sizeof(m), fmt, a); va_end(a); add_line(w, P_STAT, m); }
static void clear_chat(WINDOW *w) { hcnt = hstart = wcnt = soff = 0; if (w) { clearok(curscr, TRUE); touchwin(w); sync_ui(w); } }
static void on_resize(WINDOW **cw, WINDOW **iw, int *my, int *mx, const char *b, int l, int c) {
    int nr = 0, nc = 0; query_win_size(&nr, &nc);
    if (nr > 0 && nc > 0) resize_term(nr, nc); else resize_term(0, 0);
    getmaxyx(stdscr, *my, *mx);
    if (*my < 2 || *mx < 1) return;
    clearok(curscr, TRUE);
    if (*iw) delwin(*iw);
    if (*cw) delwin(*cw);
    *cw = newwin(*my - 1, *mx, 0, 0); *iw = newwin(1, *mx, *my - 1, 0);
    if (!*cw || !*iw) return;
    u_in = *iw; u_mx = *mx; scrollok(*cw, FALSE); keypad(*iw, TRUE); nodelay(*iw, TRUE);
    if (has_colors()) { wbkgd(*cw, COLOR_PAIR(P_CHAT)); wbkgd(*iw, COLOR_PAIR(P_IN)); }
    werase(*cw); werase(*iw);
    rebuild_wrap(*cw); render_chat(*cw); draw_in(*iw, *mx, b, l, c);
}
static int step_hist(IHist *h, int dir, char *b, int *len, int *cur) {
    if (dir > 0) {
        if (!h->cnt) return 0;
        if (h->pos == -1) {
            int cl = *len < IN_SZ ? *len : IN_SZ - 1;
            memcpy(h->draft, b, (size_t)cl); h->draft[cl] = '\0'; h->dlen = cl; h->pos = 0;
        } else if (h->pos + 1 < h->cnt) h->pos++;
        else return 0;
        snprintf(b, IN_SZ, "%s", h->e[(h->start + h->cnt - 1 - h->pos) % IH_MAX]);
    } else {
        if (h->pos < 0) return 0;
        if (--h->pos >= 0) snprintf(b, IN_SZ, "%s", h->e[(h->start + h->cnt - 1 - h->pos) % IH_MAX]);
        else { memcpy(b, h->draft, (size_t)h->dlen + 1); *len = h->dlen; if (*cur > *len) *cur = *len; return 1; }
    }
    *len = (int)strlen(b); *cur = *len; return 1;
}

/* Network & IRC protocol */
static int flush_q(SOCKET s, WINDOW *w) {
    while (sq.len > 0) {
        int n = send(s, sq.b, sq.len, 0);
        if (n > 0) { if (n < sq.len) memmove(sq.b, sq.b + n, (size_t)(sq.len - n)); sq.len -= n; }
        else if (n == SOCKET_ERROR) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK || e == WSAEINTR) return 0;
            add_stat(w, "[send() failed: %d]", e); return -1;
        } else return 0;
    }
    return 1;
}
static int enq_send(SOCKET s, WINDOW *w, const char *d, int len) {
    if (!d || len <= 0) return 1;
    if (sq.len + len > (int)sizeof(sq.b)) {
        if (flush_q(s, w) < 0) return -1;
        int av = (int)sizeof(sq.b) - sq.len;
        if (av <= 0) { add_stat(w, "[Send buffer full]"); return -1; }
        if (len > av) len = av;
    }
    memcpy(sq.b + sq.len, d, (size_t)len); sq.len += len;
    return flush_q(s, w);
}
static void send_raw(SOCKET s, WINDOW *w, const char *line) {
    if (!line) return;
    char san[IRC_PAY + 1], wire[IRC_LINE + 1]; size_t j = 0;
    for (size_t i = 0; line[i] && j < IRC_PAY; i++) if (is_asc((unsigned char)line[i])) san[j++] = line[i];
    san[j] = '\0';
    int n = snprintf(wire, sizeof(wire), "%s\r\n", san);
    if (n > 0 && n < (int)sizeof(wire)) enq_send(s, w, wire, n);
}
static const char *strip_pfx(const char *line, char *snd, size_t n) {
    const char *p = line; snprintf(snd, n, "unknown");
    if (*p == '@') { const char *s = strchr(p, ' '); if (!s) return NULL; p = sp_skip(s + 1); }
    if (*p == ':') {
        p++; const char *s = strchr(p, ' '); if (!s) return NULL;
        const char *b = p; while (b < s && *b != '!') b++;
        size_t kl = (size_t)(b > p ? b - p : s - p); if (kl >= n) kl = n - 1;
        memcpy(snd, p, kl); snd[kl] = '\0'; p = sp_skip(s + 1);
    }
    return p;
}
static int nrank(const char *t) { if (!t || !*t) return 99; const char *f = strchr("~&@%+", t[0]); return f ? (int)(f - "~&@%+") : 5; }
static int cmp_names(const void *a, const void *b) {
    const char *x = (const char *)a, *y = (const char *)b;
    int rx = nrank(x), ry = nrank(y);
    if (rx != ry) return rx < ry ? -1 : 1;
    int c = _stricmp(rx < 5 ? x + 1 : x, ry < 5 ? y + 1 : y);
    return c ? c : strcmp(x, y);
}
static void flush_names(WINDOW *w) {
    const char *lbl = *nchan ? nchan : (*chan ? chan : "(channel)");
    if (!ncnt) { add_stat(w, "[NAMES %s: no users listed]", lbl); nchan[0] = '\0'; return; }
    qsort(nnicks, (size_t)ncnt, sizeof(nnicks[0]), cmp_names);
    add_stat(w, "[NAMES %s (%d)]", lbl, ncnt);
    const char *grp[] = {"Owners (~)", "Admins (&)", "Ops (@)", "Half-ops (%)", "Voiced (+)", "Users"};
    for (int i = 0; i < ncnt; ) {
        int rk = nrank(nnicks[i]), st = i; while (i < ncnt && nrank(nnicks[i]) == rk) i++;
        char row[512]; int n = snprintf(row, sizeof(row), "  [%s %d] ", grp[rk], i - st);
        size_t pos = n > 0 ? (size_t)n : 0;
        for (int g = st; g < i; g++) {
            const char *br = nrank(nnicks[g]) < 5 ? nnicks[g] + 1 : nnicks[g];
            size_t need = strlen(br) + (g > st ? 2 : 0);
            if (pos + need + 1 >= sizeof(row)) {
                add_line(w, P_CHAT, row); pos = (size_t)snprintf(row, sizeof(row), "    %s", br);
            } else pos += (size_t)snprintf(row + pos, sizeof(row) - pos, "%s%s", g > st ? ", " : "", br);
        }
        if (pos) add_line(w, P_CHAT, row);
    }
    nchan[0] = '\0'; ncnt = 0;
}
static int handle_names(WINDOW *w, const char *line) {
    char s[128]; const char *p = strip_pfx(line, s, sizeof(s)); if (!p) return 0;
    if (!strncmp(p, "353 ", 4)) {
        const char *sp = strchr(sp_skip(p + 4), ' '); if (!sp) return 1;
        p = sp_skip(sp + 1); if (*p == '=' || *p == '*' || *p == '@') p = sp_skip(p + 1);
        sp = strchr(p, ' '); if (!sp) return 1;
        size_t cl = (size_t)(sp - p);
        if (cl && cl < sizeof(nchan)) {
            if (*nchan && strncmp(nchan, p, cl) && ncnt) flush_names(w);
            memcpy(nchan, p, cl); nchan[cl] = '\0';
        }
        p = sp_skip(sp + 1); if (*p == ':') p++;
        while (*(p = sp_skip(p))) {
            char tk[NICK_TOK]; size_t tl = 0; if (!tok_cpy(p, tk, sizeof(tk), &tl)) break;
            if (ncnt < NAMES_MAX) snprintf(nnicks[ncnt++], sizeof(nnicks[0]), "%s", tk);
            p += tl;
        }
        return 1;
    }
    if (!strncmp(p, "366 ", 4)) {
        const char *sp = strchr(sp_skip(p + 4), ' ');
        if (sp) {
            char ct[128];
            if (tok_cpy(sp_skip(sp + 1), ct, sizeof(ct), NULL) && !*nchan) snprintf(nchan, sizeof(nchan), "%s", ct);
        }
        flush_names(w); return 1;
    }
    return 0;
}
static void fmt_ts(char *dst, size_t n) {
    time_t now = time(NULL);
    struct tm *tmv = NULL;
#if defined(_WIN32)
    tmv = localtime(&now);
    if (!tmv) { snprintf(dst, n, "[??:??:?? ??]"); return; }
    strftime(dst, n, "[%I:%M:%S %p]", tmv);
#else
    struct tm local_tm;
    if (!localtime_r(&now, &local_tm)) { snprintf(dst, n, "[??:??:?? ??]"); return; }
    strftime(dst, n, "[%I:%M:%S %p]", &local_tm);
#endif
}
static void handle_irc(SOCKET s, WINDOW *w, char *line) {
    size_t l = strlen(line);
    while (l && (line[l - 1] == '\r' || line[l - 1] == '\n')) line[--l] = '\0';
    if (!l || handle_names(w, line)) return;
    if (!strncmp(line, "PING ", 5)) {
        char pg[1040];
        snprintf(pg, sizeof(pg), "PONG %s", line + 5);
        send_raw(s, w, pg);
        return;
    }
    char ts[32]; fmt_ts(ts, sizeof(ts));
    char snd[128], out[1024], c1[128], c2[128]; size_t k1 = 0, k2 = 0;
    const char *p = strip_pfx(line, snd, sizeof(snd));
    if (p && !strncmp(p, "PRIVMSG ", 8)) {
        const char *arg = sp_skip(p + 8), *te = strchr(arg, ' ');
        if (te && (size_t)(te - arg) < sizeof(c1)) {
            size_t tl = (size_t)(te - arg); memcpy(c1, arg, tl); c1[tl] = '\0';
            const char *m = sp_skip(te + 1); if (*m == ':') m++;
            snprintf(out, sizeof(out), "--> %s %s <%s> %s", ts, c1[0] == '#' ? c1 : nick, snd, m);
        } else snprintf(out, sizeof(out), "--> %s %s", ts, line);
    } else if (p && !strncmp(p, "JOIN ", 5)) {
        const char *a = sp_skip(p + 5); if (*a == ':') a++;
        if (tok_cpy(a, c1, sizeof(c1), NULL)) snprintf(out, sizeof(out), "--> %s %s * %s has joined", ts, c1, snd);
        else snprintf(out, sizeof(out), "--> %s %s", ts, line);
    } else if (p && !strncmp(p, "PART ", 5)) {
        const char *a = sp_skip(p + 5); if (*a == ':') a++;
        if (tok_cpy(a, c1, sizeof(c1), &k1)) {
            const char *r = sp_skip(a + k1); if (*r == ':') r++;
            snprintf(out, sizeof(out), "--> %s %s * %s has left (%s)", ts, c1, snd, *r ? r : "Left");
        } else snprintf(out, sizeof(out), "--> %s %s", ts, line);
    } else if (p && !strncmp(p, "QUIT", 4) && (!p[4] || p[4] == ' ')) {
        const char *r = sp_skip(p + 4); if (*r == ':') r++;
        snprintf(out, sizeof(out), "--> %s * %s has quit (%s)", ts, snd, *r ? r : "Quit");
    } else if (p && !strncmp(p, "NICK", 4) && (!p[4] || p[4] == ' ')) {
        const char *a = sp_skip(p + 4); if (*a == ':') a++;
        if (tok_cpy(a, c1, sizeof(c1), NULL)) {
            if (!strcmp(snd, nick)) set_str(nbuf, sizeof(nbuf), c1, &nick);
            snprintf(out, sizeof(out), "--> %s * %s is now known as %s", ts, snd, c1);
        } else snprintf(out, sizeof(out), "--> %s %s", ts, line);
    } else if (p && !strncmp(p, "KICK ", 5)) {
        const char *a = sp_skip(p + 5);
        if (tok_cpy(a, c1, sizeof(c1), &k1) && tok_cpy(sp_skip(a + k1), c2, sizeof(c2), &k2)) {
            const char *r = sp_skip(sp_skip(a + k1) + k2); if (*r == ':') r++;
            snprintf(out, sizeof(out), "--> %s %s * %s was kicked by %s (%s)", ts, c1, c2, snd, *r ? r : "Kicked");
        } else snprintf(out, sizeof(out), "--> %s %s", ts, line);
    } else snprintf(out, sizeof(out), "--> %s %s", ts, line);
    add_line(w, P_CHAT, out);
}
static void send_pm(SOCKET s, WINDOW *w, const char *dst, const char *txt, int pm) {
    if (!dst || !*dst || !txt || !*txt) return;
    int maxm = IRC_PAY - 8 - (int)strlen(dst) - 2;
    if (maxm < 1) { add_stat(w, "[Target too long]"); return; }
    int tot = (int)strlen(txt), pos = 0;
    while (pos < tot) {
        int cut = tot - pos > maxm ? maxm : tot - pos;
        if (tot - pos > maxm) for (int i = cut - 1; i > 0; i--) if (txt[pos + i] == ' ') { cut = i; break; }
        char part[IRC_PAY + 1], wire[IRC_LINE + 1], lo[1280], ts[32];
        memcpy(part, txt + pos, (size_t)cut); part[cut] = '\0';
        snprintf(wire, sizeof(wire), "PRIVMSG %s :%s", dst, part); send_raw(s, w, wire);
        fmt_ts(ts, sizeof(ts));
        if (pm) snprintf(lo, sizeof(lo), "<-- %s %s -> %s: %s", ts, nick, dst, part);
        else snprintf(lo, sizeof(lo), "<-- %s %s <%s> %s", ts, chan, nick, part);
        add_line(w, P_SELF, lo); pos += cut; while (pos < tot && txt[pos] == ' ') pos++;
    }
}

/* Command dispatch */
static int on_cmd(SOCKET s, WINDOW *w, const char *c) {
    if (!strcmp(c, "b") || !strncmp(c, "b ", 2)) {
        if (!*chan) { add_stat(w, "[No active target; use :j #channel or :s target]"); return 0; }
        char now_playing[512];
        if (!read_now_playing(now_playing, sizeof(now_playing))) {
            add_stat(w, "[NowPlaying unavailable: %%TEMP%%\\bmp.txt missing or empty]");
            return 0;
        }
        char msg[600];
        snprintf(msg, sizeof(msg), "is now listening to %s", now_playing);
        send_pm(s, w, chan, msg, 0);
        return 0;
    }
    if (!strcmp(c, "c") || !strncmp(c, "c ", 2)) { clear_chat(w); return 0; }
    if (!strncmp(c, "j ", 2)) {
        const char *a = sp_skip(c + 2);
        if (*a) {
            char wr[256], to[128]; snprintf(wr, sizeof(wr), "JOIN %s", a); send_raw(s, w, wr);
            set_str(tbuf, sizeof(tbuf), tok_cpy(a, to, sizeof(to), NULL) ? to : a, &chan); add_stat(w, "[Joined %s]", chan);
        }
        return 0;
    }
    if (c[0] == 'l' && (!c[1] || c[1] == ' ')) {
        const char *a = sp_skip(c + 1), *pt = *a ? a : chan;
        if (*pt) { char wr[256]; snprintf(wr, sizeof(wr), "PART %s", pt); send_raw(s, w, wr); add_stat(w, "[Left %s]", pt); }
        return 0;
    }
    if (!strncmp(c, "m ", 2)) {
        const char *p = sp_skip(c + 2); char d[128]; size_t dl = 0;
        if (tok_cpy(p, d, sizeof(d), &dl)) { const char *txt = sp_skip(p + dl); if (*txt) send_pm(s, w, d, txt, 1); }
        return 0;
    }
    if (!strncmp(c, "s ", 2)) {
        const char *a = sp_skip(c + 2);
        if (*a) { set_str(tbuf, sizeof(tbuf), a, &chan); add_stat(w, "[Active target: %s]", chan); }
        return 0;
    }
    if (!strcmp(c, "q") || !strncmp(c, "q ", 2)) {
        const char *r = c[1] == ' ' ? sp_skip(c + 2) : "Leaving";
        char wr[320]; snprintf(wr, sizeof(wr), "QUIT :%s", *r ? r : "Leaving");
        send_raw(s, w, wr); flush_q(s, w); return 1;
    }
    send_raw(s, w, c);
    char ts[32], ro[1100]; fmt_ts(ts, sizeof(ts));
    snprintf(ro, sizeof(ro), "<-- %s %s", ts, c); add_line(w, P_SELF, ro);
    return 0;
}

static void term_exit_home(void) {
    HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE); CONSOLE_SCREEN_BUFFER_INFO cs; COORD h = {0, 0}; DWORD n = 0;
    if (ho != INVALID_HANDLE_VALUE && ho && GetConsoleScreenBufferInfo(ho, &cs)) {
        DWORD cells = (DWORD)(cs.dwSize.X * cs.dwSize.Y);
        FillConsoleOutputCharacterA(ho, ' ', cells, h, &n);
        FillConsoleOutputAttribute(ho, cs.wAttributes, cells, h, &n);
        SetConsoleCursorPosition(ho, h);
    }
    printf("\x1b[2J\x1b[H"); fflush(stdout);
}

int main(int argc, char *argv[]) {
    setlocale(LC_ALL, "C"); srand((unsigned)time(NULL));
    snprintf(nbuf, sizeof(nbuf), "bic-user-%04X", (unsigned)(rand() & 0xFFFF));
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") && i + 1 < argc) srv = argv[++i];
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) prt = argv[++i];
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) set_str(nbuf, sizeof(nbuf), argv[++i], &nick);
        else if (!strcmp(argv[i], "-k") && i + 1 < argc) pass = argv[++i];
        else if (!strcmp(argv[i], "-v")) { printf("bic %s\n", BIC_VERSION); return 0; }
        else { fprintf(stderr, "Usage: %s [-h host] [-p port] [-n nick] [-k pass] [-v]\n", argv[0]); return 1; }
    }
    WSADATA wsa; if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 1;
    struct addrinfo hints = {0}, *res = NULL; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(srv, prt, &hints, &res) || !res) { WSACleanup(); return 1; }
    SOCKET sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock == INVALID_SOCKET || connect(sock, res->ai_addr, (int)res->ai_addrlen) == SOCKET_ERROR) {
        freeaddrinfo(res); if (sock != INVALID_SOCKET) closesocket(sock); WSACleanup(); return 1;
    }
    freeaddrinfo(res);
    initscr(); cbreak(); noecho(); curs_set(1); nodelay(stdscr, TRUE);
    int my = 0, mx = 0; query_win_size(&my, &mx);
    if (my < 2 || mx < 1) { endwin(); closesocket(sock); WSACleanup(); return 1; }
    resize_term(my, mx); getmaxyx(stdscr, my, mx);
    WINDOW *cw = newwin(my - 1, mx, 0, 0), *iw = newwin(1, mx, my - 1, 0);
    scrollok(cw, FALSE); keypad(iw, TRUE); nodelay(iw, TRUE);
    if (has_colors()) {
        start_color();
        init_pair(P_CHAT, COLOR_WHITE, COLOR_BLACK); init_pair(P_IN, COLOR_BLACK, COLOR_CYAN);
        init_pair(P_SELF, COLOR_GREEN, COLOR_BLACK); init_pair(P_STAT, COLOR_YELLOW, COLOR_BLACK);
        wbkgd(cw, COLOR_PAIR(P_CHAT)); wbkgd(iw, COLOR_PAIR(P_IN)); werase(cw); werase(iw);
    }
    char ibuf[IN_SZ] = {0}, rbuf[512], lbuf[IRC_LINE + 1] = {0};
    int ilen = 0, icur = 0, llen = 0; IHist ih = {.pos = -1}; memset(&sq, 0, sizeof(sq));
    u_in = iw; u_mx = mx; u_buf = ibuf; u_len = ilen; u_cur = icur; u_sc = 0;
    add_stat(cw, "Connected to %s:%s as %s", srv, prt, nick); draw_in(iw, mx, ibuf, ilen, icur);
    u_long nb = 1; ioctlsocket(sock, FIONBIO, &nb); char reg[1024];
    int rp = pass && *pass ? snprintf(reg, sizeof(reg), "PASS %s\r\n", pass) : 0;
    rp += snprintf(reg + rp, sizeof(reg) - (size_t)rp, "NICK %s\r\nUSER %s 0 * :BIC IRC Client\r\n", nick, nick);
    enq_send(sock, cw, reg, rp);
    while (1) {
        u_in = iw; u_mx = mx; u_buf = ibuf; u_len = ilen; u_cur = icur;
        HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE); CONSOLE_SCREEN_BUFFER_INFO cs;
        if (is_termresized() || (ho != INVALID_HANDLE_VALUE && ho && GetConsoleScreenBufferInfo(ho, &cs) &&
            ((cs.srWindow.Bottom - cs.srWindow.Top + 1) != my || (cs.srWindow.Right - cs.srWindow.Left + 1) != mx)))
            on_resize(&cw, &iw, &my, &mx, ibuf, ilen, icur);
        fd_set rf, wf; FD_ZERO(&rf); FD_ZERO(&wf); FD_SET(sock, &rf);
        if (sq.len > 0) FD_SET(sock, &wf);
        struct timeval tv = {0, 10000};
        if (select(0, &rf, sq.len ? &wf : NULL, NULL, &tv) == SOCKET_ERROR && WSAGetLastError() != WSAEINTR) break;
        if (sq.len > 0 && FD_ISSET(sock, &wf) && flush_q(sock, cw) < 0) break;
        if (FD_ISSET(sock, &rf)) {
            int b = recv(sock, rbuf, sizeof(rbuf) - 1, 0);
            if (b > 0) {
                for (int i = 0; i < b; i++) {
                    if (rbuf[i] == '\n') {
                        if (llen && lbuf[llen - 1] == '\r') llen--;
                        lbuf[llen] = '\0'; handle_irc(sock, cw, lbuf); llen = 0;
                    } else {
                        if (llen >= IRC_LINE) { lbuf[llen] = '\0'; handle_irc(sock, cw, lbuf); llen = 0; }
                        lbuf[llen++] = rbuf[i];
                    }
                }
            } else if (!b || WSAGetLastError() != WSAEWOULDBLOCK) { add_stat(cw, "[Disconnected from server]"); break; }
        }
        int d = 0, quit = 0, ch;
        while ((ch = wgetch(iw)) != ERR) {
            if (ch == KEY_RESIZE) {
                on_resize(&cw, &iw, &my, &mx, ibuf, ilen, icur);
                d = 0;
                continue;
            }
            if (ch == KEY_PPAGE || ch == KEY_NPAGE) {
                int st = vis_rows(cw) - 1;
                soff += (ch == KEY_PPAGE) ? (st > 0 ? st : 1) : -(st > 0 ? st : 1);
                if (soff < 0) soff = 0;
                if (soff > max_soff(cw)) soff = max_soff(cw);
                clearok(curscr, TRUE); touchwin(cw); render_chat(cw);
                touchwin(iw); d = 1;
                continue;
            }
            if (ch == '\n' || ch == '\r') {
                if (ilen > 0) {
                    soff = 0;
                    if (!ih.cnt || strcmp(ih.e[(ih.start + ih.cnt - 1) % IH_MAX], ibuf)) {
                        int idx = ih.cnt < IH_MAX
                            ? (ih.start + ih.cnt++) % IH_MAX
                            : (ih.start = (ih.start + 1) % IH_MAX, (ih.start + IH_MAX - 1) % IH_MAX);
                        snprintf(ih.e[idx], IN_SZ, "%s", ibuf);
                    }
                    ih.pos = -1;
                    const char *cmd = ibuf[0] == ':' ? ibuf + 1 : NULL;
                    while (cmd && (*cmd == ' ' || *cmd == '\t')) cmd++;
                    int q = cmd
                        ? (*cmd ? on_cmd(sock, cw, cmd) : (render_chat(cw), doupdate(), 0))
                        : (*chan ? (send_pm(sock, cw, chan, ibuf, 0), 0)
                                 : (add_stat(cw, "[No active target; use :j #channel or :s target]"), 0));
                    ilen = icur = u_sc = ibuf[0] = 0;
                    if (q) { quit = 1; break; }
                }
                d = 1;
            } else if (ch == KEY_UP) {
                d |= step_hist(&ih, 1, ibuf, &ilen, &icur);
            } else if (ch == KEY_DOWN) {
                d |= step_hist(&ih, -1, ibuf, &ilen, &icur);
            } else if (ch == KEY_LEFT) {
                if (icur > 0) { icur--; d = 1; }
            } else if (ch == KEY_RIGHT) {
                if (icur < ilen) { icur++; d = 1; }
#ifdef CTL_LEFT
            } else if (ch == CTL_LEFT) {
                int nc = word_left(ibuf, icur);
                if (nc != icur) { icur = nc; d = 1; }
#endif
#ifdef CTL_RIGHT
            } else if (ch == CTL_RIGHT) {
                int nc = word_right(ibuf, ilen, icur);
                if (nc != icur) { icur = nc; d = 1; }
#endif
            } else if (ch == KEY_HOME || ch == 1) {
                if (icur != 0) { icur = 0; d = 1; }
            } else if (ch == KEY_END || ch == 5) {
                if (icur != ilen) { icur = ilen; d = 1; }
            } else if (ch == 21) {
                if (icur > 0) {
                    memmove(ibuf, ibuf + icur, (size_t)(ilen - icur + 1));
                    ilen -= icur; icur = 0; ih.pos = -1; d = 1;
                }
            } else if (ch == 11) {
                if (icur < ilen) {
                    ilen = icur; ibuf[ilen] = '\0'; ih.pos = -1; d = 1;
                }
            } else if (ch == 23
#ifdef CTL_BKSP
                       || ch == CTL_BKSP
#endif
            ) {
                if (icur > 0) {
                    int st = word_left(ibuf, icur);
                    memmove(ibuf + st, ibuf + icur, (size_t)(ilen - icur + 1));
                    ilen -= (icur - st); icur = st; ih.pos = -1; d = 1;
                }
#ifdef CTL_DEL
            } else if (ch == CTL_DEL) {
                if (icur < ilen) {
                    int en = word_right(ibuf, ilen, icur);
                    memmove(ibuf + icur, ibuf + en, (size_t)(ilen - en + 1));
                    ilen -= (en - icur); ih.pos = -1; d = 1;
                }
#endif
            } else if (ch == KEY_DC) {
                if (icur < ilen) {
                    memmove(ibuf + icur, ibuf + icur + 1, (size_t)(ilen-- - icur));
                    ih.pos = -1; d = 1;
                }
            } else if (ch == 127 || ch == 8 || ch == KEY_BACKSPACE) {
                if (icur > 0) {
                    memmove(ibuf + icur - 1, ibuf + icur, (size_t)(ilen-- - icur + 1));
                    icur--; ih.pos = -1; d = 1;
                }
            } else if (ch < KEY_MIN && is_asc((unsigned char)ch) && ilen + 1 < IN_SZ - 1) {
                memmove(ibuf + icur + 1, ibuf + icur, (size_t)(ilen++ - icur + 1));
                ibuf[icur++] = (char)ch;
                ih.pos = -1; d = 1;
            }
        }
        if (quit) break;
        if (d) draw_in(iw, mx, ibuf, ilen, icur);
    }
    u_in = NULL; if (iw) { werase(iw); wrefresh(iw); delwin(iw); } if (cw) { werase(cw); wrefresh(cw); delwin(cw); }
    clear(); refresh(); endwin(); term_exit_home(); closesocket(sock); WSACleanup(); return 0;
}