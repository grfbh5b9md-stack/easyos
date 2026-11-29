/*
 * easyOS - minimal fullscreen console UI
 *
 * Pure ANSI + termios, no ncurses, no glibc. Static musl build.
 * Runs on a Linux VT or a serial console as the userland shell of easyOS.
 *
 *   System / Files / Processes / About / Power
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* buffered output                                                     */
/* ------------------------------------------------------------------ */

static char obuf[1 << 16];
static int olen;

static void o(const char *s) {
    size_t n = strlen(s);
    if (olen + (int)n >= (int)sizeof(obuf)) return;
    memcpy(obuf + olen, s, n);
    olen += (int)n;
}

static void of(const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) o(tmp);
}

static void flush_out(void) {
    int off = 0;
    while (off < olen) {
        ssize_t w = write(STDOUT_FILENO, obuf + off, olen - off);
        if (w <= 0) break;
        off += (int)w;
    }
    olen = 0;
}

/* ------------------------------------------------------------------ */
/* screen primitives                                                   */
/* ------------------------------------------------------------------ */

static int W = 80, H = 25;

#define C_DEFAULT 0
#define C_BOLD 1
#define C_DIM 2
#define C_ACCENT 36
#define C_OK 32
#define C_WARN 33
#define C_ERR 31
#define C_INV 7

static void at(int x, int y) { of("\033[%d;%dH", y + 1, x + 1); }

static void color(int c) {
    switch (c) {
        case C_INV: o("\033[0;7m"); break;
        case C_BOLD: o("\033[0;1m"); break;
        case C_DIM: o("\033[0;2m"); break;
        case C_DEFAULT: o("\033[0m"); break;
        default: of("\033[0;%dm", c); break;
    }
}

/* ASCII-only text with clipping; also maps non-printable bytes to '.' */
static void text(int x, int y, int maxw, int c, const char *s) {
    if (y < 0 || y >= H || maxw <= 0 || !s) return;
    if (x < 0) {
        int skip = -x;
        s += skip;
        maxw += x;
        x = 0;
        if (maxw <= 0) return;
    }
    if (x >= W) return;
    if (x + maxw > W) maxw = W - x;
    at(x, y);
    color(c);
    int n = 0;
    for (const char *p = s; *p && n < maxw; p++, n++) {
        char ch = *p;
        if (ch < 32 || ch > 126) ch = '.';
        of("%c", ch);
    }
    o("\033[0m");
}

static void fill(int x, int y, int w, int h, int c) {
    for (int i = 0; i < h; i++) {
        if (y + i < 0 || y + i >= H) continue;
        at(x, y + i);
        color(c);
        for (int j = 0; j < w && x + j < W; j++) o(" ");
        o("\033[0m");
    }
}

static void hline(int x, int y, int w, int c) {
    at(x, y);
    color(c);
    for (int i = 0; i < w && x + i < W; i++) o("-");
    o("\033[0m");
}

static void box(int x, int y, int w, int h, const char *title, int c) {
    if (w < 4 || h < 3) return;
    hline(x + 1, y, w - 2, c);
    hline(x + 1, y + h - 1, w - 2, c);
    for (int i = 1; i < h - 1; i++) {
        text(x, y + i, 1, c, "|");
        text(x + w - 1, y + i, 1, c, "|");
    }
    text(x, y, 1, c, "+");
    text(x + w - 1, y, 1, c, "+");
    text(x, y + h - 1, 1, c, "+");
    text(x + w - 1, y + h - 1, 1, c, "+");
    if (title && *title) {
        char t[96];
        snprintf(t, sizeof(t), " %s ", title);
        int len = (int)strlen(t);
        if (len > w - 4) len = w - 4;
        for (int i = 0; i < len; i++) text(x + 2 + i, y, 1, C_BOLD, " ");
        for (int i = 0; i < len; i++) {
            char ch[2] = {t[i], 0};
            text(x + 2 + i, y, 1, C_BOLD, ch);
        }
    }
}

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static long read_file(const char *path, char *buf, long cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    long total = 0;
    while (total < cap - 1) {
        ssize_t n = read(fd, buf + total, cap - 1 - total);
        if (n <= 0) break;
        total += n;
    }
    buf[total] = 0;
    close(fd);
    return total;
}

static int proc_field(const char *buf, const char *key, long *out) {
    const char *p = strstr(buf, key);
    if (!p) return -1;
    p += strlen(key);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    *out = strtol(p, NULL, 10);
    return 0;
}

static int proc_text(const char *buf, const char *key, char *out, int cap) {
    const char *p = strstr(buf, key);
    if (!p) return -1;
    p += strlen(key);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    int i = 0;
    while (*p && *p != '\n' && i < cap - 1) out[i++] = *p++;
    out[i] = 0;
    while (i > 0 && (out[i - 1] == ' ' || out[i - 1] == '\r')) out[--i] = 0;
    return 0;
}

static void human(char *out, int cap, double bytes) {
    const char *u[] = {"B", "K", "M", "G", "T"};
    int i = 0;
    double v = bytes;
    while (v >= 1024.0 && i < 4) {
        v /= 1024.0;
        i++;
    }
    if (i == 0)
        snprintf(out, cap, "%.0f%s", v, u[i]);
    else
        snprintf(out, cap, "%.1f%s", v, u[i]);
}

static void bar(char *out, int cap, int width, double ratio) {
    if (width < 4) width = 4;
    if (width > cap - 2) width = cap - 2;
    if (ratio < 0) ratio = 0;
    if (ratio > 1) ratio = 1;
    int filled = (int)(ratio * width + 0.5);
    int i = 0;
    for (; i < width; i++) out[i] = (i < filled) ? '#' : '.';
    out[i] = 0;
}

static void fmt_uptime(char *out, int cap) {
    char buf[256];
    if (read_file("/proc/uptime", buf, sizeof(buf)) < 0) {
        snprintf(out, cap, "n/a");
        return;
    }
    long s = (long)atof(buf);
    snprintf(out, cap, "%dd %02ld:%02ld:%02ld", (int)(s / 86400), (s % 86400) / 3600,
             (s % 3600) / 60, s % 60);
}

/* ------------------------------------------------------------------ */
/* system snapshot                                                     */
/* ------------------------------------------------------------------ */

struct sysinfo_t {
    char host[64];
    char kernel[96];
    char arch[32];
    char cpumodel[64];
    int ncpu;
    char uptime[32];
    char load[48];
    char clock[16];
    double mem_total_kb, mem_avail_kb;
    double disk_total, disk_free;
};

static void gather(struct sysinfo_t *si) {
    char buf[8192];
    memset(si, 0, sizeof(*si));

    if (gethostname(si->host, sizeof(si->host)) != 0) snprintf(si->host, sizeof(si->host), "easyos");

    struct utsname un;
    if (uname(&un) == 0) {
        snprintf(si->kernel, sizeof(si->kernel), "%s", un.release);
        snprintf(si->arch, sizeof(si->arch), "%s", un.machine);
    } else {
        snprintf(si->kernel, sizeof(si->kernel), "unknown");
        snprintf(si->arch, sizeof(si->arch), "unknown");
    }

    si->ncpu = 1;
    snprintf(si->cpumodel, sizeof(si->cpumodel), "unknown cpu");
    if (read_file("/proc/cpuinfo", buf, sizeof(buf)) > 0) {
        proc_text(buf, "model name", si->cpumodel, sizeof(si->cpumodel));
        int n = 0;
        for (const char *p = buf; (p = strstr(p, "processor")) != NULL; p++) n++;
        if (n > 0) si->ncpu = n;
    }

    fmt_uptime(si->uptime, sizeof(si->uptime));

    if (read_file("/proc/loadavg", buf, sizeof(buf)) > 0) {
        double a = 0, b = 0, c = 0;
        sscanf(buf, "%lf %lf %lf", &a, &b, &c);
        snprintf(si->load, sizeof(si->load), "%.2f %.2f %.2f", a, b, c);
    } else {
        snprintf(si->load, sizeof(si->load), "n/a");
    }

    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    snprintf(si->clock, sizeof(si->clock), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);

    if (read_file("/proc/meminfo", buf, sizeof(buf)) > 0) {
        long v;
        if (proc_field(buf, "MemTotal", &v) == 0) si->mem_total_kb = (double)v;
        if (proc_field(buf, "MemAvailable", &v) == 0)
            si->mem_avail_kb = (double)v;
        else if (proc_field(buf, "MemFree", &v) == 0)
            si->mem_avail_kb = (double)v;
    }

    struct statfs sf;
    if (statfs("/", &sf) == 0) {
        si->disk_total = (double)sf.f_blocks * (double)sf.f_bsize;
        si->disk_free = (double)sf.f_bavail * (double)sf.f_bsize;
    }
}

/* ------------------------------------------------------------------ */
/* processes                                                           */
/* ------------------------------------------------------------------ */

struct proc_t {
    int pid, ppid;
    char state;
    long rss_kb;
    char comm[40];
};

static int proc_cmp(const void *a, const void *b) {
    return ((const struct proc_t *)a)->pid - ((const struct proc_t *)b)->pid;
}

static int list_procs(struct proc_t *arr, int max) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    int n = 0;
    struct dirent *de;
    char path[64], buf[1024];

    while ((de = readdir(d)) != NULL && n < max) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        snprintf(path, sizeof(path), "/proc/%s/stat", de->d_name);
        if (read_file(path, buf, sizeof(buf)) < 0) continue;

        char *rp = strrchr(buf, ')');
        if (!rp) continue;

        struct proc_t p;
        memset(&p, 0, sizeof(p));
        p.pid = atoi(de->d_name);

        /* fields after "comm)": 3=state 4=ppid ... 24=rss */
        char *q = rp + 2;
        while (*q == ' ') q++;
        p.state = *q ? *q : '?';
        long rss = 0;
        int field = 2;
        while (*q && field < 24) {
            while (*q == ' ') q++;
            if (!*q) break;
            long v = strtol(q, &q, 10);
            field++;
            if (field == 24) break;
            if (field == 2) p.ppid = (int)v;
            (void)v;
        }
        if (field >= 24 && *q) rss = strtol(q, NULL, 10);
        /* the loop above consumed up to field 23, re-parse tail safely */
        p.rss_kb = rss * 4;

        snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);
        if (read_file(path, buf, sizeof(buf)) > 0) {
            buf[strcspn(buf, "\n")] = 0;
            snprintf(p.comm, sizeof(p.comm), "%s", buf);
        } else {
            snprintf(p.comm, sizeof(p.comm), "?");
        }
        arr[n++] = p;
    }
    closedir(d);
    qsort(arr, n, sizeof(arr[0]), proc_cmp);
    return n;
}

/* ------------------------------------------------------------------ */
/* file browser                                                        */
/* ------------------------------------------------------------------ */

#define FM_MAX 200

struct fent_t {
    char name[64];
    int isdir;
    double size;
};

static char cwd[256] = "/";
static struct fent_t fents[FM_MAX];
static int fent_n;
static int fent_sel, fent_top;

static int fent_cmp(const void *a, const void *b) {
    const struct fent_t *x = a, *y = b;
    if (x->isdir != y->isdir) return y->isdir - x->isdir;
    return strcmp(x->name, y->name);
}

static void load_dir(void) {
    fent_n = 0;
    DIR *d = opendir(cwd);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && fent_n < FM_MAX) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        struct fent_t e;
        memset(&e, 0, sizeof(e));
        snprintf(e.name, sizeof(e.name), "%s", de->d_name);
        char full[512];
        snprintf(full, sizeof(full), "%s%s%s", cwd, strcmp(cwd, "/") ? "/" : "", de->d_name);
        struct stat st;
        if (lstat(full, &st) == 0) {
            e.isdir = S_ISDIR(st.st_mode);
            e.size = (double)st.st_size;
        }
        fents[fent_n++] = e;
    }
    closedir(d);
    qsort(fents, fent_n, sizeof(fents[0]), fent_cmp);
    if (fent_sel >= fent_n) fent_sel = fent_n ? fent_n - 1 : 0;
    fent_top = 0;
}

static void path_join(const char *name) {
    char next[256];
    if (!strcmp(name, "..")) {
        if (!strcmp(cwd, "/")) return;
        snprintf(next, sizeof(next), "%s", cwd);
        char *slash = strrchr(next, '/');
        if (slash == next)
            next[1] = 0;
        else if (slash)
            *slash = 0;
    } else {
        snprintf(next, sizeof(next), "%s%s%s", cwd, strcmp(cwd, "/") ? "/" : "", name);
    }
    snprintf(cwd, sizeof(cwd), "%s", next);
    fent_sel = 0;
}

static char view_path[300];
static char *view_buf;
static long view_len;
static int view_off;
static int view_active;

static void view_close(void) {
    view_active = 0;
    if (view_buf) free(view_buf);
    view_buf = NULL;
}

static void view_open(const char *path) {
    if (view_buf) free(view_buf);
    view_buf = malloc(1 << 16);
    if (!view_buf) return;
    view_len = read_file(path, view_buf, 1 << 16);
    if (view_len <= 0) {
        free(view_buf);
        view_buf = NULL;
        return;
    }
    snprintf(view_path, sizeof(view_path), "%s", path);
    view_off = 0;
    view_active = 1;
}

static int view_lines(int *starts, int max) {
    int n = 1;
    if (max > 0) starts[0] = 0;
    for (long i = 0; i < view_len && n < max; i++) {
        if (view_buf[i] == '\n') starts[n++] = (int)i + 1;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* app state                                                           */
/* ------------------------------------------------------------------ */

enum { SC_SYSTEM = 0, SC_FILES, SC_PROCS, SC_ABOUT, SC_POWER, SC_COUNT };

static const char *g_menu[SC_COUNT] = {"System", "Files", "Processes", "About", "Power"};
static int g_sel;
static int g_pane;
static int g_proc_sel;
static struct proc_t g_procs[128];
static int g_proc_n;
static char g_status[96];
static int g_quit;
static int g_shell_req, g_reboot_req, g_poweroff_req;
static struct termios g_saved_tty;

static int menu_w(void) { return 20; }
static int content_x(void) { return menu_w() + 1; }
static int content_w(void) { return W - content_x() - 1; }

/* ------------------------------------------------------------------ */
/* chrome                                                              */
/* ------------------------------------------------------------------ */

static void draw_header(const struct sysinfo_t *si) {
    char line[256];
    snprintf(line, sizeof(line), " easyOS 0.1  |  %s  |  kernel %s  |  up %s  |  %s ", si->host,
             si->kernel, si->uptime, si->clock);
    fill(0, 0, W, 1, C_INV);
    text(0, 0, W, C_INV, line);
}

static void draw_footer(const char *hint) {
    fill(0, H - 1, W, 1, C_INV);
    text(1, H - 1, W - 2, C_INV, hint);
}

static void draw_menu(void) {
    int y = 2, h = H - 4;
    box(0, y, menu_w(), h, "menu", C_ACCENT);
    for (int i = 0; i < SC_COUNT; i++) {
        int sel = (i == g_sel);
        int active = sel && g_pane == 1;
        char line[64];
        snprintf(line, sizeof(line), "%c %-13s", sel ? (active ? '#' : '>') : ' ', g_menu[i]);
        if (sel) {
            fill(1, y + 2 + i, menu_w() - 2, 1, active ? C_INV : C_BOLD);
            text(1, y + 2 + i, menu_w() - 2, active ? C_INV : C_BOLD, line);
        } else {
            text(1, y + 2 + i, menu_w() - 2, C_DEFAULT, line);
        }
    }
    int by = y + h - 5;
    if (by > y + 2 + SC_COUNT + 1) {
        hline(1, by, menu_w() - 2, C_DIM);
        text(2, by + 1, menu_w() - 3, C_DIM, "easyOS 0.1");
        text(2, by + 2, menu_w() - 3, C_DIM, "busybox + ash");
        text(2, by + 3, menu_w() - 3, C_DIM, "tab: switch pane");
    }
}

/* ------------------------------------------------------------------ */
/* system screen                                                       */
/* ------------------------------------------------------------------ */

static void draw_system(void) {
    struct sysinfo_t si;
    gather(&si);

    int bx = content_x(), bw = content_w();
    box(bx, 2, bw, H - 4, "system overview", C_ACCENT);

    int x = bx + 2, w = bw - 4, row = 4;
    char line[256], a[32], t[32], b[64];

    text(x, row, 40, C_DIM, "host");
    text(x + 10, row++, w - 10, C_BOLD, si.host);

    text(x, row, 40, C_DIM, "kernel");
    snprintf(line, sizeof(line), "%s  (%s)", si.kernel, si.arch);
    text(x + 10, row++, w - 10, C_DEFAULT, line);

    text(x, row, 40, C_DIM, "cpu");
    snprintf(line, sizeof(line), "%s  x%d", si.cpumodel, si.ncpu);
    text(x + 10, row++, w - 10, C_DEFAULT, line);

    text(x, row, 40, C_DIM, "uptime");
    text(x + 10, row++, w - 10, C_DEFAULT, si.uptime);

    text(x, row, 40, C_DIM, "load");
    text(x + 10, row++, w - 10, C_DEFAULT, si.load);

    row++;
    int bwid = w - 34;
    if (bwid < 10) bwid = 10;
    if (bwid > 34) bwid = 34;

    double used_kb = si.mem_total_kb - si.mem_avail_kb;
    double ratio = si.mem_total_kb > 0 ? used_kb / si.mem_total_kb : 0;
    bar(b, sizeof(b), bwid, ratio);
    human(a, sizeof(a), used_kb * 1024.0);
    human(t, sizeof(t), si.mem_total_kb * 1024.0);
    int c = ratio > 0.85 ? C_ERR : (ratio > 0.6 ? C_WARN : C_OK);
    text(x, row, 40, C_BOLD, "memory");
    text(x + 10, row, 1, c, "[");
    text(x + 11, row, bwid, c, b);
    text(x + 11 + bwid, row, 1, c, "]");
    snprintf(line, sizeof(line), " %s / %s  %d%%", a, t, (int)(ratio * 100));
    text(x + 12 + bwid, row++, w - 12 - bwid, C_DEFAULT, line);

    double dused = si.disk_total - si.disk_free;
    double dratio = si.disk_total > 0 ? dused / si.disk_total : 0;
    bar(b, sizeof(b), bwid, dratio);
    human(a, sizeof(a), dused);
    human(t, sizeof(t), si.disk_total);
    c = dratio > 0.9 ? C_ERR : C_OK;
    text(x, row, 40, C_BOLD, "disk /");
    text(x + 10, row, 1, c, "[");
    text(x + 11, row, bwid, c, b);
    text(x + 11 + bwid, row, 1, c, "]");
    snprintf(line, sizeof(line), " %s / %s", a, t);
    text(x + 12 + bwid, row++, w - 12 - bwid, C_DEFAULT, line);

    row++;
    hline(x, row++, w, C_DIM);
    row++;
    text(x, row++, w, C_BOLD, "what am i looking at?");
    text(x, row++, w, C_DEFAULT, "A bootable Linux system built from a stock kernel");
    text(x, row++, w, C_DEFAULT, "plus a hand-written initramfs: no distro, no package");
    text(x, row++, w, C_DEFAULT, "manager, no X11. Just PID 1 and this screen.");
    row++;
    text(x, row++, w, C_DIM, "modules    : none loaded, kernel boots monolithic");
    text(x, row++, w, C_DIM, "rootfs     : initramfs on tmpfs, lives in RAM");
    text(x, row++, w, C_DIM, "pid 1      : /init (POSIX shell)");
}

/* ------------------------------------------------------------------ */
/* files screen                                                        */
/* ------------------------------------------------------------------ */

static void draw_files(void) {
    int bx = content_x(), bw = content_w();
    box(bx, 2, bw, H - 4, view_active ? "viewer" : "files", C_ACCENT);
    int x = bx + 2, w = bw - 4;

    if (view_active) {
        text(x, 4, w, C_BOLD, view_path);
        hline(x, 5, w, C_DIM);

        int starts[4096];
        int lines = view_lines(starts, 4096);
        int rows = H - 9;
        if (view_off > lines - 1) view_off = lines > 0 ? lines - 1 : 0;
        for (int i = 0; i < rows && view_off + i < lines; i++) {
            int idx = view_off + i;
            int end = (idx + 1 < lines) ? starts[idx + 1] : (int)view_len;
            int len = end - starts[idx];
            if (len > 0 && view_buf[end - 1] == '\n') len--;
            if (len < 0) len = 0;
            char *seg = malloc((size_t)len + 1);
            if (!seg) break;
            memcpy(seg, view_buf + starts[idx], (size_t)len);
            seg[len] = 0;
            text(x, 6 + i, w, C_DEFAULT, seg);
            free(seg);
        }
        char st[64];
        snprintf(st, sizeof(st), "lines %d-%d of %d", view_off + 1,
                 (view_off + rows < lines) ? view_off + rows : lines, lines);
        draw_footer("Up/Down scroll   PgUp/PgDn page   q close");
        text(W - (int)strlen(st) - 13, H - 1, (int)strlen(st), C_INV, st);
        return;
    }

    text(x, 4, w, C_BOLD, cwd);
    hline(x, 5, w, C_DIM);

    int rows = H - 10;
    if (fent_sel < fent_top) fent_top = fent_sel;
    if (fent_sel >= fent_top + rows) fent_top = fent_sel - rows + 1;

    for (int i = 0; i < rows; i++) {
        int idx = fent_top + i;
        if (idx >= fent_n) break;
        char line[192], sz[24] = "";
        if (!fents[idx].isdir) human(sz, sizeof(sz), fents[idx].size);
        snprintf(line, sizeof(line), "%-7s %-32s %10s", fents[idx].isdir ? "<DIR>" : "",
                 fents[idx].name, sz);
        int sel = (idx == fent_sel);
        if (sel) {
            fill(x, 6 + i, w, 1, C_INV);
            text(x, 6 + i, w, C_INV, line);
        } else {
            text(x, 6 + i, w, fents[idx].isdir ? C_ACCENT : C_DEFAULT, line);
        }
    }

    char st[64];
    snprintf(st, sizeof(st), "%d entries", fent_n);
    text(x, H - 4, 40, C_DIM, st);
}

/* ------------------------------------------------------------------ */
/* processes screen                                                    */
/* ------------------------------------------------------------------ */

static void draw_procs(void) {
    int bx = content_x(), bw = content_w();
    box(bx, 2, bw, H - 4, "processes", C_ACCENT);
    int x = bx + 2, w = bw - 4;

    g_proc_n = list_procs(g_procs, 128);

    char head[128];
    snprintf(head, sizeof(head), "%-6s %-6s %-4s %-9s %s", "PID", "PPID", "ST", "RSS", "COMMAND");
    text(x, 4, w, C_BOLD, head);
    hline(x, 5, w, C_DIM);

    int rows = H - 10;
    if (g_proc_sel >= g_proc_n) g_proc_sel = g_proc_n ? g_proc_n - 1 : 0;
    int top = 0;
    if (g_proc_sel >= rows) top = g_proc_sel - rows + 1;

    for (int i = 0; i < rows && top + i < g_proc_n; i++) {
        struct proc_t *p = &g_procs[top + i];
        char rss[24], line[192];
        human(rss, sizeof(rss), (double)p->rss_kb * 1024.0);
        snprintf(line, sizeof(line), "%-6d %-6d %-4c %-9s %s", p->pid, p->ppid, p->state, rss,
                 p->comm);
        int sel = (top + i == g_proc_sel);
        if (sel) {
            fill(x, 6 + i, w, 1, C_INV);
            text(x, 6 + i, w, C_INV, line);
        } else {
            text(x, 6 + i, w, p->state == 'R' ? C_OK : C_DEFAULT, line);
        }
    }

    char st[64];
    snprintf(st, sizeof(st), "%d tasks", g_proc_n);
    text(x, H - 4, 40, C_DIM, st);
}

/* ------------------------------------------------------------------ */
/* about screen                                                        */
/* ------------------------------------------------------------------ */

static void draw_about(void) {
    int bx = content_x(), bw = content_w();
    box(bx, 2, bw, H - 4, "about", C_ACCENT);
    int x = bx + 2, w = bw - 4;

    const char *logo[] = {
        "####  ##   ### #   #  ##   ###",
        "#    #  # #    #   # #  # #   ",
        "###  ####  ##   # #  #  #  ## ",
        "#    #  #    #   #   #  #    #",
        "#### #  # ###    #    ##  ### ",
    };
    int y = 4;
    for (int i = 0; i < 5; i++) text(x, y + i, w, C_ACCENT, logo[i]);

    y += 7;
    text(x, y++, w, C_BOLD, "a very small linux, assembled by hand");
    y++;
    text(x, y++, w, C_DEFAULT, "* kernel   : stock linux 6.18 (x86_64)");
    text(x, y++, w, C_DEFAULT, "* userland : busybox 1.37, one static binary");
    text(x, y++, w, C_DEFAULT, "* init     : /init, a short POSIX shell script");
    text(x, y++, w, C_DEFAULT, "* ui       : this screen, C + ANSI escapes");
    text(x, y++, w, C_DEFAULT, "* rootfs   : initramfs in RAM, about 2 MB");
    y++;
    text(x, y++, w, C_DIM, "no systemd, no glibc, no package manager.");
    text(x, y++, w, C_DIM, "everything here came off the boot medium.");
}

/* ------------------------------------------------------------------ */
/* power screen                                                        */
/* ------------------------------------------------------------------ */

static void draw_power(void) {
    int bx = content_x(), bw = content_w();
    box(bx, 2, bw, H - 4, "power", C_ACCENT);
    int x = bx + 2, w = bw - 4;

    text(x, 4, w, C_BOLD, "END THE SESSION");
    text(x, 6, w, C_DEFAULT, "r    reboot");
    text(x, 7, w, C_DEFAULT, "p    power off");
    text(x, 8, w, C_DEFAULT, "s    drop to a root shell");
    text(x, 10, w, C_DIM, "the root fs lives in RAM, so a reboot always");
    text(x, 11, w, C_DIM, "brings back a pristine system.");
}

/* ------------------------------------------------------------------ */
/* draw                                                                */
/* ------------------------------------------------------------------ */

static const char *footer_hint(void) {
    switch (g_sel) {
        case SC_SYSTEM: return "Up/Down select   Tab focus   Enter open   r refresh   q quit";
        case SC_FILES: return "Up/Down move   Enter open   BkSp parent   q menu";
        case SC_PROCS: return "Up/Down move   k SIGTERM   q menu";
        case SC_ABOUT: return "q back";
        case SC_POWER: return "r reboot   p poweroff   s shell   q back";
    }
    return "";
}

static void draw(void) {
    struct sysinfo_t si;
    gather(&si);
    olen = 0;
    o("\033[H");
    draw_header(&si);
    draw_menu();
    switch (g_sel) {
        case SC_SYSTEM: draw_system(); break;
        case SC_FILES: draw_files(); break;
        case SC_PROCS: draw_procs(); break;
        case SC_ABOUT: draw_about(); break;
        case SC_POWER: draw_power(); break;
    }
    draw_footer(footer_hint());
    if (g_status[0]) text(2, H - 2, W - 4, C_WARN, g_status);
    flush_out();
}

/* ------------------------------------------------------------------ */
/* input                                                               */
/* ------------------------------------------------------------------ */

enum { K_UP = 1000, K_DOWN, K_LEFT, K_RIGHT, K_PGUP, K_PGDN, K_TAB, K_ESC, K_NONE };

/* ---- evdev keyboard fallback ------------------------------------- */
static int ev_fd = -1;

static int map_keycode(int code) {
    if (code >= KEY_A && code <= KEY_Z) return 'a' + (code - KEY_A);
    if (code >= KEY_1 && code <= KEY_9) return '1' + (code - KEY_1);
    switch (code) {
        case KEY_0: return '0';
        case KEY_ESC: return 27;
        case KEY_ENTER: return '\r';
        case KEY_BACKSPACE: return 127;
        case KEY_SPACE: return ' ';
        case KEY_TAB: return K_TAB;
        case KEY_UP: return K_UP;
        case KEY_DOWN: return K_DOWN;
        case KEY_LEFT: return K_LEFT;
        case KEY_RIGHT: return K_RIGHT;
        case KEY_PAGEUP: return K_PGUP;
        case KEY_PAGEDOWN: return K_PGDN;
        case KEY_SLASH: return '/';
        case KEY_DOT: return '.';
        case KEY_MINUS: return '-';
    }
    return K_NONE;
}

static void ev_init(void) {
    char path[64];
    for (int i = 0; i < 32; i++) {
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        unsigned long bits[4] = {0};
        if (ioctl(fd, EVIOCGBIT(0, sizeof(bits)), bits) == 0 &&
            (bits[0] & (1UL << EV_KEY))) {
            ev_fd = fd;
            return;
        }
        close(fd);
    }
}

static int ev_key(void) {
    if (ev_fd < 0) return -1;
    struct pollfd p = {.fd = ev_fd, .events = POLLIN};
    if (poll(&p, 1, 0) <= 0) return -1;
    struct input_event ev[32];
    ssize_t got = read(ev_fd, ev, sizeof(ev));
    if (got <= 0) return -1;
    int cnt = (int)(got / (ssize_t)sizeof(struct input_event));
    for (int i = 0; i < cnt; i++)
        if (ev[i].type == EV_KEY && ev[i].value == 1) return map_keycode(ev[i].code);
    return -1;
}

static int read_byte(int ms) {
    struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
    int r = poll(&p, 1, ms);
    if (r <= 0) return -1;
    unsigned char c;
    if (read(STDIN_FILENO, &c, 1) != 1) return -1;
    return c;
}

static int read_key(int ms) {
    int c = read_byte(ms);
    if (c < 0) {
        int k = ev_key();
        return k >= 0 ? k : K_NONE;
    }
    if (c != 27) return c;
    int c2 = read_byte(40);
    if (c2 < 0) return K_ESC;
    if (c2 != '[') return K_ESC;
    int c3 = read_byte(40);
    if (c3 < 0) return K_ESC;
    switch (c3) {
        case 'A': return K_UP;
        case 'B': return K_DOWN;
        case 'C': return K_RIGHT;
        case 'D': return K_LEFT;
        case '5': read_byte(40); return K_PGUP;
        case '6': read_byte(40); return K_PGDN;
    }
    return K_ESC;
}

/* ------------------------------------------------------------------ */
/* terminal / actions                                                  */
/* ------------------------------------------------------------------ */

static void enter_tty(void) {
    tcgetattr(STDIN_FILENO, &g_saved_tty);
    struct termios raw = g_saved_tty;
    raw.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    raw.c_oflag &= ~OPOST;
    raw.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    raw.c_cflag |= CS8;
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
}

static void leave_tty(void) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved_tty);
}

static void run_shell(void) {
    leave_tty();
    o("\033[?25h\033[?1049l\033[0m\033[H\033[2J");
    flush_out();
    printf("\neasyOS root shell - type 'exit' to return\n\n");
    fflush(stdout);

    pid_t p = fork();
    if (p == 0) {
        execl("/bin/sh", "sh", "-i", (char *)NULL);
        _exit(127);
    }
    int st = 0;
    if (p > 0) waitpid(p, &st, 0);
    printf("\n[back to the ui]\n");
    fflush(stdout);
    usleep(250000);

    enter_tty();
    o("\033[?1049h\033[?25l\033[2J");
    flush_out();
}

static void do_power(int how) {
    o("\033[?25h\033[?1049l\033[0m\033[H\033[2J");
    flush_out();
    sync();
    printf(how == 0 ? "rebooting...\n" : "powering off...\n");
    fflush(stdout);
    reboot(how == 0 ? RB_AUTOBOOT : RB_POWER_OFF);
    execl("/bin/busybox", "busybox", how == 0 ? "reboot" : "poweroff", "-f", (char *)NULL);
    _exit(0);
}

/* ------------------------------------------------------------------ */
/* key handling                                                        */
/* ------------------------------------------------------------------ */

static void handle_key(int k) {
    g_status[0] = 0;

    if (k == 'q' || k == K_ESC) {
        if (g_sel == SC_FILES && view_active) {
            view_close();
            return;
        }
        if (g_pane == 1) {
            g_pane = 0;
            return;
        }
        g_quit = 1;
        return;
    }

    if (k == K_TAB) {
        g_pane = !g_pane;
        return;
    }

    if (k == 'r' && g_sel != SC_POWER) {
        snprintf(g_status, sizeof(g_status), "refreshed");
        return;
    }

    if (g_pane == 0) {
        if (k == K_UP) g_sel = (g_sel + SC_COUNT - 1) % SC_COUNT;
        if (k == K_DOWN) g_sel = (g_sel + 1) % SC_COUNT;
        if (k == '\r' || k == '\n' || k == K_RIGHT) {
            g_pane = 1;
            if (g_sel == SC_FILES) load_dir();
            if (g_sel == SC_PROCS) g_proc_sel = 0;
        }
        if (g_sel == SC_POWER) {
            if (k == 's') g_shell_req = 1;
            if (k == 'r') g_reboot_req = 1;
            if (k == 'p') g_poweroff_req = 1;
        }
        return;
    }

    switch (g_sel) {
        case SC_FILES: {
            if (view_active) {
                int starts[4096];
                int lines = view_lines(starts, 4096);
                int rows = H - 9;
                if (k == K_UP && view_off > 0) view_off--;
                if (k == K_DOWN && view_off + 1 < lines) view_off++;
                if (k == K_PGUP) {
                    view_off -= rows;
                    if (view_off < 0) view_off = 0;
                }
                if (k == K_PGDN) {
                    view_off += rows;
                    if (view_off > lines - 1) view_off = lines - 1;
                }
                break;
            }
            if (k == K_UP && fent_sel > 0) fent_sel--;
            if (k == K_DOWN && fent_sel + 1 < fent_n) fent_sel++;
            if (k == 127 || k == 8) {
                path_join("..");
                load_dir();
            }
            if ((k == '\r' || k == '\n' || k == K_RIGHT) && fent_n > 0) {
                struct fent_t *e = &fents[fent_sel];
                if (e->isdir) {
                    path_join(e->name);
                    load_dir();
                } else {
                    char full[512];
                    snprintf(full, sizeof(full), "%s%s%s", cwd, strcmp(cwd, "/") ? "/" : "",
                             e->name);
                    view_open(full);
                    if (!view_active) snprintf(g_status, sizeof(g_status), "cannot open %s", e->name);
                }
            }
            break;
        }
        case SC_PROCS: {
            if (k == K_UP && g_proc_sel > 0) g_proc_sel--;
            if (k == K_DOWN && g_proc_sel + 1 < g_proc_n) g_proc_sel++;
            if (k == 'k' && g_proc_n > 0) {
                int pid = g_procs[g_proc_sel].pid;
                if (pid > 1 && kill(pid, SIGTERM) == 0)
                    snprintf(g_status, sizeof(g_status), "SIGTERM -> %d", pid);
                else
                    snprintf(g_status, sizeof(g_status), "cannot signal %d", pid);
            }
            break;
        }
        case SC_POWER: {
            if (k == 'r') g_reboot_req = 1;
            if (k == 'p') g_poweroff_req = 1;
            if (k == 's') g_shell_req = 1;
            break;
        }
        default: break;
    }
}

/* ------------------------------------------------------------------ */

int main(void) {
    if (!isatty(STDIN_FILENO)) {
        int fd = open("/dev/tty0", O_RDWR);
        if (fd < 0) fd = open("/dev/console", O_RDWR);
        if (fd >= 0) {
            dup2(fd, STDIN_FILENO);
            dup2(fd, STDOUT_FILENO);
            if (fd > 2) close(fd);
        }
    }

    enter_tty();
    ev_init();
    o("\033[?1049h\033[?25l\033[2J\033[H");
    flush_out();

    load_dir();

    while (!g_quit) {
        struct winsize ws;
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
            W = ws.ws_col;
            H = ws.ws_row;
        }
        if (W < 60 || H < 20) {
            olen = 0;
            o("\033[H\033[2J");
            text(2, 2, W - 4, C_ERR, "terminal too small");
            char m[64];
            snprintf(m, sizeof(m), "need at least 60x20, have %dx%d", W, H);
            text(2, 4, W - 4, C_DEFAULT, m);
            flush_out();
            int k = read_key(500);
            if (k == 'q' || k == K_ESC) break;
            continue;
        }

        draw();

        int k = read_key(1000);
        if (k == K_NONE) continue;
        handle_key(k);

        if (g_shell_req) {
            g_shell_req = 0;
            run_shell();
        }
        if (g_reboot_req) do_power(0);
        if (g_poweroff_req) do_power(1);
    }

    o("\033[?25h\033[?1049l\033[0m");
    flush_out();
    leave_tty();
    return 0;
}
