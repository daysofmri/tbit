/* tbit: a tiny habit tracker for your terminal. one c file, no dependencies, never goes online.
 * everything lives in ~/.tbit/habits, plain text: a name, a tab, then the days you did it. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define VERSION "1.0.0"
#ifdef __APPLE__
#define MTIME st_mtimespec
#else
#define MTIME st_mtim
#endif

enum { K_UP = 1000, K_DOWN, K_LEFT, K_RIGHT, K_LIFT, K_LOWER, K_MOUSE };

typedef struct { char *name; int *d, n, cap; } Habit; /* d: the days it was done, sorted */

static Habit *H;
static int nh, caph, sel, top, off;  /* off: how many days back from today is selected */
static int view = 1, cust = 14;      /* which of VN is showing, and how long custom is */
static const char *VN[] = {"7d", "30d", "90d", "1y", "all", "custom"};
static const int VD[] = {7, 30, 90, 365, 0, 0};
static char dir[1024], path[4200], msg[300], pbuf[64];
static char *undo;                   /* the file as it was before the last change */
static int tabx[7], gx, gk, gN, gspan, gtop, gfut; /* where things were drawn, for the mouse */
static const char *plabel;           /* set while a question is open */
static int showhelp;
static struct termios orig;
static char out[1 << 17];
static int ol;

static void wr(const char *s, size_t n) {
    while (n) {
        ssize_t k = write(1, s, n);
        if (k < 0 && errno != EINTR) return;
        if (k > 0) s += k, n -= k;
    }
}

/* days since 1970-01-01 <-> civil date (H. Hinnant's algorithms) */
static int civ(int y, int m, int d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = y - era * 400;
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int)doe - 719468;
}
static void unciv(int z, int *y, int *m, int *d) {
    z += 719468;
    int era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = z - era * 146097;
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)yoe + era * 400 + (*m <= 2);
}
static int today(void) { /* the local day. TBIT_NOW="2026-12-17" fakes it for the tests */
    const char *e = getenv("TBIT_NOW");
    int y, m, d;
    if (e && sscanf(e, "%d-%d-%d", &y, &m, &d) == 3) return civ(y, m, d);
    time_t t = time(0);
    struct tm *tm = localtime(&t);
    return civ(tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
}
static int wday(int z) { return ((z % 7) + 11) % 7; } /* 0 = sunday */

static int lb(Habit *h, int day) {
    int lo = 0, hi = h->n;
    while (lo < hi) { int mid = (lo + hi) / 2; if (h->d[mid] < day) lo = mid + 1; else hi = mid; }
    return lo;
}
static int has(Habit *h, int day) { int i = lb(h, day); return i < h->n && h->d[i] == day; }
static void set(Habit *h, int day, int on) {
    int i = lb(h, day), there = i < h->n && h->d[i] == day;
    if (on == there) return;
    if (!on) { memmove(h->d + i, h->d + i + 1, (h->n-- - i - 1) * sizeof *h->d); return; }
    if (h->n == h->cap) h->d = realloc(h->d, (h->cap = h->cap ? h->cap * 2 : 16) * sizeof *h->d);
    memmove(h->d + i + 1, h->d + i, (h->n++ - i) * sizeof *h->d);
    h->d[i] = day;
}
static int count(Habit *h, int a, int b) { return b < a ? 0 : lb(h, b + 1) - lb(h, a); } /* days done from a to b */
static int streak(Habit *h, int t) { /* not having done today yet doesn't break it */
    int s = 0, day = has(h, t) ? t : t - 1;
    while (has(h, day--)) s++;
    return s;
}
static int best(Habit *h) {
    int b = 0, r = 0;
    for (int i = 0; i < h->n; i++) { r = i && h->d[i] == h->d[i - 1] + 1 ? r + 1 : 1; if (r > b) b = r; }
    return b;
}
static int rate(Habit *h, int t, int span) { /* % of days done, counted from the day you started. today only counts once it's done. -1: nothing to go on yet */
    if (!h->n) return -1;
    int a = t - span + 1, b = has(h, t) ? t : t - 1;
    if (h->d[0] > a) a = h->d[0];
    return b < a ? -1 : count(h, a, b) * 100 / (b - a + 1);
}
static Habit *addh(const char *name) {
    if (nh == caph) H = realloc(H, (caph = caph ? caph * 2 : 8) * sizeof *H);
    Habit *h = &H[nh++];
    memset(h, 0, sizeof *h);
    h->name = strdup(name);
    return h;
}

/* ---- the file */
static const char *err(void) { /* strerror, lowercased */
    static char e[128];
    snprintf(e, sizeof e, "%s", strerror(errno));
    for (char *p = e; *p; p++) *p = tolower((unsigned char)*p);
    return e;
}
static struct timespec mt; /* when the file last changed, as far as we know */
static void stamp(void) { struct stat s; if (!stat(path, &s)) mt = s.MTIME; }
static void clear(void) {
    for (int i = 0; i < nh; i++) free(H[i].name), free(H[i].d);
    nh = 0;
}
static int load(void) { /* 0 if there's a file but it can't be read, so it's never written over */
    FILE *f = fopen(path, "r");
    if (!f) return errno == ENOENT;
    char *line = 0;
    size_t cap = 0;
    ssize_t len;
    while ((len = getline(&line, &cap, f)) > 0) {
        if (line[len - 1] == '\n') line[--len] = 0;
        char *tab = strchr(line, '\t');
        if (tab) *tab = 0;
        if (!*line) continue;
        Habit *h = addh(line);
        if (tab)
            for (char *p = tab + 1, *e;; p = e) {
                long v = strtol(p, &e, 10);
                if (e == p) break;
                if (v > 0) set(h, civ(v / 10000, v / 100 % 100, v % 100), 1);
                if (*e == '\t') break; /* older files had more after this */
            }
    }
    int ok = !ferror(f);
    free(line);
    fclose(f);
    stamp();
    return ok;
}
static int resync(void) { /* another tbit changed the file: take its version. 1 if it did */
    struct stat s;
    if (stat(path, &s) || (s.MTIME.tv_sec == mt.tv_sec && s.MTIME.tv_nsec == mt.tv_nsec)) return 0;
    clear(), load();
    if (sel >= nh) sel = nh ? nh - 1 : 0;
    return 1;
}
static char *slurp(void) {
    FILE *f = fopen(path, "r");
    char *s = calloc(1, 1);
    size_t n = 0, k;
    if (!f) return s;
    do s = realloc(s, n + 65537), k = fread(s + n, 1, 65536, f), n += k; while (k);
    s[n] = 0;
    fclose(f);
    return s;
}
static void keep(void) { free(undo), undo = slurp(); } /* call before changing anything */
static int put(FILE *f, char *tmp) { /* on the disk first, then swapped in, so a crash can't leave half a file */
    int bad = fflush(f) || fsync(fileno(f));
    if (fclose(f) || bad || rename(tmp, path)) { snprintf(msg, sizeof msg, "\x1b[31mcouldnt save: %s\x1b[0m", err()); return 0; }
    stamp();
    return 1;
}
static FILE *fresh(char *tmp, size_t n) {
    snprintf(tmp, n, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) snprintf(msg, sizeof msg, "\x1b[31mcouldnt save: %s\x1b[0m", err());
    return f;
}
static void save(void) {
    char tmp[4300];
    FILE *f = fresh(tmp, sizeof tmp);
    if (!f) return;
    for (int i = 0; i < nh; i++) {
        fprintf(f, "%s\t", H[i].name);
        for (int j = 0, y, m, d; j < H[i].n; j++) {
            unciv(H[i].d[j], &y, &m, &d);
            fprintf(f, "%s%04d%02d%02d", j ? " " : "", y, m, d);
        }
        fputc('\n', f);
    }
    put(f, tmp);
}
static void goback(void) { /* undo. doing it twice puts it back */
    if (!undo) { snprintf(msg, sizeof msg, "nothing to undo"); return; }
    char tmp[4300], *now = slurp();
    FILE *f = fresh(tmp, sizeof tmp);
    if (!f) { free(now); return; }
    fputs(undo, f);
    if (put(f, tmp)) {
        free(undo), undo = now, clear(), load();
        if (sel >= nh) sel = nh ? nh - 1 : 0;
        snprintf(msg, sizeof msg, "undone. press u again to put it back");
    } else free(now);
}
static void views(int w) { /* the view you left it on */
    char p[1100];
    snprintf(p, sizeof p, "%s/view", dir);
    FILE *f = fopen(p, w ? "w" : "r");
    if (!f) return;
    int v, c;
    if (w) fprintf(f, "%d %d\n", view + 1, cust);
    else if (fscanf(f, "%d %d", &v, &c) == 2 && v >= 1 && v <= 6 && c >= 1 && c <= 36500) view = v - 1, cust = c;
    fclose(f);
}

/* ---- drawing */
static void ap(const char *s) {
    size_t n = strlen(s);
    if (ol + n < sizeof out) memcpy(out + ol, s, n), ol += n;
}
static void apf(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(out + ol, sizeof out - ol, fmt, a);
    va_end(a);
    if (n > 0 && ol + n < (int)sizeof out) ol += n;
}
static int glyph(const char **s) { /* step over one character, and say how many columns it takes */
    const unsigned char *p = (const unsigned char *)*s;
    int n = *p < 0xC0 ? 1 : *p < 0xE0 ? 2 : *p < 0xF0 ? 3 : 4;
    unsigned c = n == 1 ? *p : *p & (0xFF >> (n + 1));
    for (int i = 1; i < n; i++) { if ((p[i] & 0xC0) != 0x80) { n = i; break; } c = c << 6 | (p[i] & 0x3F); }
    *s += n;
    if ((c >= 0x300 && c < 0x370) || c == 0x200D || (c >= 0xFE00 && c < 0xFE10) || (c >= 0x1F3FB && c <= 0x1F3FF)) return 0;
    return (c >= 0x1100 && c < 0x1160) || (c >= 0x2E80 && c < 0xA4D0) || (c >= 0xAC00 && c < 0xD7A4) || (c >= 0xF900 && c < 0xFB00) ||
           (c >= 0xFF00 && c < 0xFF61) || (c >= 0x1F300 && c < 0x1FB00) ? 2 : 1;
}
static int cols(const char *s) { /* columns on screen, colours left out */
    int n = 0;
    while (*s) {
        if (*s == 27) { while (*s && *s != 'm') s++; if (*s) s++; }
        else n += glyph(&s);
    }
    return n;
}
static void apname(const char *s, int w) { /* cut or padded to exactly w columns */
    const char *p = s, *q = s;
    int n = 0, cut = cols(s) > w;
    while (*p) { int g = glyph(&p); if (n + g > w - cut) break; n += g, q = p; }
    if (ol + (q - s) < (int)sizeof out) memcpy(out + ol, s, q - s), ol += q - s;
    if (cut) ap("…"), n++;
    apf("%*s", w - n, "");
}

static const char *HELP[] = {
    "\x1b[1mtbit\x1b[0m \x1b[2m· a tiny habit tracker\x1b[0m", "",
    "  a            add a habit",
    "  space        mark the day done (press again to undo)",
    "  ↑ ↓          pick a habit",
    "  ← →          pick a day, to fill in ones you missed. t for today",
    "  1-6          7d  30d  90d  1y  all  custom",
    "  mouse        click a dot to mark it, a tab to change the view", "",
    "  r / d        rename / delete a habit",
    "  K / J        move a habit up / down the list",
    "  u            undo the last thing you did",
    "  x            reset everything (asks first, keeps a backup)",
    "  q            quit", "",
    "  \x1b[32m●\x1b[0m done   \x1b[2m·\x1b[0m not done   \x1b[32m░▒▓█\x1b[0m how much of that stretch you did, in long views",
    "  \x1b[1mstrk\x1b[0m days in a row   \x1b[1mbest\x1b[0m your longest   \x1b[1mrate\x1b[0m % of days since you started", "",
    "  \x1b[2mits all in ~/.tbit, plain text   ·   any key to go back\x1b[0m"};
static void help(void) {
    ol = 0;
    ap("\x1b[H\x1b[?25l");
    for (unsigned i = 0; i < sizeof HELP / sizeof *HELP; i++) apf(" %s\x1b[K%s", HELP[i], i + 1 < sizeof HELP / sizeof *HELP ? "\n" : "");
    ap("\x1b[J");
    wr(out, ol);
}
static void render(void) {
    if (showhelp) { help(); return; }
    static const char *WD[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
    static const char *MO[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    struct winsize ws;
    int wide = 80, rows = 24, t = today(), line = 0, y, m, d, done = 0, nw = 5;
    if (!ioctl(1, TIOCGWINSZ, &ws) && ws.ws_col) wide = ws.ws_col, rows = ws.ws_row;
    if (rows < 7) { wr("\x1b[H\x1b[J\x1b[?25l tbit needs a taller window", 39); return; }
    for (int i = 0; i < nh; i++) { int l = cols(H[i].name); if (l > nw) nw = l; }
    int most = wide < 60 ? 14 : 24;
    if (nw > most) nw = most;
    int first = t;
    for (int i = 0; i < nh; i++) if (H[i].n && H[i].d[0] < first) first = H[i].d[0];
    int span = view == 4 ? t - first + 1 : view == 5 ? cust : VD[view];
    int fut = view == 0 ? 6 - (wday(t) + 6) % 7 : 0; /* 7d is this week, mon to sun. days still to come are blank */
    span -= fut;
    if (span < 1) span = 1;
    int avail = (wide - 3 - nw - 1 - 20) / 2, k = 1;
    if (avail < 1) avail = 1;
    if (span + fut > avail) { span += fut, fut = 0; if (span > avail) k = (span + avail - 1) / avail; } /* too narrow for a dot a day */
    int N = (span + k - 1) / k;
    if (off > span - 1) off = span - 1;
    int vis = rows - 7;
    if (vis < 1) vis = 1;
    if (top > nh - vis) top = nh - vis;
    if (top < 0) top = 0;
    if (sel < top) top = sel;
    if (sel >= top + vis) top = sel - vis + 1;
    for (int i = 0; i < nh; i++) done += has(&H[i], t - off);
    unciv(t - off, &y, &m, &d);

    ol = 0;
    ap("\x1b[H");
    apf(" \x1b[1mtbit\x1b[0m  \x1b[2m·\x1b[0m  %s%s%s %d %s\x1b[0m", off ? "\x1b[33m" : "", off ? "" : "today, ", WD[wday(t - off)], d, MO[m - 1]);
    if (off) apf(" \x1b[33m(%dd ago)\x1b[0m", off);
    if (nh) apf("  \x1b[2m·\x1b[0m  %s%d/%d done\x1b[0m", done == nh ? "\x1b[32m" : "", done, nh);
    ap("\x1b[K\n ");
    int tx = 2;
    for (int v = 0; v < 6; v++) {
        char tab[32];
        if (v == 5 && v == view) snprintf(tab, sizeof tab, " 6 custom:%dd ", cust);
        else snprintf(tab, sizeof tab, " %d %s ", v + 1, VN[v]);
        tabx[v] = tx, tx += (int)strlen(tab) + 1;
        apf("%s%s\x1b[0m ", v == view ? "\x1b[7m" : "\x1b[2m", tab);
    }
    tabx[6] = tx;
    gx = 3 + nw + 2, gk = k, gN = N + fut, gspan = span, gtop = top, gfut = fut;
    if (k > 1) apf(" \x1b[2m1 cell = %d days\x1b[0m", k);
    ap("\x1b[K\n");
    apf("%*s", 3 + nw + 1, "");
    for (int j = N - 1; j >= -fut; j--) {
        const char *hi = off / k == j ? "\x1b[1m" : "\x1b[2m";
        if (k == 1) apf("%s%c\x1b[0m ", hi, "smtwtfs"[wday(t - j)]);
        else { unciv(t - j * k, &y, &m, &d); apf("%s%c\x1b[0m ", hi, d <= k ? MO[m - 1][0] : ' '); }
    }
    ap("\x1b[2mstrk  best  rate\x1b[0m\x1b[K\n");
    line = 3;
    for (int i = top; i < nh && i < top + vis; i++, line++) {
        Habit *h = &H[i];
        int s = i == sel, st = streak(h, t), pc = rate(h, t, span);
        ap(s ? " \x1b[36m▸\x1b[0m \x1b[1m" : "   ");
        apname(h->name, nw);
        ap("\x1b[0m ");
        for (int j = N - 1; j >= 0; j--) {
            int b = t - j * k, a = b - k + 1, n;
            if (a < t - span + 1) a = t - span + 1;
            n = b - a + 1;
            int c = count(h, a, b);
            if (s && j == off / k) ap("\x1b[7m");
            if (k == 1) ap(c ? "\x1b[32m●" : "\x1b[2m·");
            else ap(!c ? "\x1b[2m·" : c == n ? "\x1b[32m█" : c * 3 > n * 2 ? "\x1b[32m▓" : c * 3 > n ? "\x1b[32m▒" : "\x1b[32m░");
            ap("\x1b[0m ");
        }
        apf("%*s", fut * 2, "");
        apf("%s%3dd\x1b[0m \x1b[2m%4dd ", st ? "\x1b[33m" : "\x1b[2m", st, best(h));
        if (pc < 0) ap("    -"); else apf("%4d%%", pc);
        ap("\x1b[0m\x1b[K\n");
    }
    if (!nh) ap("   \x1b[1mpress a\x1b[0m to add your first habit, like \x1b[2mdrink water\x1b[0m or \x1b[2mread 10 pages\x1b[0m\x1b[K\n"
                "   \x1b[2mthen space each day you do it. ? any time for help\x1b[0m\x1b[K\n"), line += 2;
    if (nh > vis) apf("   \x1b[2m%d-%d of %d\x1b[0m", top + 1, top + vis < nh ? top + vis : nh, nh); /* there's more than fits */
    ap("\x1b[K\n");
    line++;
    if (plabel) { if (*msg) apf(" %s\x1b[K\n", msg), line++; apf(" %s%s", plabel, pbuf); }
    else if (*msg) apf(" %s", msg);
    else ap(" \x1b[2mspace done  ↑↓ habit  ←→ day  a add  u undo  ? help  q quit\x1b[0m");
    ap("\x1b[K\x1b[J");
    if (plabel) apf("\x1b[%d;%dH\x1b[?25h", line + 1, 2 + cols(plabel) + cols(pbuf));
    else ap("\x1b[?25l");
    wr(out, ol);
}

/* ---- keys and mouse */
static int shown; /* the day on screen */
static ssize_t rd(unsigned char *b, size_t n) { /* waits for a key. redraws on resize, at midnight, or if the file changed */
    for (;;) {
        struct pollfd p = {0, POLLIN, 0};
        int r = poll(&p, 1, (int)(60 - time(0) % 60) * 1000), t = today();
        if (r > 0) {
            ssize_t k = read(0, b, n);
            if (k >= 0 || errno != EINTR) return k;
        }
        if (t != shown && off) off += t - shown; /* stay on the day that was picked */
        if (resync() || t != shown || r < 0) shown = t, render();
    }
}
static unsigned char ib[512];
static int il;
static int more(void) { /* the rest of a key that arrived in pieces */
    struct pollfd p = {0, POLLIN, 0};
    if (il >= (int)sizeof ib || poll(&p, 1, 25) <= 0) return 0;
    ssize_t r = read(0, ib + il, sizeof ib - il);
    if (r > 0) il += r;
    return r > 0;
}
static ssize_t tok(unsigned char *b, int cap) { /* one key or one mouse event. several can arrive at once */
    int n;
    if (!il) { ssize_t r = rd(ib, sizeof ib); if (r <= 0) return r; il = r; }
again:
    n = 1;
    if (ib[0] == 27) {
        if (il == 1) { if (more()) goto again; }
        else if (ib[1] == '[' || ib[1] == 'O') {
            n = 2;
            while (n < il && (ib[n] < 0x40 || ib[n] > 0x7e)) n++;
            if (n < il) n++; else if (more()) goto again;
        }
    } else if (ib[0] >= 0xC0) {
        int want = ib[0] < 0xE0 ? 2 : ib[0] < 0xF0 ? 3 : 4;
        while (n < il && n < want && (ib[n] & 0xC0) == 0x80) n++;
        if (n < want && n == il && more()) goto again;
    }
    int k = n < cap ? n : cap - 1;
    memcpy(b, ib, k), b[k] = 0;
    memmove(ib, ib + n, il -= n);
    return k;
}
static int ask(const char *label, const char *init) { /* one line of text into pbuf. 0 if they backed out */
    unsigned char b[64];
    plabel = label;
    snprintf(pbuf, sizeof pbuf, "%s", init);
    for (;;) {
        render();
        ssize_t n = tok(b, sizeof b);
        size_t l = strlen(pbuf);
        if (n <= 0 || (b[0] == 27 && n == 1) || b[0] == 3) break;
        if (b[0] == 27) continue;
        if (b[0] == '\r' || b[0] == '\n') {
            plabel = 0;
            while (l && pbuf[l - 1] == ' ') pbuf[--l] = 0;
            char *p = pbuf;
            while (*p == ' ') p++;
            memmove(pbuf, p, strlen(p) + 1);
            return *pbuf != 0;
        }
        if (b[0] == 21) *pbuf = 0; /* ctrl u */
        else if (b[0] == 127 || b[0] == 8) { while (l > 0 && (pbuf[--l] & 0xC0) == 0x80) {} pbuf[l] = 0; }
        else if (b[0] >= 32 && l + n < sizeof pbuf) {
            if (b[0] < 128) b[0] = tolower(b[0]);
            memcpy(pbuf + l, b, n + 1);
        }
    }
    plabel = 0;
    return 0;
}
static int find(const char *name) { /* where a habit is now, in case another tbit moved things while a question was open */
    if (resync()) for (int i = 0; i < nh; i++) if (!strcmp(H[i].name, name)) return sel = i;
    return sel < nh && !strcmp(H[sel].name, name) ? sel : -1;
}
static void mark(int day) {
    Habit *h = &H[sel];
    int on = !has(h, day), t = today(), all = 0;
    keep(), set(h, day, on), save();
    if (!on || day != t || *msg) return;
    for (int i = 0; i < nh; i++) all += has(&H[i], t);
    int s = streak(h, t);
    if (s == 7 || s == 30 || s == 100 || s == 365) snprintf(msg, sizeof msg, "\x1b[33m%d days in a row.\x1b[0m keep going", s);
    else if (all == nh && nh > 1) snprintf(msg, sizeof msg, "\x1b[32mthats everything for today.\x1b[0m");
}
static void move(int by) {
    int to = sel + by;
    if (!nh || to < 0 || to >= nh) return;
    keep();
    Habit h = H[sel];
    H[sel] = H[to], H[to] = h, sel = to;
    save();
}
static void show(int v) { view = v; views(1); }

static void restore(void) {
    tcsetattr(0, TCSAFLUSH, &orig);
    wr("\x1b[?7h\x1b[?1000l\x1b[?1006l\x1b[?25h\x1b[?1049l", 35);
}
static void onwinch(int s) { (void)s; }
static void onkill(int s) { restore(); _exit(128 + s); } /* leave the terminal how we found it */

static double msnow(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }
static unsigned hsh(unsigned x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
static double cl(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
#define LR(a, b, c) a "  " b "  " c "  " a
static void intro(void) { /* 2s monochrome crt boot: power-on line, static, logo resolves, flash, shine, glitch, power-off. any key skips */
    static const char *L[7] = {LR(" ##   ", "##    ", "##"), LR(" ##   ", "##    ", "  "), LR("######", "##### ", "##"),
                               LR(" ##   ", "##  ##", "##"), LR(" ##   ", "##  ##", "##"), LR(" ##  #", "##  ##", "##"),
                               LR("  ### ", "##### ", "##")};
    static const unsigned char B4[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    static const char *NZ = " .:-=+*#%@", *tag = "one dot a day.";
    enum { W = 56, HT = 11, MID = 5, D = 2000 };
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) || ws.ws_col < W + 2 || ws.ws_row < HT + 2) return;
    int x0 = (ws.ws_col - W) / 2 + 1, y0 = (ws.ws_row - HT) / 2 + 1, tl = (int)strlen(tag);
    struct pollfd p = {0, POLLIN, 0};
    double t0 = msnow();
    wr("\x1b[?25l\x1b[48;5;16m\x1b[2J", 20); /* paint the whole screen black, whatever the terminal theme */
    for (int fr = 0;; fr++) {
        double t = (msnow() - t0) / D;
        if (t > 1) break;
        int inv = (t > .45 && t < .475) || (t > .49 && t < .50) || (t > .83 && t < .845); /* white flashes */
        int glitch = t > .80 && t < .86;
        double open = cl((t - .10) / .12) * (1 - cl((t - .86) / .08)); /* vertical aperture */
        double hw = t < .10 ? t / .10 : t > .94 ? 1 - (t - .94) / .06 : 1;  /* horizontal reach of the beam */
        double res = cl((t - .22) / .23), shine = (t - .5) / .3 * 80 - 10;
        int tn = (int)(cl((t - .52) / .22) * tl);
        ol = 0;
        int lfg = -1, lbg = -1;
        for (int y = 0; y < HT; y++) {
            apf("\x1b[%d;%dH", y0 + y, x0);
            int dy = y > MID ? y - MID : MID - y;
            int sh = glitch && hsh(y * 31 + fr / 2) % 3 == 0 ? (int)(hsh(y + fr * 7) % 9) - 4 : 0;
            for (int x = 0; x < W; x++) {
                double bay = (B4[(y & 3) * 4 + (x & 3)] + .5) / 16, dx = (x - (W - 1) / 2.0) / (W / 2.0);
                unsigned rn = hsh(x * 73856093u ^ y * 19349663u ^ fr * 83492791u);
                char nz[2] = {NZ[rn % 10], 0};
                const char *s = " ";
                int fg = 250, bg = 16, lx = x - 2 + sh, ly = y - 1;
                int px = ly >= 0 && ly < 7 && lx >= 0 && lx < 52 && L[ly][lx / 2] == '#';
                int shadow = !px && ly - 1 >= 0 && ly - 1 < 7 && lx - 2 >= 0 && lx - 2 < 52 && L[ly - 1][(lx - 2) / 2] == '#';
                if (dx > hw || -dx > hw) ;
                else if (dy > open * (MID + .99)) { if (y == MID && t < 1) s = "━", fg = 231; }
                else if (t < .22) s = nz, fg = 236 + (rn >> 8) % 14 - (y & 1) * 2; /* static, with scanlines */
                else if (res < 1) {
                    if (px) { if (bay < res) s = "█", fg = 231; else s = nz, fg = 240 + (rn >> 8) % 10; }
                    else if (bay >= res) s = nz, fg = 234 + (rn >> 8) % 8;
                } else if (px) {
                    double d = lx + ly * 2 - shine;
                    s = "█", fg = d >= 0 && d < 4 ? 231 : 250;
                } else if (shadow) s = "░", fg = 242;
                else if (y == 9 && x >= (W - tl) / 2 && x < (W - tl) / 2 + tn) { char *c = nz; c[0] = tag[x - (W - tl) / 2]; s = c, fg = 248; }
                else if (y == 9 && x == (W - tl) / 2 + tn && t > .5 && fr / 6 % 2 == 0) s = "█", fg = 248;
                if (glitch && hsh(x * 131 + y * 71 + fr * 7) % 29 == 0) s = x & 1 ? "▀" : "▄", fg = 231;
                if (inv) bg = 255, fg = *s == ' ' ? fg : 16;
                if (bg != lbg) apf("\x1b[48;5;%dm", lbg = bg);
                if (*s != ' ' && fg != lfg) apf("\x1b[38;5;%dm", lfg = fg);
                ap(s);
            }
        }
        wr(out, ol);
        if (poll(&p, 1, 16) > 0) { char k[64]; if (read(0, k, sizeof k)) {} break; }
    }
    wr("\x1b[0m\x1b[2J", 8);
}

int main(int argc, char **argv) {
    const char *home = getenv("HOME");
    if (argc > 1 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--version"))) { puts("tbit " VERSION); return 0; }
    if (argc > 1) {
        for (unsigned i = 0; i + 2 < sizeof HELP / sizeof *HELP; i++) { /* the same help, without the colours */
            for (const char *p = HELP[i]; *p; p++) { if (*p == 27) while (*p != 'm') p++; else putchar(*p); }
            putchar('\n');
        }
        return strcmp(argv[1], "-h") && strcmp(argv[1], "--help");
    }
    snprintf(dir, sizeof dir, "%s/.tbit", home ? home : ".");
    if (mkdir(dir, 0755) && errno != EEXIST) { fprintf(stderr, "tbit: couldnt make %s: %s\n", dir, err()); return 1; }
    snprintf(path, sizeof path, "%s/habits", dir);
    char *real = realpath(path, 0); /* if it's a link to somewhere synced, keep it one */
    if (real && strlen(real) < sizeof path) snprintf(path, sizeof path, "%s", real);
    free(real);
    if (!isatty(1) || tcgetattr(0, &orig)) { fputs("tbit: needs a terminal to draw in\n", stderr); return 1; }
    if (!load()) { fprintf(stderr, "tbit: couldnt read %s: %s\n", path, err()); return 1; }
    views(0);

    struct termios raw = orig;
    raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    raw.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(0, TCSAFLUSH, &raw);
    atexit(restore);
    struct sigaction sa = {0};
    sa.sa_handler = onwinch; /* no SA_RESTART, so waiting for a key wakes up to redraw */
    sigaction(SIGWINCH, &sa, 0);
    sa.sa_handler = onkill;
    sigaction(SIGTERM, &sa, 0), sigaction(SIGHUP, &sa, 0), sigaction(SIGINT, &sa, 0);
    wr("\x1b[?1049h\x1b[?7l\x1b[?1000h\x1b[?1006h", 29);
    intro();

    unsigned char b[64];
    char was[sizeof pbuf];
    for (;;) {
        shown = today();
        render();
        ssize_t n = tok(b, sizeof b);
        if (n <= 0) break;
        resync();
        int k = b[0], mb = -1, mx = 0, my = 0;
        char fin = 0;
        if (k == 27 && n >= 3 && (b[1] == '[' || b[1] == 'O')) {
            int end = b[n - 1], shift = n == 6 && b[4] == '2'; /* esc [ 1 ; 2 A */
            if (b[2] == '<') k = sscanf((char *)b + 3, "%d;%d;%d%c", &mb, &mx, &my, &fin) == 4 && fin == 'M' ? K_MOUSE : 0;
            else k = end == 'A' ? shift ? K_LIFT : K_UP : end == 'B' ? shift ? K_LOWER : K_DOWN : end == 'C' ? K_RIGHT : end == 'D' ? K_LEFT : 0;
        }
        *msg = 0;
        switch (k) {
        case 'q': case 3: return 0;
        case K_UP: case 'k': if (sel > 0) sel--; break;
        case K_DOWN: case 'j': if (sel < nh - 1) sel++; break;
        case K_LEFT: case 'h': off++; break; /* render keeps it in range */
        case K_RIGHT: case 'l': if (off > 0) off--; break;
        case 't': off = 0; break;
        case K_LIFT: case 'K': move(-1); break;
        case K_LOWER: case 'J': move(1); break;
        case ' ': case '\r': if (nh) mark(today() - off); break;
        case 'u': goback(); break;
        case K_MOUSE:
            if (mb == 64 && sel > 0) sel--;
            if (mb == 65 && sel < nh - 1) sel++;
            if (mb != 0) break;
            if (my == 2)
                for (int v = 0; v < 6; v++)
                    if (mx >= tabx[v] && mx < tabx[v + 1] - 1) { if (v == 5) goto custom; show(v); }
            if (my >= 4 && my - 4 + gtop < nh) {
                int c = mx < gx ? -1 : (mx - gx) / 2, back = gN - 1 - c - gfut;
                sel = my - 4 + gtop;
                if (c < 0 || c >= gN || back < 0) break;
                off = back * gk < gspan ? back * gk : gspan - 1;
                if (gk == 1) mark(today() - off); /* in long views a cell is many days, so a click only goes there */
            }
            break;
        case '1': case '2': case '3': case '4': case '5': show(k - '1'); break;
        case '6':
        custom:
            snprintf(was, sizeof was, "%d", cust);
            if (ask("how many days: ", was)) {
                int c = atoi(pbuf);
                if (c > 0) cust = c > 36500 ? 36500 : c, show(5);
                else snprintf(msg, sizeof msg, "\x1b[31mthat needs to be a number\x1b[0m");
            }
            break;
        case 'a':
            if (ask("new habit: ", "")) { resync(), keep(), addh(pbuf), sel = nh - 1, save(); }
            break;
        case 'r':
            if (!nh) break;
            snprintf(was, sizeof was, "%s", H[sel].name);
            if (strlen(H[sel].name) < sizeof was && ask("rename: ", was) && find(was) >= 0) keep(), free(H[sel].name), H[sel].name = strdup(pbuf), save();
            break;
        case 'd': {
            if (!nh) break;
            char *name = strdup(H[sel].name);
            snprintf(msg, sizeof msg, "delete \x1b[1m%s\x1b[0m and its history? y/n", name);
            render();
            n = tok(b, sizeof b);
            *msg = 0;
            if (n > 0 && (b[0] | 32) == 'y' && find(name) >= 0) {
                keep();
                free(H[sel].name), free(H[sel].d);
                memmove(H + sel, H + sel + 1, (nh-- - sel - 1) * sizeof *H);
                if (sel && sel >= nh) sel--;
                save();
                if (!*msg) snprintf(msg, sizeof msg, "deleted %s. u brings it back", name);
            }
            free(name);
            break;
        }
        case 'x':
            if (!nh) break;
            snprintf(msg, sizeof msg, "\x1b[41;97m careful \x1b[0m this wipes %d habit%s and all of the history", nh, nh == 1 ? "" : "s");
            if (ask("type reset to do it, esc to back out: ", "") && !strcmp(pbuf, "reset")) {
                char bak[4300];
                snprintf(bak, sizeof bak, "%s.bak", path);
                keep();
                *msg = 0;
                if (rename(path, bak)) snprintf(msg, sizeof msg, "\x1b[31mcouldnt make a backup, so nothing was wiped: %s\x1b[0m", err());
                else {
                    clear(), sel = top = off = 0, save();
                    if (!*msg) snprintf(msg, sizeof msg, "all gone. theres one backup, in ~/.tbit/habits.bak");
                }
            } else snprintf(msg, sizeof msg, "nothing was wiped");
            break;
        case '?':
            showhelp = 1, render();
            tok(b, sizeof b);
            showhelp = 0;
            break;
        }
    }
    return 0;
}
