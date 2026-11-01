/* pomodoro.c - Full-screen terminal Pomodoro calculator and timer (C99, MSYS2 UCRT64 gcc / POSIX). */
/* Build: gcc -std=c99 -O2 -Wall -Wextra -o pomodoro pomodoro.c */

#ifndef _WIN32
/* Expose termios and ioctl features on POSIX systems. */
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <stdarg.h>
#include <signal.h>

#ifdef _WIN32
#include <windows.h>
#include <conio.h>
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#else
#include <unistd.h>
#include <termios.h>
#include <sys/ioctl.h>
#endif

#define MAX_CYCLES 500
#define MAX_PHASES (MAX_CYCLES * 2)
#define BAR_WIDTH 40

typedef enum { PH_WORK, PH_SHORT, PH_LONG } PhaseKind;

typedef struct {
    PhaseKind kind;
    int minutes;
    int number; /* pomodoro number this phase belongs to (1-based) */
} Phase;

typedef struct {
    int work;       /* work length in minutes */
    int short_brk;  /* short break length in minutes */
    int long_brk;   /* long break length in minutes */
    int cycles;     /* number of pomodoros */
    int long_every; /* long break after every N pomodoros */
} Config;

enum {
    K_NONE = 0,
    K_CTRL_C = 3,
    K_BS = 127,
    K_ENTER = 13,
    K_ESC = 27,
    K_UP = 1000,
    K_DOWN,
    K_LEFT,
    K_RIGHT,
    K_PGUP,
    K_PGDN
};

static volatile sig_atomic_t g_quit = 0;

/* ---------- platform layer ---------- */

#ifdef _WIN32
static int g_stdin_console = 0;
static int g_used_stty = 0;
static unsigned char g_inq[64];
static int g_inq_len = 0, g_inq_pos = 0;
#else
static struct termios g_orig_termios;
static int g_have_termios = 0;
#endif

static long long now_ms(void)
{
#ifdef _WIN32
    return (long long)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000L;
#endif
}

static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static void get_term_size(int *rows, int *cols)
{
    *rows = 24;
    *cols = 80;
#ifdef _WIN32
    {
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
            *rows = info.srWindow.Bottom - info.srWindow.Top + 1;
            *cols = info.srWindow.Right - info.srWindow.Left + 1;
        }
    }
#else
    {
        struct winsize ws;
        if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0) {
            *rows = ws.ws_row;
            *cols = ws.ws_col;
        }
    }
#endif
}

/* Returns one raw input byte, or -1 when nothing is pending. */
static int raw_byte(void)
{
#ifdef _WIN32
    if (g_stdin_console) {
        if (!_kbhit()) return -1;
        return _getch();
    }
    if (g_inq_pos >= g_inq_len) {
        HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
        DWORD avail = 0, got = 0;
        if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL) || avail == 0) return -1;
        if (avail > sizeof g_inq) avail = (DWORD)sizeof g_inq;
        if (!ReadFile(h, g_inq, avail, &got, NULL) || got == 0) return -1;
        g_inq_len = (int)got;
        g_inq_pos = 0;
    }
    return g_inq[g_inq_pos++];
#else
    {
        unsigned char c;
        if (read(0, &c, 1) == 1) return c;
        return -1;
    }
#endif
}

/* Returns a normalized key code (ASCII, or a K_* constant), or K_NONE. */
static int read_key(void)
{
    int c = raw_byte();
    if (c < 0) return K_NONE;
#ifdef _WIN32
    if (g_stdin_console && (c == 0 || c == 0xE0)) {
        switch (_getch()) {
        case 72: return K_UP;
        case 80: return K_DOWN;
        case 75: return K_LEFT;
        case 77: return K_RIGHT;
        case 73: return K_PGUP;
        case 81: return K_PGDN;
        default: return K_NONE;
        }
    }
    if (!g_stdin_console && c == 27) {
#else
    if (c == 27) {
#endif
        int d = raw_byte();
        if (d < 0) return K_ESC;
        if (d == '[' || d == 'O') {
            int e = raw_byte();
            if (e == 'A') return K_UP;
            if (e == 'B') return K_DOWN;
            if (e == 'C') return K_RIGHT;
            if (e == 'D') return K_LEFT;
            if (e == '5' || e == '6') {
                (void)raw_byte();
                return e == '5' ? K_PGUP : K_PGDN;
            }
            while (e >= 0 && !(e >= '@' && e <= '~')) e = raw_byte();
        }
        return K_NONE;
    }
    if (c == '\n') return K_ENTER;
    if (c == 8) return K_BS;
    return c;
}

/* Waits up to ms milliseconds for a key press. */
static int wait_key(int ms)
{
    long long end = now_ms() + ms;
    for (;;) {
        int k = read_key();
        if (k != K_NONE) return k;
        if (g_quit || now_ms() >= end) return K_NONE;
        sleep_ms(10);
    }
}

static void ring(void)
{
#ifdef _WIN32
    int i;
    for (i = 0; i < 3; i++) {
        Beep(880, 150);
        Sleep(60);
    }
#else
    fputs("\a", stdout);
    fflush(stdout);
#endif
}

static void term_leave(void)
{
    fputs("\x1b[0m\x1b[?25h\x1b[?1049l", stdout);
    fflush(stdout);
#ifdef _WIN32
    if (g_used_stty) {
        system("stty icanon echo 2>nul");
        g_used_stty = 0;
    }
#else
    if (g_have_termios) {
        tcsetattr(0, TCSANOW, &g_orig_termios);
        g_have_termios = 0;
    }
#endif
}

static void term_enter(void)
{
#ifdef _WIN32
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    SetConsoleOutputCP(CP_UTF8);
    if (hout != INVALID_HANDLE_VALUE && GetConsoleMode(hout, &mode)) {
        SetConsoleMode(hout, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
    g_stdin_console = (hin != INVALID_HANDLE_VALUE && GetConsoleMode(hin, &mode)) ? 1 : 0;
    if (!g_stdin_console) {
        /* Under mintty stdin is a pty pipe, so switch the tty to non-canonical mode. */
        if (system("stty -icanon -echo 2>nul") == 0) g_used_stty = 1;
    }
#else
    if (tcgetattr(0, &g_orig_termios) == 0) {
        struct termios t = g_orig_termios;
        t.c_lflag &= (tcflag_t) ~(ICANON | ECHO);
        t.c_cc[VMIN] = 0;
        t.c_cc[VTIME] = 0;
        tcsetattr(0, TCSANOW, &t);
        g_have_termios = 1;
    }
#endif
    atexit(term_leave);
    fputs("\x1b[?1049h\x1b[?25l\x1b[2J", stdout);
    fflush(stdout);
}

static void on_sigint(int sig)
{
    (void)sig;
    g_quit = 1;
}

/* ---------- frame buffer ---------- */

static char g_buf[32768];
static size_t g_len = 0;

static void out(const char *fmt, ...)
{
    va_list ap;
    int n;
    if (g_len >= sizeof g_buf - 1) return;
    va_start(ap, fmt);
    n = vsnprintf(g_buf + g_len, sizeof g_buf - g_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        g_len += (size_t)n;
        if (g_len >= sizeof g_buf) g_len = sizeof g_buf - 1;
    }
}

static void eol(void)
{
    out("\x1b[K\r\n");
}

static void frame_begin(void)
{
    g_len = 0;
    g_buf[0] = '\0';
    out("\x1b[H");
}

static void frame_end(void)
{
    out("\x1b[K\x1b[J");
    fwrite(g_buf, 1, g_len, stdout);
    fflush(stdout);
}

/* Display width where non-ASCII characters count as two columns. */
static int dispw(const char *s)
{
    int w = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c & 0xC0) == 0x80) continue;
        w += (c < 0x80) ? 1 : 2;
    }
    return w;
}

static void out_pad(const char *s, int width)
{
    int w = dispw(s);
    out("%s", s);
    while (w++ < width) out(" ");
}

static void out_rule(void)
{
    int i;
    out(" ");
    for (i = 0; i < 64; i++) out("-");
}

/* ---------- calculation ---------- */

static Config default_config(void)
{
    Config c = {25, 5, 15, 4, 4};
    return c;
}

static const char *kind_name(PhaseKind k)
{
    switch (k) {
    case PH_WORK:  return "作業";
    case PH_SHORT: return "短い休憩";
    default:       return "長い休憩";
    }
}

static const char *kind_fg(PhaseKind k)
{
    return k == PH_WORK ? "91" : (k == PH_SHORT ? "92" : "96");
}

static const char *kind_bg(PhaseKind k)
{
    return k == PH_WORK ? "41" : (k == PH_SHORT ? "42" : "46");
}

/* Builds the phase list; no break is appended after the last pomodoro. */
static int build_plan(const Config *c, Phase *ph)
{
    int n = 0, i;
    for (i = 1; i <= c->cycles; i++) {
        ph[n].kind = PH_WORK;
        ph[n].minutes = c->work;
        ph[n].number = i;
        n++;
        if (i < c->cycles) {
            int is_long = (i % c->long_every) == 0;
            ph[n].kind = is_long ? PH_LONG : PH_SHORT;
            ph[n].minutes = is_long ? c->long_brk : c->short_brk;
            ph[n].number = i;
            n++;
        }
    }
    return n;
}

static int total_minutes(const Config *c, int cycles)
{
    int total = 0, i;
    for (i = 1; i <= cycles; i++) {
        total += c->work;
        if (i < cycles) total += (i % c->long_every == 0) ? c->long_brk : c->short_brk;
    }
    return total;
}

/* Largest pomodoro count whose total time fits in the given minutes. */
static int fit_cycles(const Config *c, int avail)
{
    int n = 0;
    while (n < MAX_CYCLES && total_minutes(c, n + 1) <= avail) n++;
    return n;
}

static void fmt_duration(char *buf, size_t size, int minutes)
{
    if (minutes >= 60) snprintf(buf, size, "%d時間%02d分", minutes / 60, minutes % 60);
    else snprintf(buf, size, "%d分", minutes);
}

static void fmt_clock(char *buf, size_t size, time_t t)
{
    struct tm tmv = *localtime(&t);
    snprintf(buf, size, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
}

static int parse_int(const char *s, int min, int max, int *out_v)
{
    char *end;
    long v;
    if (!s || !*s) return -1;
    v = strtol(s, &end, 10);
    if (*end != '\0' || v < min || v > max) return -1;
    *out_v = (int)v;
    return 0;
}

/* Accepts minutes ("90") or a clock time ("23:30") and yields minutes from now. */
static int parse_avail(const char *s, int *minutes)
{
    const char *colon = strchr(s, ':');
    if (!colon) return parse_int(s, 1, 9999, minutes);
    {
        char *e1, *e2;
        long h = strtol(s, &e1, 10);
        long m;
        time_t now, target;
        struct tm tmv;
        if (e1 != colon) return -1;
        m = strtol(colon + 1, &e2, 10);
        if (*e2 != '\0' || e2 == colon + 1) return -1;
        if (h < 0 || h > 23 || m < 0 || m > 59) return -1;
        now = time(NULL);
        tmv = *localtime(&now);
        tmv.tm_hour = (int)h;
        tmv.tm_min = (int)m;
        tmv.tm_sec = 0;
        tmv.tm_isdst = -1;
        target = mktime(&tmv);
        if (target <= now) {
            tmv.tm_mday++;
            tmv.tm_isdst = -1;
            target = mktime(&tmv);
        }
        *minutes = (int)(difftime(target, now) / 60.0);
        return 0;
    }
}

/* ---------- setup screen ---------- */

enum { F_WORK, F_SHORT, F_LONG, F_EVERY, F_CYCLES, F_MANUAL, F_COUNT };

typedef struct {
    Config cfg;
    int manual;
    int field;
    int plan_scroll;
    char msg[160];
    int input_active;
    int input_kind; /* 0: edit selected field, 1: available time */
    char input_buf[16];
} App;

static void setting_row(int sel, const char *label, const char *value)
{
    if (sel) out("\x1b[7m");
    out(sel ? " > " : "   ");
    out_pad(label, 20);
    out_pad(value, 24);
    if (sel) out("\x1b[0m");
}

static void draw_setup(App *a)
{
    Phase ph[MAX_PHASES];
    int rows, cols, prow, n, maxs, i, work = 0, brk = 0;
    char v[64], d1[48], d2[48], d3[48], c1[16];
    time_t now = time(NULL);
    struct tm tmv = *localtime(&now);
    const Config *c = &a->cfg;

    get_term_size(&rows, &cols);
    prow = rows - 16;
    if (prow < 4) prow = 4;
    if (prow > 40) prow = 40;
    n = build_plan(c, ph);
    maxs = n > prow ? n - prow : 0;
    if (a->plan_scroll > maxs) a->plan_scroll = maxs;
    if (a->plan_scroll < 0) a->plan_scroll = 0;

    frame_begin();
    out("\x1b[1m ポモドーロ 計算機・実行機\x1b[0m    %02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    eol();
    out_rule();
    eol();

    snprintf(v, sizeof v, "%d 分", c->work);
    setting_row(a->field == F_WORK, "作業時間", v);
    eol();
    snprintf(v, sizeof v, "%d 分", c->short_brk);
    setting_row(a->field == F_SHORT, "短い休憩", v);
    eol();
    snprintf(v, sizeof v, "%d 分", c->long_brk);
    setting_row(a->field == F_LONG, "長い休憩", v);
    eol();
    snprintf(v, sizeof v, "%d 回ごと", c->long_every);
    setting_row(a->field == F_EVERY, "長い休憩の間隔", v);
    eol();
    snprintf(v, sizeof v, "%d 回", c->cycles);
    setting_row(a->field == F_CYCLES, "ポモドーロ回数", v);
    eol();
    setting_row(a->field == F_MANUAL, "フェーズ切替", a->manual ? "手動 (Enterで次へ)" : "自動");
    eol();
    eol();

    for (i = 0; i < n; i++) {
        if (ph[i].kind == PH_WORK) work += ph[i].minutes;
        else brk += ph[i].minutes;
    }
    fmt_duration(d1, sizeof d1, work);
    fmt_duration(d2, sizeof d2, brk);
    fmt_duration(d3, sizeof d3, work + brk);
    fmt_clock(c1, sizeof c1, now + (time_t)(work + brk) * 60);
    out("\x1b[1m 計画\x1b[0m  作業 %s / 休憩 %s / 合計 %s / 今開始なら %s 終了", d1, d2, d3, c1);
    eol();

    {
        time_t t = now;
        int k;
        for (k = 0; k < a->plan_scroll; k++) t += (time_t)ph[k].minutes * 60;
        for (k = a->plan_scroll; k < a->plan_scroll + prow; k++) {
            if (k < n) {
                char s1[16], s2[16];
                time_t e = t + (time_t)ph[k].minutes * 60;
                fmt_clock(s1, sizeof s1, t);
                fmt_clock(s2, sizeof s2, e);
                out("  %3d  %s-%s  \x1b[%sm", k + 1, s1, s2, kind_fg(ph[k].kind));
                out_pad(kind_name(ph[k].kind), 10);
                out("\x1b[0m #%-3d %3d分", ph[k].number, ph[k].minutes);
                t = e;
            }
            eol();
        }
    }
    if (n > prow) out("  (%d-%d / %d フェーズ)", a->plan_scroll + 1, a->plan_scroll + prow < n ? a->plan_scroll + prow : n, n);
    eol();
    out_rule();
    eol();
    out(" Up/Down 選択   Left/Right 変更   -/+ 5刻み   e 数値入力   t 空き時間から算出");
    eol();
    out(" PgUp/PgDn 計画スクロール   Enter 開始   q 終了");
    eol();
    if (a->input_active) {
        out(" \x1b[1m%s\x1b[0m %s_", a->input_kind == 0 ? "値:" : "空き時間 (分 または HH:MM):", a->input_buf);
    } else {
        out(" %s", a->msg);
    }
    frame_end();
}

static int *field_ptr(App *a, int f, int *min, int *max)
{
    *min = 1;
    *max = 999;
    switch (f) {
    case F_WORK:   return &a->cfg.work;
    case F_SHORT:  return &a->cfg.short_brk;
    case F_LONG:   return &a->cfg.long_brk;
    case F_EVERY:  *max = MAX_CYCLES; return &a->cfg.long_every;
    case F_CYCLES: *max = MAX_CYCLES; return &a->cfg.cycles;
    default:       return NULL;
    }
}

static void adjust_field(App *a, int delta)
{
    int min, max;
    int *p = field_ptr(a, a->field, &min, &max);
    if (!p) {
        a->manual = !a->manual;
        return;
    }
    *p += delta;
    if (*p < min) *p = min;
    if (*p > max) *p = max;
}

static void commit_input(App *a)
{
    a->input_active = 0;
    a->msg[0] = '\0';
    if (a->input_kind == 0) {
        int min, max, v;
        int *p = field_ptr(a, a->field, &min, &max);
        if (!p) return;
        if (parse_int(a->input_buf, min, max, &v) == 0) *p = v;
        else snprintf(a->msg, sizeof a->msg, "値が不正です (%d-%d)", min, max);
    } else {
        int avail;
        if (parse_avail(a->input_buf, &avail) != 0) {
            snprintf(a->msg, sizeof a->msg, "入力が不正です (例: 90 または 23:30)");
        } else {
            int n = fit_cycles(&a->cfg, avail);
            if (n == 0) {
                snprintf(a->msg, sizeof a->msg, "空き時間 %d 分では 1 回分 (%d 分) に足りません", avail, a->cfg.work);
            } else {
                a->cfg.cycles = n;
                snprintf(a->msg, sizeof a->msg, "空き時間 %d 分に収まる最大回数: %d 回に設定しました", avail, n);
            }
        }
    }
}

/* ---------- run screen ---------- */

typedef struct {
    Phase ph[MAX_PHASES];
    int n;
    int idx;
    long long elapsed;
    long long last;
    int paused;
    int waiting;  /* manual mode: current phase done, waiting for Enter */
    int finished;
    int done;     /* completed pomodoros */
    int manual;
    char msg[160];
} Run;

static const char *GLYPH[11][5] = {
    {"###", "# #", "# #", "# #", "###"},
    {" # ", "## ", " # ", " # ", "###"},
    {"###", "  #", "###", "#  ", "###"},
    {"###", "  #", "###", "  #", "###"},
    {"# #", "# #", "###", "  #", "  #"},
    {"###", "#  ", "###", "  #", "###"},
    {"###", "#  ", "###", "# #", "###"},
    {"###", "  #", "  #", "  #", "  #"},
    {"###", "# #", "###", "# #", "###"},
    {"###", "# #", "###", "  #", "###"},
    {" ", "#", " ", "#", " "}};

static void draw_big(const char *txt, const char *bg)
{
    int row;
    for (row = 0; row < 5; row++) {
        const char *s;
        out("    ");
        for (s = txt; *s; s++) {
            const char *g = GLYPH[*s == ':' ? 10 : (*s - '0')][row];
            const char *q;
            for (q = g; *q; q++) {
                if (*q == '#') out("\x1b[%sm  \x1b[0m", bg);
                else out("  ");
            }
            out("  ");
        }
        eol();
    }
}

static void draw_run(const Run *r)
{
    const Phase *p = &r->ph[r->idx];
    long long total = (long long)p->minutes * 60000LL;
    long long el = r->elapsed > total ? total : r->elapsed;
    long long remain_ms = (r->waiting || r->finished) ? 0 : total - el;
    int rs = (int)((remain_ms + 999) / 1000);
    int i, filled, start, later = 0;
    char txt[16], clk[16], dur[48];
    const char *bg = r->paused ? "43" : kind_bg(p->kind);
    time_t now = time(NULL);

    if (rs >= 6000) snprintf(txt, sizeof txt, "%d:%02d", rs / 60, rs % 60);
    else snprintf(txt, sizeof txt, "%02d:%02d", rs / 60, rs % 60);

    for (i = r->idx + 1; i < r->n; i++) later += r->ph[i].minutes;

    frame_begin();
    if (r->finished) {
        out("\x1b[1m 全フェーズ完了 - お疲れさまでした\x1b[0m");
    } else {
        out("\x1b[1m [%d/%d]\x1b[0m \x1b[%sm", r->idx + 1, r->n, kind_fg(p->kind));
        out("%s #%d\x1b[0m", kind_name(p->kind), p->number);
        if (r->paused) out("  \x1b[93m一時停止中\x1b[0m");
        if (r->waiting) out("  \x1b[93mフェーズ終了 - Enter で次へ\x1b[0m");
    }
    eol();
    out_rule();
    eol();
    eol();
    draw_big(txt, bg);
    eol();

    filled = total > 0 ? (int)(el * BAR_WIDTH / total) : 0;
    out("   ");
    for (i = 0; i < BAR_WIDTH; i++) out("\x1b[%sm \x1b[0m", i < filled ? bg : "100");
    out(" %3d%%", total > 0 ? (int)(el * 100 / total) : 0);
    eol();

    fmt_clock(clk, sizeof clk, now + rs + (time_t)later * 60);
    fmt_duration(dur, sizeof dur, (rs + 59) / 60 + later);
    out("   完了ポモドーロ %d / %d    全体の残り %s    終了予定 %s", r->done, r->ph[r->n - 1].number, dur, clk);
    eol();
    eol();

    start = r->idx - 1;
    if (start < 0) start = 0;
    for (i = start; i < start + 6; i++) {
        if (i < r->n) {
            const Phase *q = &r->ph[i];
            const char *mark = (i < r->idx || ((r->waiting || r->finished) && i == r->idx)) ? "[x]" : (i == r->idx ? "[>]" : "[ ]");
            out("  %s %3d  \x1b[%sm", mark, i + 1, kind_fg(q->kind));
            out_pad(kind_name(q->kind), 10);
            out("\x1b[0m #%-3d %3d分", q->number, q->minutes);
        }
        eol();
    }
    out_rule();
    eol();
    out(" Space 一時停止/再開   n スキップ   r このフェーズをやり直し   Enter 次へ   q 設定に戻る");
    eol();
    out(" %s", r->msg);
    frame_end();
}

static void run_advance(Run *r)
{
    r->idx++;
    r->elapsed = 0;
    r->waiting = 0;
    r->paused = 0;
    r->last = now_ms();
}

/* Returns 1 when the application should quit, 0 to return to setup. */
static int run_screen(const Config *cfg, int manual)
{
    static Run r;
    memset(&r, 0, sizeof r);
    r.n = build_plan(cfg, r.ph);
    r.manual = manual;
    r.last = now_ms();
    snprintf(r.msg, sizeof r.msg, "開始しました");

    for (;;) {
        long long t = now_ms();
        long long total = (long long)r.ph[r.idx].minutes * 60000LL;
        int k;

        if (g_quit) return 1;
        if (!r.paused && !r.waiting && !r.finished) r.elapsed += t - r.last;
        r.last = t;

        if (!r.waiting && !r.finished && r.elapsed >= total) {
            r.elapsed = total;
            if (r.ph[r.idx].kind == PH_WORK) r.done++;
            snprintf(r.msg, sizeof r.msg, "%s #%d が終了しました", kind_name(r.ph[r.idx].kind), r.ph[r.idx].number);
            if (r.idx == r.n - 1) r.finished = 1;
            else if (manual) r.waiting = 1;
            draw_run(&r);
            ring();
            if (!r.finished && !r.waiting) run_advance(&r);
            r.last = now_ms();
            continue;
        }

        draw_run(&r);
        k = wait_key(100);
        if (k == K_NONE) continue;

        if (k == K_CTRL_C) return 1;
        if (k == 'q' || k == 'Q' || k == K_ESC) return 0;
        if (r.finished) {
            if (k == K_ENTER) return 0;
            continue;
        }
        if (k == ' ' || k == 'p') {
            if (!r.waiting) r.paused = !r.paused;
        } else if (k == K_ENTER && r.waiting) {
            run_advance(&r);
            snprintf(r.msg, sizeof r.msg, "次のフェーズを開始しました");
        } else if (k == 'n' || k == K_RIGHT) {
            if (r.idx == r.n - 1) {
                r.finished = 1;
            } else {
                run_advance(&r);
                snprintf(r.msg, sizeof r.msg, "スキップしました");
            }
        } else if (k == 'r' && !r.waiting) {
            r.elapsed = 0;
            r.last = now_ms();
            snprintf(r.msg, sizeof r.msg, "このフェーズをやり直しました");
        }
    }
}

/* ---------- main ---------- */

int main(void)
{
    App app;
    memset(&app, 0, sizeof app);
    app.cfg = default_config();

    signal(SIGINT, on_sigint);
    term_enter();

    for (;;) {
        int k;
        if (g_quit) break;
        draw_setup(&app);
        k = wait_key(500);
        if (k == K_NONE) continue;
        if (k == K_CTRL_C) break;

        if (app.input_active) {
            size_t len = strlen(app.input_buf);
            if (k == K_ENTER) {
                commit_input(&app);
            } else if (k == K_ESC) {
                app.input_active = 0;
            } else if (k == K_BS) {
                if (len > 0) app.input_buf[len - 1] = '\0';
            } else if ((isdigit(k) || (k == ':' && app.input_kind == 1)) && len < sizeof app.input_buf - 1) {
                app.input_buf[len] = (char)k;
                app.input_buf[len + 1] = '\0';
            }
            continue;
        }

        app.msg[0] = '\0';
        switch (k) {
        case K_UP:
        case 'k':
            app.field = (app.field + F_COUNT - 1) % F_COUNT;
            break;
        case K_DOWN:
        case 'j':
            app.field = (app.field + 1) % F_COUNT;
            break;
        case K_LEFT:
        case 'h':
            adjust_field(&app, -1);
            break;
        case K_RIGHT:
        case 'l':
        case ' ':
            adjust_field(&app, 1);
            break;
        case '-':
            adjust_field(&app, -5);
            break;
        case '+':
        case '=':
            adjust_field(&app, 5);
            break;
        case K_PGUP:
            app.plan_scroll -= 4;
            break;
        case K_PGDN:
            app.plan_scroll += 4;
            break;
        case 'e':
            if (app.field != F_MANUAL) {
                app.input_active = 1;
                app.input_kind = 0;
                app.input_buf[0] = '\0';
            }
            break;
        case 't':
            app.input_active = 1;
            app.input_kind = 1;
            app.input_buf[0] = '\0';
            break;
        case K_ENTER:
            if (run_screen(&app.cfg, app.manual)) {
                g_quit = 1;
            }
            fputs("\x1b[2J", stdout);
            break;
        case 'q':
        case 'Q':
        case K_ESC:
            g_quit = 1;
            break;
        default:
            break;
        }
    }
    return 0;
}