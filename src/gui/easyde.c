/*
 * easyDE - the easyOS desktop
 *
 * Draws straight into /dev/fb0: no X server, no Wayland, no toolkit.
 * Windows are rectangles, text is an 8x16 bitmap font, input comes from
 * evdev (absolute pointers) or /dev/input/mice, plus evdev keyboards.
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#ifdef USE_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#else
#include <linux/fb.h>
#endif
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/vfs.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "font8x16.h"

#define KDSETMODE 0x4B3A
#define KD_GRAPHICS 1
#define KD_TEXT 0

/* diagnostics land on the kernel log, which is handy over a serial line */
static void klog(const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line + 3, sizeof(line) - 3, fmt, ap);
    va_end(ap);
    memcpy(line, "<2>", 3);
    int fd = open("/dev/kmsg", O_WRONLY);
    if (fd < 0) return;
    if (n > 0) {
        ssize_t r = write(fd, line, (size_t)n + 3);
        (void)r;
    }
    close(fd);
}

/* ------------------------------------------------------------------ */
/* framebuffer                                                         */
/* ------------------------------------------------------------------ */

static struct {
    int fd;
    unsigned char *mem;
    size_t maplen;
    uint32_t *buf;
    int w, h, bpp, line, pitch;
    int ready;
} FB;

#ifdef USE_X11
/* ---- X11 backend ------------------------------------------------- */
static Display *dpy;
static Window win;
static GC xgc;
static XImage *ximg;
static int xscreen;
static void *blank_cursor_bits;

static int init_fb(void) {
    dpy = XOpenDisplay(NULL);
    if (!dpy) return 0;
    xscreen = DefaultScreen(dpy);
    FB.w = DisplayWidth(dpy, xscreen);
    FB.h = DisplayHeight(dpy, xscreen);
    FB.bpp = 32;
    FB.buf = calloc((size_t)FB.w * FB.h, 4);
    if (!FB.buf) return 0;

    win = XCreateSimpleWindow(dpy, RootWindow(dpy, xscreen), 0, 0, (unsigned)FB.w,
                              (unsigned)FB.h, 0, 0, 0);
    XSetWindowAttributes attrs;
    attrs.override_redirect = True; /* full-screen, no window manager needed */
    attrs.background_pixel = 0;
    XChangeWindowAttributes(dpy, win, CWOverrideRedirect | CWBackPixel, &attrs);
    XSelectInput(dpy, win,
                 ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                     KeyPressMask | StructureNotifyMask);
    XMapRaised(dpy, win);

    /* the pointer is drawn by us, so hide the server's */
    char data = 0;
    Pixmap pm = XCreateBitmapFromData(dpy, win, &data, 1, 1);
    XColor black = {0};
    Cursor c = XCreatePixmapCursor(dpy, pm, pm, &black, &black, 0, 0);
    XDefineCursor(dpy, win, c);

    xgc = XCreateGC(dpy, win, 0, NULL);
    ximg = XCreateImage(dpy, DefaultVisual(dpy, xscreen), (unsigned)DefaultDepth(dpy, xscreen),
                        ZPixmap, 0, (char *)FB.buf, (unsigned)FB.w, (unsigned)FB.h, 32, 0);
    if (!ximg) return 0;
    FB.ready = 1;
    klog("easyde: x11 %dx%d\n", FB.w, FB.h);
    return 1;
}

static void flip(void) {
    if (!FB.ready) return;
    XPutImage(dpy, win, xgc, ximg, 0, 0, 0, 0, (unsigned)FB.w, (unsigned)FB.h);
    XFlush(dpy);
}
#else
static int init_fb(void) {
    const char *devs[] = {"/dev/fb0", "/dev/fb1", NULL};
    for (int i = 0; devs[i]; i++) {
        int fd = open(devs[i], O_RDWR);
        if (fd < 0) continue;
        struct fb_var_screeninfo vi;
        struct fb_fix_screeninfo fi;
        if (ioctl(fd, FBIOGET_VSCREENINFO, &vi) < 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fi) < 0) {
            close(fd);
            continue;
        }
        size_t maplen = fi.smem_len;
        if (maplen == 0) maplen = (size_t)fi.line_length * vi.yres;
        unsigned char *mem = mmap(NULL, maplen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mem == MAP_FAILED) {
            close(fd);
            continue;
        }
        FB.fd = fd;
        FB.mem = mem;
        FB.maplen = maplen;
        FB.w = vi.xres;
        FB.h = vi.yres;
        FB.bpp = vi.bits_per_pixel;
        FB.line = fi.line_length;
        FB.pitch = fi.line_length / (vi.bits_per_pixel / 8);
        FB.buf = calloc((size_t)FB.w * FB.h, 4);
        if (!FB.buf) return 0;
        FB.ready = 1;
        klog("easyde: fb %dx%d %dbpp line=%d\n", FB.w, FB.h, FB.bpp, FB.line);
        return 1;
    }
    return 0;
}

static void flip(void) {
    if (!FB.ready) return;
    if (FB.bpp == 32) {
        for (int y = 0; y < FB.h; y++) {
            uint32_t *dst = (uint32_t *)(FB.mem + (size_t)y * FB.line);
            const uint32_t *src = FB.buf + (size_t)y * FB.w;
            if (FB.pitch == FB.w)
                memcpy(dst, src, (size_t)FB.w * 4);
            else
                for (int x = 0; x < FB.w; x++) dst[x] = src[x];
        }
    } else if (FB.bpp == 16) {
        for (int y = 0; y < FB.h; y++) {
            uint16_t *dst = (uint16_t *)(FB.mem + (size_t)y * FB.line);
            const uint32_t *src = FB.buf + (size_t)y * FB.w;
            for (int x = 0; x < FB.w; x++) {
                uint32_t c = src[x];
                dst[x] = (uint16_t)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x001f));
            }
        }
    }
}

#endif /* USE_X11 */

/* ------------------------------------------------------------------ */
/* drawing                                                             */
/* ------------------------------------------------------------------ */

static inline uint32_t rgb(int r, int g, int b) {
    return ((uint32_t)(r & 255) << 16) | ((uint32_t)(g & 255) << 8) | (uint32_t)(b & 255);
}

static void px(int x, int y, uint32_t c) {
    if (x < 0 || y < 0 || x >= FB.w || y >= FB.h) return;
    FB.buf[(size_t)y * FB.w + x] = c;
}

static void blend(int x, int y, uint32_t c, int a) {
    if (x < 0 || y < 0 || x >= FB.w || y >= FB.h) return;
    uint32_t *p = &FB.buf[(size_t)y * FB.w + x];
    uint32_t d = *p;
    int r = (int)((c >> 16 & 255) * a + (d >> 16 & 255) * (255 - a)) / 255;
    int g = (int)((c >> 8 & 255) * a + (d >> 8 & 255) * (255 - a)) / 255;
    int b = (int)((c & 255) * a + (d & 255) * (255 - a)) / 255;
    *p = rgb(r, g, b);
}

static void fill_rect(int x, int y, int w, int h, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > FB.w ? FB.w : x + w;
    int y1 = y + h > FB.h ? FB.h : y + h;
    for (int j = y0; j < y1; j++) {
        uint32_t *row = FB.buf + (size_t)j * FB.w;
        for (int i = x0; i < x1; i++) row[i] = c;
    }
}

static void frame_rect(int x, int y, int w, int h, uint32_t c) {
    fill_rect(x, y, w, 1, c);
    fill_rect(x, y + h - 1, w, 1, c);
    fill_rect(x, y, 1, h, c);
    fill_rect(x + w - 1, y, 1, h, c);
}

static void round_rect(int x, int y, int w, int h, int r, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    fill_rect(x + r, y, w - 2 * r, h, c);
    fill_rect(x, y + r, r, h - 2 * r, c);
    fill_rect(x + w - r, y + r, r, h - 2 * r, c);
    for (int j = 0; j < r; j++)
        for (int i = 0; i < r; i++) {
            int dx = r - i, dy = r - j;
            if (dx * dx + dy * dy <= r * r + 1) {
                px(x + i, y + j, c);
                px(x + w - 1 - i, y + j, c);
                px(x + i, y + h - 1 - j, c);
                px(x + w - 1 - i, y + h - 1 - j, c);
            }
        }
}

static void round_frame(int x, int y, int w, int h, int r, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    fill_rect(x + r, y, w - 2 * r, 1, c);
    fill_rect(x + r, y + h - 1, w - 2 * r, 1, c);
    fill_rect(x, y + r, 1, h - 2 * r, c);
    fill_rect(x + w - 1, y + r, 1, h - 2 * r, c);
    for (int j = 0; j < r; j++)
        for (int i = 0; i < r; i++) {
            int dx = r - i, dy = r - j;
            if (dx * dx + dy * dy > r * r + 1) continue;
            px(x + i, y + j, c);
            px(x + w - 1 - i, y + j, c);
            px(x + i, y + h - 1 - j, c);
            px(x + w - 1 - i, y + h - 1 - j, c);
        }
}

static void text(int x, int y, uint32_t c, const char *s) {
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = '?';
        const unsigned char *g = font8x16[ch - 32];
        for (int row = 0; row < 16; row++) {
            unsigned char bits = g[row];
            for (int col = 0; col < 8; col++)
                if (bits & (0x80 >> col)) px(x + col, y + row, c);
        }
        x += 8;
        if (x >= FB.w) return;
    }
}

static int text_w(const char *s) { return (int)strlen(s) * 8; }

static void text_clip(int x, int y, int maxw, uint32_t c, const char *s) {
    if (maxw <= 0) return;
    char tmp[512];
    int n = 0;
    while (s[n] && n < maxw / 8 && n < (int)sizeof(tmp) - 1) {
        tmp[n] = s[n];
        n++;
    }
    tmp[n] = 0;
    text(x, y, c, tmp);
}

static void circle(int cx, int cy, int r, uint32_t c, int filled) {
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++) {
            int d2 = x * x + y * y;
            if (filled) {
                if (d2 <= r * r + r) px(cx + x, cy + y, c);
            } else if (d2 <= r * r + r && d2 >= (r - 1) * (r - 1)) {
                px(cx + x, cy + y, c);
            }
        }
}

/* ------------------------------------------------------------------ */
/* palette                                                             */
/* ------------------------------------------------------------------ */

#define C_PANEL 0x0a1017
#define C_PANEL_BORDER 0x1e3247
#define C_PANEL_TEXT 0x8ea5bc
#define C_PANEL_BRIGHT 0xe8f1fa
#define C_ACCENT 0x36d3e3
#define C_DOCK_IDLE 0x16263a
#define C_DOCK_BORDER 0x2a405a

#define C_WIN_BG 0xf6f8fb
#define C_WIN_BORDER 0x9db0c5
#define C_TITLE_ACTIVE 0x23405e
#define C_TITLE_IDLE 0xe2e9f2
#define C_DIVIDER 0xdadfe8

#define C_TEXT 0x1b2531
#define C_MUTED 0x5d6c7c
#define C_OK 0x2f9e6a
#define C_WARN 0xc98518
#define C_CRIT 0xc0453f

/* ------------------------------------------------------------------ */
/* input                                                               */
/* ------------------------------------------------------------------ */

static int g_wheel;
static int mouse_x, mouse_y;
static int mouse_down, mouse_click;
static int quit_requested;
static int need_redraw = 1;

static int ptr_fd = -1;      /* evdev pointer, absolute (tablet) or relative (mouse) */
static int ptr_abs;
static int mice_fd = -1;     /* /dev/input/mice fallback */
static int tty_fd = -1;
static int kbd_fds[8], kbd_n;
static int claimed[32];   /* event numbers we already opened, so rescans do not duplicate */
static int claimed[32];   /* event numbers we already opened, so rescans do not duplicate */
static int abs_x_min, abs_x_max = 1, abs_y_min, abs_y_max = 1;

static int evtest(const unsigned long *bits, int bit) {
    return (int)((bits[bit / (int)(8 * sizeof(long))] >> (bit % (int)(8 * sizeof(long)))) & 1UL);
}

/* USB devices enumerate a moment after boot, so this runs more than once:
   anything we already have stays, new devices are appended. */
static void scan_input(int initial) {
    char path[64];
    for (int i = 0; i < 32 && kbd_n < 8; i++) {
        if (claimed[i]) continue;
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        unsigned long evbit[4] = {0}, keybit[8] = {0};
        char name[80] = "?";
        if (ioctl(fd, EVIOCGBIT(0, sizeof(evbit)), evbit) < 0) {
            close(fd);
            continue;
        }
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybit)), keybit);

        int is_btn = evtest(keybit, BTN_LEFT);
        int has_abs = evtest(evbit, EV_ABS);
        int has_rel = evtest(evbit, EV_REL);

        /* an absolute pointer (tablet) always beats a relative one */
        if (has_abs && is_btn && !ptr_abs) {
            struct input_absinfo ai;
            if (ioctl(fd, EVIOCGABS(ABS_X), &ai) == 0) {
                abs_x_min = ai.minimum;
                abs_x_max = ai.maximum > ai.minimum ? ai.maximum : 1;
                if (ioctl(fd, EVIOCGABS(ABS_Y), &ai) == 0) {
                    abs_y_min = ai.minimum;
                    abs_y_max = ai.maximum > ai.minimum ? ai.maximum : 1;
                    if (ptr_fd >= 0) close(ptr_fd);
                    if (mice_fd >= 0) {
                        close(mice_fd);
                        mice_fd = -1;
                    }
                    ptr_fd = fd;
                    ptr_abs = 1;
                    claimed[i] = 1;
                    klog("easyde: ptr abs %s\n", name);
                    continue;
                }
            }
        }
        if (ptr_fd < 0 && has_rel && is_btn) {
            ptr_fd = fd;
            ptr_abs = 0;
            claimed[i] = 1;
            klog("easyde: ptr rel %s\n", name);
            continue;
        }
        if (evtest(evbit, EV_KEY) && !is_btn) {
            klog("easyde: kbd %s\n", name);
            claimed[i] = 1;
            kbd_fds[kbd_n++] = fd;
            continue;
        }
        close(fd);
    }

    if (ptr_fd < 0 && !ptr_abs) {
        if (mice_fd < 0) {
            mice_fd = open("/dev/input/mice", O_RDONLY | O_NONBLOCK);
            if (mice_fd >= 0) klog("easyde: ptr /dev/input/mice\n");
        }
    }

    if (initial) {
        tty_fd = open("/dev/tty0", O_RDONLY | O_NONBLOCK);
        if (tty_fd < 0) tty_fd = open("/dev/console", O_RDONLY | O_NONBLOCK);
        mouse_x = FB.w / 2;
        mouse_y = FB.h / 2;
    }
}

static void handle_keycode(int code, int value) {
    if (value != 1) return;
    if (code == KEY_ESC) quit_requested = 1;
}

static void pointer_event(const struct input_event *ev) {
    if (ev->type == EV_ABS) {
        if (ev->code == ABS_X) {
            long span = abs_x_max - abs_x_min;
            mouse_x = (int)((ev->value - abs_x_min) * (FB.w - 1) / (span ? span : 1));
            need_redraw = 1;
        } else if (ev->code == ABS_Y) {
            long span = abs_y_max - abs_y_min;
            mouse_y = (int)((ev->value - abs_y_min) * (FB.h - 1) / (span ? span : 1));
            need_redraw = 1;
        }
    } else if (ev->type == EV_REL) {
        if (ev->code == REL_X) mouse_x += ev->value;
        if (ev->code == REL_Y) mouse_y += ev->value;
        if (ev->code == REL_WHEEL) g_wheel += ev->value > 0 ? -1 : 1;
        if (mouse_x < 0) mouse_x = 0;
        if (mouse_y < 0) mouse_y = 0;
        if (mouse_x >= FB.w) mouse_x = FB.w - 1;
        if (mouse_y >= FB.h) mouse_y = FB.h - 1;
        need_redraw = 1;
    } else if (ev->type == EV_KEY && ev->code == BTN_LEFT) {
        if (ev->value == 1) {
            mouse_down = 1;
            mouse_click = 1;
        } else if (ev->value == 0) {
            mouse_down = 0;
        }
        need_redraw = 1;
    }
}

#ifdef USE_X11
static void x11_pump(void) {
    while (XPending(dpy)) {
        XEvent e;
        XNextEvent(dpy, &e);
        if (e.type == Expose || e.type == ConfigureNotify) need_redraw = 1;
    }
}
#endif

static void poll_input(void) {
#ifdef USE_X11
    x11_pump();
#endif
    struct pollfd pfd[11];
    int kind[11], idx[11];
    int n = 0;

    if (ptr_fd >= 0) {
        pfd[n].fd = ptr_fd;
        pfd[n].events = POLLIN;
        kind[n] = 0;
        idx[n] = 0;
        n++;
    } else if (mice_fd >= 0) {
        pfd[n].fd = mice_fd;
        pfd[n].events = POLLIN;
        kind[n] = 3;
        idx[n] = 0;
        n++;
    }
    for (int i = 0; i < kbd_n; i++) {
        pfd[n].fd = kbd_fds[i];
        pfd[n].events = POLLIN;
        kind[n] = 1;
        idx[n] = i;
        n++;
    }
    if (tty_fd >= 0) {
        pfd[n].fd = tty_fd;
        pfd[n].events = POLLIN;
        kind[n] = 2;
        idx[n] = 0;
        n++;
    }
    if (n == 0) {
        usleep(16000);
        return;
    }

    int r = poll(pfd, (nfds_t)n, 16);
    if (r <= 0) return;

    for (int i = 0; i < n; i++) {
        if (!(pfd[i].revents & POLLIN)) continue;

        if (kind[i] == 0) {
            struct input_event ev[32];
            ssize_t got = read(ptr_fd, ev, sizeof(ev));
            if (got <= 0) continue;
            int cnt = (int)(got / (ssize_t)sizeof(struct input_event));
            for (int k = 0; k < cnt; k++) pointer_event(&ev[k]);
        } else if (kind[i] == 3) {
            signed char pk[4];
            ssize_t got = read(mice_fd, pk, sizeof(pk));
            if (got == 3 || got == 4) {
                mouse_x += pk[1];
                mouse_y -= pk[2];
                if (mouse_x < 0) mouse_x = 0;
                if (mouse_y < 0) mouse_y = 0;
                if (mouse_x >= FB.w) mouse_x = FB.w - 1;
                if (mouse_y >= FB.h) mouse_y = FB.h - 1;
                if (pk[0] & 0x01) {
                    if (!mouse_down) mouse_click = 1;
                    mouse_down = 1;
                } else {
                    mouse_down = 0;
                }
                if (got == 4 && pk[3]) g_wheel += (pk[3] > 0) ? -1 : 1;
                need_redraw = 1;
            }
        } else if (kind[i] == 1) {
            struct input_event ev[32];
            ssize_t got = read(kbd_fds[idx[i]], ev, sizeof(ev));
            if (got <= 0) continue;
            int cnt = (int)(got / (ssize_t)sizeof(struct input_event));
            for (int k = 0; k < cnt; k++)
                if (ev[k].type == EV_KEY) handle_keycode(ev[k].code, ev[k].value);
        } else {
            char buf[32];
            ssize_t got = read(tty_fd, buf, sizeof(buf));
            for (ssize_t k = 0; k < got; k++)
                if (buf[k] == 27) quit_requested = 1;
        }
    }
}


/* ------------------------------------------------------------------ */
/* system data                                                         */
/* ------------------------------------------------------------------ */

static long read_small(const char *path, char *buf, long cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    long n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = 0;
    return n;
}

struct stats_t {
    int cpu_pct, mem_pct;
    double mem_used_mb, mem_total_mb;
    double disk_used_mb, disk_total_mb;
    char uptime[32], kern[96], host[64], clock[16], date[24], load[40], cpu_model[56];
    int tasks;
};

static struct stats_t S;
static long prev_total, prev_idle;
static long cpu_total, cpu_idle;

static void read_cpu(void) {
    char buf[512];
    if (read_small("/proc/stat", buf, sizeof(buf)) < 0) return;
    long u = 0, n = 0, s = 0, i = 0, w = 0, ir = 0, si = 0;
    sscanf(buf, "cpu %ld %ld %ld %ld %ld %ld %ld", &u, &n, &s, &i, &w, &ir, &si);
    cpu_total = u + n + s + i + w + ir + si;
    cpu_idle = i + w;
}

static void update_stats(void) {
    char buf[8192];

    read_cpu();
    if (prev_total && cpu_total > prev_total) {
        long dt = cpu_total - prev_total, di = cpu_idle - prev_idle;
        S.cpu_pct = (int)((dt - di) * 100 / dt);
        if (S.cpu_pct < 0) S.cpu_pct = 0;
        if (S.cpu_pct > 100) S.cpu_pct = 100;
    }
    prev_total = cpu_total;
    prev_idle = cpu_idle;

    if (read_small("/proc/meminfo", buf, sizeof(buf)) > 0) {
        long total = 0, avail = 0;
        char *p = strstr(buf, "MemTotal:");
        if (p) total = atol(p + 9);
        p = strstr(buf, "MemAvailable:");
        if (p) avail = atol(p + 13);
        S.mem_total_mb = total / 1024.0;
        S.mem_used_mb = (total - avail) / 1024.0;
        S.mem_pct = total ? (int)((total - avail) * 100 / total) : 0;
    }

    if (read_small("/proc/uptime", buf, sizeof(buf)) > 0) {
        long s = (long)atof(buf);
        snprintf(S.uptime, sizeof(S.uptime), "%ldd %02ld:%02ld:%02ld", s / 86400, (s % 86400) / 3600,
                 (s % 3600) / 60, s % 60);
    }

    if (read_small("/proc/sys/kernel/osrelease", buf, sizeof(buf)) > 0) {
        buf[strcspn(buf, "\n")] = 0;
        snprintf(S.kern, sizeof(S.kern), "%s", buf);
    }
    if (gethostname(S.host, sizeof(S.host)) != 0) snprintf(S.host, sizeof(S.host), "easyos");

    if (read_small("/proc/cpuinfo", buf, sizeof(buf)) > 0) {
        char *m = strstr(buf, "model name");
        if (m) {
            m = strchr(m, ':');
            if (m) {
                m++;
                while (*m == ' ') m++;
                int i = 0;
                while (m[i] && m[i] != '\n' && i < (int)sizeof(S.cpu_model) - 1) {
                    S.cpu_model[i] = m[i];
                    i++;
                }
                S.cpu_model[i] = 0;
                /* trim trailing blanks */
                while (i > 0 && S.cpu_model[i - 1] == ' ') S.cpu_model[--i] = 0;
            }
        }
    }
    if (!S.cpu_model[0]) snprintf(S.cpu_model, sizeof(S.cpu_model), "unknown cpu");

    struct statfs sf;
    if (statfs("/", &sf) == 0) {
        S.disk_total_mb = (double)sf.f_blocks * (double)sf.f_bsize / 1048576.0;
        S.disk_used_mb = S.disk_total_mb - (double)sf.f_bavail * (double)sf.f_bsize / 1048576.0;
    }

    if (read_small("/proc/loadavg", buf, sizeof(buf)) > 0) {
        double a = 0, b = 0, c = 0;
        sscanf(buf, "%lf %lf %lf", &a, &b, &c);
        snprintf(S.load, sizeof(S.load), "%.2f %.2f %.2f", a, b, c);
        S.tasks = 0;
        char *slash = strchr(buf, '/');
        if (slash) S.tasks = atoi(slash + 1);
    }

    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    snprintf(S.clock, sizeof(S.clock), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    static const char *wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *mo[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    snprintf(S.date, sizeof(S.date), "%s %s %02d", wd[tm.tm_wday], mo[tm.tm_mon], tm.tm_mday);
}

/* ------------------------------------------------------------------ */
/* windows                                                             */
/* ------------------------------------------------------------------ */

enum { APP_SYSTEM = 0, APP_FILES, APP_ABOUT, APP_COUNT };

static const char *app_title[APP_COUNT] = {"System", "Files", "About"};

typedef struct {
    int open, x, y, w, h, z, scroll;
} win_t;

static win_t wins[APP_COUNT];
static int focus = -1, dragging = -1, drag_dx, drag_dy;

#define TOPBAR_H 32
#define DOCK_W 58
#define TITLE_H 26
#define PAD 16
#define ROW_H 20

struct fent {
    char name[44];
    int isdir;
};
static struct fent filelist[128];
static int filecount, file_sel;

static void load_files(void) {
    filecount = 0;
    DIR *d = opendir("/");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && filecount < 128) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        snprintf(filelist[filecount].name, sizeof(filelist[filecount].name), "%s", de->d_name);
        filelist[filecount].isdir = (de->d_type == DT_DIR);
        filecount++;
    }
    closedir(d);
}

static void open_app(int app) {
    win_t *w = &wins[app];
    if (!w->open) {
        static const int sz[APP_COUNT][2] = {{540, 400}, {430, 360}, {520, 300}};
        w->open = 1;
        w->w = sz[app][0];
        w->h = sz[app][1];
        w->x = DOCK_W + 36 + app * 46;
        w->y = TOPBAR_H + 34 + app * 26;
        if (w->x + w->w > FB.w - 16) w->x = FB.w - w->w - 16;
        if (w->y + w->h > FB.h - 16) w->y = FB.h - w->h - 16;
        w->z = ++focus;
        focus = app;
        if (app == APP_FILES) load_files();
        klog("easyde: opened %s %dx%d\n", app_title[app], w->w, w->h);
    } else {
        w->z = ++focus;
        focus = app;
    }
    need_redraw = 1;
}

static int files_row_y(const win_t *w, int i) {
    return w->y + TITLE_H + 12 + 30 + i * ROW_H;
}

static int files_rows(const win_t *w) {
    int rows = (w->h - TITLE_H - 12 - PAD - 30 - 24) / ROW_H;
    return rows > 0 ? rows : 1;
}

/* ------------------------------------------------------------------ */
/* desktop chrome                                                      */
/* ------------------------------------------------------------------ */


/* ------------------------------------------------------------------ */
/* boot splash - drawn here so there is no VT handover race            */
/* ------------------------------------------------------------------ */

static void draw_wallpaper(void);

struct art {
    int w, h;
    unsigned char *data; /* 768-byte palette, then w*h indices */
};

static int art_load(struct art *a, const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    unsigned char *buf = malloc(4 << 20);
    if (!buf) {
        close(fd);
        return 0;
    }
    ssize_t got = read(fd, buf, 4 << 20);
    close(fd);
    if (got < 12 || memcmp(buf, "ESPL", 4) != 0) {
        free(buf);
        return 0;
    }
    a->w = buf[4] | (buf[5] << 8);
    a->h = buf[6] | (buf[7] << 8);
    if (a->w <= 0 || a->h <= 0 || (size_t)got < 8 + 768 + (size_t)a->w * a->h) {
        free(buf);
        return 0;
    }
    a->data = buf;
    return 1;
}

static void art_blit(const struct art *a) {
    const unsigned char *pal = a->data + 8;
    const unsigned char *idx = a->data + 8 + 768;
    for (int y = 0; y < FB.h; y++) {
        int sy = (int)((long)y * a->h / FB.h);
        const unsigned char *row = idx + (size_t)sy * a->w;
        uint32_t *out = FB.buf + (size_t)y * FB.w;
        for (int x = 0; x < FB.w; x++) {
            int sx = (int)((long)x * a->w / FB.w);
            const unsigned char *c = pal + row[sx] * 3;
            out[x] = rgb(c[0], c[1], c[2]);
        }
    }
}

static double splash_seconds(void) {
    char buf[1024];
    if (read_small("/proc/cmdline", buf, sizeof(buf)) <= 0) return 2.5;
    char *p = strstr(buf, "easyos.splash=");
    if (!p) return 2.5; /* long enough that a human watching a slow boot sees it */
    double v = atof(p + 14);
    if (v <= 0) return 0;
    return v > 20 ? 20 : v;
}

static void logo_fade(int cx, int cy, int cell, int alpha) {
    static const char *rows[] = {"####  ##   ### #   #  ##   ###", "#    #  # #    #   # #  # #   ",
                                 "###  ####  ##   # #  #  #  ## ", "#    #  #    #   #   #  #    #",
                                 "#### #  # ###    #    ##   ### "};
    int w = 30 * cell, h = 5 * cell;
    int ox = cx - w / 2, oy = cy - h / 2;
    for (int r = 0; r < 5; r++)
        for (int i = 0; rows[r][i]; i++)
            if (rows[r][i] == '#')
                for (int dy = 0; dy < cell - 1; dy++)
                    for (int dx = 0; dx < cell - 1; dx++)
                        blend(ox + i * cell + dx, oy + r * cell + dy, C_ACCENT, alpha);
}

static void splash_phase(void) {
    double seconds = splash_seconds();
    if (seconds <= 0) return;

    struct art a;
    int have_art = art_load(&a, "/usr/share/easyos/splash.bin");
    if (have_art)
        art_blit(&a);
    else
        draw_wallpaper();

    int cell = FB.w / 32;
    if (cell < 6) cell = 6;
    if (cell > 16) cell = 16;
    int base_y = FB.h * 44 / 100;

    logo_fade(FB.w / 2, base_y - 30, cell, 255);

    const char *ver = "easyOS 0.1";
    text(FB.w / 2 - text_w(ver) / 2, base_y + 44, 0xa8bccd, ver);
    const char *hint = "starting easyDE";
    text(FB.w / 2 - text_w(hint) / 2, base_y + 104, 0x5c7085, hint);

    int bw = FB.w / 4, bx = FB.w / 2 - bw / 2, by = base_y + 84;
    fill_rect(bx - 1, by - 1, bw + 2, 5, 0x1a2734);
    fill_rect(bx, by, bw, 3, 0x2c4257);
    flip();

    /* repaint only the bar: a full-screen blit per frame is far too slow
       when the framebuffer is 1280x800 and the CPU is emulated */
    int frames = (int)(seconds * 15);
    for (int f = 0; f <= frames; f++) {
        int filled = bw * f / (frames ? frames : 1);
        if (filled > 0) fill_rect(bx, by, filled, 3, C_ACCENT);
        flip();
        usleep(1000000 / 15);
    }

    if (have_art) free(a.data);
}

static void draw_wallpaper(void) {
    for (int y = 0; y < FB.h; y++) {
        int a = y * 255 / FB.h;
        int r = (0x08 * (255 - a) + 0x14 * a) / 255;
        int g = (0x10 * (255 - a) + 0x26 * a) / 255;
        int b = (0x1c * (255 - a) + 0x38 * a) / 255;
        fill_rect(0, y, FB.w, 1, rgb(r, g, b));
    }

    uint32_t dot = 0x22344a;
    for (int y = TOPBAR_H + 22; y < FB.h - 14; y += 30)
        for (int x = DOCK_W + 26; x < FB.w - 18; x += 30) px(x, y, dot);

    /* soft accent glow bottom right */
    int gw = 420, gh = 240;
    for (int i = 0; i < gh; i++) {
        int alpha = 18 * (gh - i) / gh;
        for (int j = 0; j < gw; j++) {
            int fade = alpha * (gw - j) / gw;
            if (fade > 2) blend(FB.w - gw + j, FB.h - gh + i, C_ACCENT, fade / 6);
        }
    }
}

static void draw_topbar(void) {
    fill_rect(0, 0, FB.w, TOPBAR_H, C_PANEL);
    fill_rect(0, TOPBAR_H - 1, FB.w, 1, C_PANEL_BORDER);

    int tx = DOCK_W + 12;
    text(tx, 8, C_ACCENT, "easyOS");
    tx += text_w("easyOS") + 14;
    char who[96];
    snprintf(who, sizeof(who), "root@%s", S.host);
    text(tx, 8, C_PANEL_TEXT, who);
    int left_end = tx + text_w(who);

    char buf[64];
    int edge = FB.w - 14;

    snprintf(buf, sizeof(buf), "%s", S.clock);
    edge -= text_w(buf);
    text(edge, 8, C_PANEL_BRIGHT, buf);
    edge -= 18;

    snprintf(buf, sizeof(buf), "%s", S.date);
    edge -= text_w(buf);
    text(edge, 8, C_PANEL_TEXT, buf);
    edge -= 26;

    snprintf(buf, sizeof(buf), "mem %d%%", S.mem_pct);
    edge -= text_w(buf);
    text(edge, 8, S.mem_pct > 85 ? C_WARN : C_PANEL_TEXT, buf);
    edge -= 18;

    snprintf(buf, sizeof(buf), "cpu %d%%", S.cpu_pct);
    edge -= text_w(buf);
    text(edge, 8, S.cpu_pct > 80 ? C_WARN : C_PANEL_TEXT, buf);
    edge -= 26;

    if (focus >= 0 && wins[focus].open) {
        const char *title = app_title[focus];
        int tw = text_w(title);
        int cx = (left_end + edge) / 2 - tw / 2;
        if (cx > left_end + 20 && cx + tw < edge - 20) text(cx, 8, C_PANEL_BRIGHT, title);
    }
}

static void dock_icon(int app, int x, int y, int s, int active, int hover) {
    uint32_t bg = active ? C_ACCENT : C_DOCK_IDLE;
    if (hover) bg = active ? 0x63e6f4 : 0x20405c;

    round_rect(x, y, s, s, 10, bg);
    round_frame(x, y, s, s, 10, active ? 0x63e6f4 : C_DOCK_BORDER);

    uint32_t fg = active ? 0x06161f : 0x9fb6cc;
    int cx = x + s / 2, cy = y + s / 2;

    if (app == APP_SYSTEM) {
        fill_rect(cx - 9, cy + 2, 4, 7, fg);
        fill_rect(cx - 2, cy - 3, 4, 12, fg);
        fill_rect(cx + 5, cy - 7, 4, 16, fg);
    } else if (app == APP_FILES) {
        fill_rect(cx - 9, cy - 7, 7, 2, fg);
        fill_rect(cx - 9, cy - 6, 18, 12, fg);
        fill_rect(cx - 7, cy - 3, 14, 7, active ? C_ACCENT : 0x0e1b28);
        fill_rect(cx - 7, cy - 4, 14, 1, active ? C_ACCENT : 0x0e1b28);
    } else {
        circle(cx, cy, 9, fg, 0);
        fill_rect(cx - 1, cy - 5, 2, 2, fg);
        fill_rect(cx - 1, cy - 2, 2, 7, fg);
    }
}

static void draw_dock(void) {
    fill_rect(0, TOPBAR_H, DOCK_W, FB.h - TOPBAR_H, C_PANEL);
    fill_rect(DOCK_W - 1, TOPBAR_H, 1, FB.h - TOPBAR_H, C_PANEL_BORDER);

    int s = 40, x = 9, y = TOPBAR_H + 14;
    for (int i = 0; i < APP_COUNT; i++) {
        int active = wins[i].open && focus == i;
        int hover = mouse_x >= x && mouse_x < x + s && mouse_y >= y && mouse_y < y + s;
        dock_icon(i, x, y, s, active, hover);
        if (wins[i].open) fill_rect(x + s / 2 - 3, y + s + 4, 6, 2, active ? C_ACCENT : 0x3a5573);
        y += s + 14;
    }

    int ky = FB.h - 46;
    round_rect(x, ky, s, 32, 8, C_DOCK_IDLE);
    round_frame(x, ky, s, 32, 8, C_DOCK_BORDER);
    text(x + 11, ky + 8, C_PANEL_TEXT, "F2");
}

/* ------------------------------------------------------------------ */
/* app bodies                                                          */
/* ------------------------------------------------------------------ */

static void kv(int x, int y, int labelw, const char *k, const char *v, uint32_t vc) {
    text(x, y, C_MUTED, k);
    text_clip(x + labelw, y, FB.w - (x + labelw) - 20, vc, v);
}

static void draw_app_system(int x, int y, int w, int h) {
    char buf[192];
    int bottom = y + h;

    text(x, y, C_TEXT, "easyOS 0.1");
    text(x + 104, y, C_MUTED, "a Linux you can read end to end");
    fill_rect(x, y + 22, w, 1, C_DIVIDER);

    int ry = y + 36;
    kv(x, ry, 76, "host", S.host, C_TEXT);
    ry += 20;
    snprintf(buf, sizeof(buf), "%s  (x86_64)", S.kern);
    kv(x, ry, 76, "kernel", buf, C_TEXT);
    ry += 20;
    kv(x, ry, 76, "cpu", S.cpu_model, C_TEXT);
    ry += 20;
    kv(x, ry, 76, "uptime", S.uptime, C_TEXT);
    ry += 20;
    snprintf(buf, sizeof(buf), "%d tasks   load %s", S.tasks, S.load);
    kv(x, ry, 76, "running", buf, C_TEXT);

    ry += 26;
    fill_rect(x, ry, w, 1, C_DIVIDER);
    ry += 18;

    int bw = w - 76 - 110;
    if (bw < 60) bw = 60;
    text(x, ry, C_MUTED, "cpu");
    fill_rect(x + 76, ry + 3, bw, 9, 0xdde5ee);
    if (S.cpu_pct > 0) fill_rect(x + 76, ry + 3, bw * S.cpu_pct / 100, 9, S.cpu_pct > 80 ? C_WARN : C_OK);
    snprintf(buf, sizeof(buf), "%d%%", S.cpu_pct);
    text(x + 76 + bw + 12, ry, C_TEXT, buf);

    ry += 26;
    text(x, ry, C_MUTED, "memory");
    fill_rect(x + 76, ry + 3, bw, 9, 0xdde5ee);
    fill_rect(x + 76, ry + 3, bw * S.mem_pct / 100, 9, S.mem_pct > 85 ? C_WARN : C_OK);
    snprintf(buf, sizeof(buf), "%d%%", S.mem_pct);
    text(x + 76 + bw + 12, ry, C_TEXT, buf);

    ry += 20;
    snprintf(buf, sizeof(buf), "%.0f MiB of %.0f MiB in use", S.mem_used_mb, S.mem_total_mb);
    text(x + 76, ry, C_MUTED, buf);

    ry += 26;
    text(x, ry, C_MUTED, "disk /");
    int dpct = S.disk_total_mb > 0 ? (int)(S.disk_used_mb * 100 / S.disk_total_mb) : 0;
    fill_rect(x + 76, ry + 3, bw, 9, 0xdde5ee);
    if (dpct > 0) fill_rect(x + 76, ry + 3, bw * dpct / 100, 9, C_OK);
    snprintf(buf, sizeof(buf), "%d%%", dpct);
    text(x + 76 + bw + 12, ry, C_TEXT, buf);
    ry += 20;
    snprintf(buf, sizeof(buf), "%.0f MiB of %.0f MiB (initramfs, RAM backed)", S.disk_used_mb,
             S.disk_total_mb);
    text(x + 76, ry, C_MUTED, buf);

    fill_rect(x, bottom - 22, w, 1, C_DIVIDER);
    text(x, bottom - 16, C_MUTED, "GNU coreutils + bash  |  X11, no systemd");
}

static void draw_app_files(int x, int y, int w, int h) {
    char buf[128];
    int bottom = y + h;

    text(x, y, C_TEXT, "/");
    text(x + 20, y, C_MUTED, "root filesystem - initramfs, in RAM");
    fill_rect(x, y + 22, w, 1, C_DIVIDER);

    int rows = (h - 30 - 24) / ROW_H;
    if (rows < 1) rows = 1;
    win_t *fw = &wins[APP_FILES];
    for (int i = 0; i < rows && fw->scroll + i < filecount; i++) {
        int idx = fw->scroll + i;
        int ry = y + 30 + i * ROW_H;
        int sel = (idx == file_sel);
        if (sel) round_rect(x - 6, ry - 3, w + 12, ROW_H - 2, 4, 0xd9e6f3);
        if (filelist[idx].isdir) {
            fill_rect(x, ry + 3, 11, 4, 0x2f7fa0);
            fill_rect(x, ry + 6, 13, 8, 0x4a9dc0);
        } else {
            fill_rect(x + 1, ry + 3, 9, 11, 0xa9b7c8);
            fill_rect(x + 10, ry + 3, 2, 3, C_WIN_BG);
        }
        text(x + 22, ry, sel ? 0x14202c : (filelist[idx].isdir ? 0x1c5f86 : C_TEXT),
             filelist[idx].name);
        if (filelist[idx].isdir) text(x + w - 40, ry, C_MUTED, "<dir>");
    }

    fill_rect(x, bottom - 22, w, 1, C_DIVIDER);
    snprintf(buf, sizeof(buf), "%d entries   F2 for a real shell", filecount);
    text(x, bottom - 16, C_MUTED, buf);
}

static void draw_logo(int x, int y, int cell, uint32_t c) {
    /* 5x5 block letters spelling easyOS, drawn as solid squares */
    static const char *rows[] = {"####  ##   ### #   #  ##   ###", "#    #  # #    #   # #  # #   ",
                                 "###  ####  ##   # #  #  #  ## ", "#    #  #    #   #   #  #    #",
                                 "#### #  # ###    #    ##   ### "};
    int block = cell - 1;
    for (int r = 0; r < 5; r++)
        for (int i = 0; rows[r][i]; i++)
            if (rows[r][i] == '#') fill_rect(x + i * cell, y + r * cell, block, block, c);
}

static void draw_app_about(int x, int y, int w, int h) {
    (void)h;
    (void)w;
    draw_logo(x, y, 9, C_ACCENT);

    int ty = y + 62;
    text(x, ty, C_TEXT, "A very small GNU/Linux, assembled by hand.");
    ty += 24;
    text(x, ty, C_MUTED, "kernel     stock linux 6.18 (x86_64)");
    ty += 18;
    text(x, ty, C_MUTED, "userland   GNU coreutils, bash, sed, gawk");
    ty += 18;
    text(x, ty, C_MUTED, "init       /init, one POSIX shell script");
    ty += 18;
    text(x, ty, C_MUTED, "gui        C + X11 (fbdev fallback)");
    ty += 18;
    text(x, ty, C_MUTED, "rootfs     initramfs, 23 MiB, lives in RAM");
}

/* ------------------------------------------------------------------ */
/* window composition                                                  */
/* ------------------------------------------------------------------ */

static void draw_window(int app) {
    win_t *win = &wins[app];
    if (!win->open) return;
    int active = (focus == app);

    /* soft drop shadow: a couple of translucent bands, bottom-right only */
    for (int i = 5; i >= 1; i--) {
        int a = 90 - i * 14;
        for (int j = 0; j < win->h; j++) {
            blend(win->x + win->w - 1 + i, win->y + j + i, 0x000000, a);
            blend(win->x + win->w - 1 + i + 1, win->y + j + i + 1, 0x000000, a / 2);
        }
        for (int j = 0; j < win->w; j++) {
            blend(win->x + j + i, win->y + win->h - 1 + i, 0x000000, a);
            blend(win->x + j + i + 1, win->y + win->h - 1 + i + 1, 0x000000, a / 2);
        }
    }

    fill_rect(win->x, win->y, win->w, win->h, C_WIN_BG);
    frame_rect(win->x, win->y, win->w, win->h, C_WIN_BORDER);

    fill_rect(win->x + 1, win->y + 1, win->w - 2, TITLE_H - 1, active ? C_TITLE_ACTIVE : C_TITLE_IDLE);
    uint32_t tc = active ? 0xf2f8ff : C_TEXT;
    text(win->x + 12, win->y + 5, tc, app_title[app]);
    if (active) fill_rect(win->x + 1, win->y + TITLE_H, win->w - 2, 1, 0x142a40);

    int bx = win->x + win->w - 24, by = win->y + 6;
    int hover = mouse_x >= bx - 3 && mouse_x < bx + 15 && mouse_y >= by - 3 && mouse_y < by + 15;
    if (hover) round_rect(bx - 4, by - 4, 20, 20, 5, C_CRIT);
    uint32_t xc = hover ? 0xffffff : tc;
    for (int i = 0; i < 8; i++) {
        px(bx + i, by + 2 + i, xc);
        px(bx + 7 - i, by + 2 + i, xc);
    }

    int cx = win->x + PAD, cy = win->y + TITLE_H + 12;
    int cw = win->w - PAD * 2, ch = win->h - TITLE_H - 12 - PAD;
    if (app == APP_SYSTEM)
        draw_app_system(cx, cy, cw, ch);
    else if (app == APP_FILES)
        draw_app_files(cx, cy, cw, ch);
    else
        draw_app_about(cx, cy, cw, ch);
}

static void draw_cursor(void) {
    static const char *arrow[] = {"X        ", "XX       ", "X.X      ", "X..X     ", "X...X    ",
                                  "X....X   ", "X.....X  ", "X......X ", "X.......X", "X....XXXX",
                                  "X.X..X   ", "X..X.X   ", "X.X  X   ", "XX    X  ", "X      X ",
                                  NULL};
    for (int row = 0; arrow[row]; row++)
        for (int col = 0; arrow[row][col]; col++) {
            if (arrow[row][col] == 'X')
                px(mouse_x + col, mouse_y + row, 0xffffff);
            else if (arrow[row][col] == '.')
                px(mouse_x + col, mouse_y + row, 0x0a1017);
        }
}

/* the wallpaper is rendered once and cached: compose() runs on every
   interaction and a palette lookup per pixel is far too slow for that */
static uint32_t *wp_buf;

static void wallpaper_prepare(void) {
    struct art a;
    if (!art_load(&a, "/usr/share/easyos/wallpaper.bin")) return;

    art_blit(&a);
    free(a.data);

    size_t n = (size_t)FB.w * FB.h;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = FB.buf[i];
        int r = (int)((c >> 16 & 255) * 88 / 100);
        int g = (int)((c >> 8 & 255) * 90 / 100);
        int b = (int)((c & 255) * 94 / 100);
        FB.buf[i] = rgb(r, g, b);
    }

    wp_buf = malloc(n * 4);
    if (wp_buf) memcpy(wp_buf, FB.buf, n * 4);
}

static void paint_wallpaper(void) {
    if (!wp_buf) {
        draw_wallpaper();
        return;
    }
    for (int y = 0; y < FB.h; y++)
        memcpy(FB.buf + (size_t)y * FB.w, wp_buf + (size_t)y * FB.w, (size_t)FB.w * 4);
}

static void compose(void) {
    paint_wallpaper();

    int order[APP_COUNT];
    for (int i = 0; i < APP_COUNT; i++) order[i] = i;
    for (int i = 1; i < APP_COUNT; i++)
        for (int j = i; j > 0 && wins[order[j]].z < wins[order[j - 1]].z; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    for (int i = 0; i < APP_COUNT; i++) draw_window(order[i]);

    draw_topbar();
    draw_dock();
    draw_cursor();
    flip();
}

/* ------------------------------------------------------------------ */
/* interaction                                                         */
/* ------------------------------------------------------------------ */

static int hit(int mx, int my, int x, int y, int w, int h) {
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

static void handle_click(void) {
    int mx = mouse_x, my = mouse_y;

    int dy = TOPBAR_H + 14;
    for (int i = 0; i < APP_COUNT; i++) {
        if (hit(mx, my, 9, dy, 40, 40)) {
            if (wins[i].open && focus == i) {
                wins[i].open = 0;
                focus = -1;
            } else {
                open_app(i);
            }
            need_redraw = 1;
            return;
        }
        dy += 54;
    }

    int top = -1;
    for (int i = 0; i < APP_COUNT; i++)
        if (wins[i].open && (top < 0 || wins[i].z > wins[top].z)) top = i;
    if (top < 0) return;

    win_t *w = &wins[top];
    if (!hit(mx, my, w->x, w->y, w->w, w->h)) return;

    w->z = ++focus;
    focus = top;
    need_redraw = 1;

    if (hit(mx, my, w->x + w->w - 30, w->y + 3, 26, 22)) {
        w->open = 0;
        focus = -1;
        return;
    }
    if (my < w->y + TITLE_H) {
        dragging = top;
        drag_dx = mx - w->x;
        drag_dy = my - w->y;
        return;
    }
    if (top == APP_FILES) {
        int rows = files_rows(w);
        for (int i = 0; i < rows; i++) {
            int idx = w->scroll + i;
            if (idx >= filecount) break;
            if (hit(mx, my, w->x + PAD - 6, files_row_y(w, i) - 3, w->w - PAD * 2 + 12, ROW_H)) {
                file_sel = idx;
                need_redraw = 1;
                return;
            }
        }
    }
}

static void update_drag(void) {
    if (dragging < 0) return;
    win_t *w = &wins[dragging];
    w->x = mouse_x - drag_dx;
    w->y = mouse_y - drag_dy;
    if (w->y < TOPBAR_H) w->y = TOPBAR_H;
    if (w->x < DOCK_W) w->x = DOCK_W;
    if (w->x + w->w > FB.w) w->x = FB.w - w->w;
    if (w->y + w->h > FB.h) w->y = FB.h - w->h;
    need_redraw = 1;
}

/* ------------------------------------------------------------------ */

int main(void) {
    klog("easyde: start\n");
    if (!init_fb()) {
        klog("easyde: no framebuffer\n");
        fprintf(stderr, "easyDE: no framebuffer available\n");
        return 2;
    }

    int vt = open("/dev/tty0", O_RDWR);
    if (vt < 0) vt = STDIN_FILENO;
    ioctl(vt, KDSETMODE, KD_GRAPHICS);

    scan_input(1);
    klog("easyde: input ptr=%d abs=%d mice=%d kbd=%d\n", ptr_fd, ptr_abs, mice_fd, kbd_n);

    read_cpu();
    prev_total = cpu_total;
    prev_idle = cpu_idle;
    update_stats();

    splash_phase();
    wallpaper_prepare();

    open_app(APP_SYSTEM);

    struct timespec last, scan_at;
    clock_gettime(CLOCK_MONOTONIC, &last);
    scan_at = last;
    int scans = 0;

    while (!quit_requested) {
        poll_input();

        if (mouse_click) {
            mouse_click = 0;
            handle_click();
        }
        if (mouse_down)
            update_drag();
        else
            dragging = -1;

        if (g_wheel && wins[APP_FILES].open) {
            win_t *fw = &wins[APP_FILES];
            int rows = files_rows(fw);
            fw->scroll += g_wheel * 2;
            if (fw->scroll < 0) fw->scroll = 0;
            int maxscroll = filecount - rows;
            if (maxscroll < 0) maxscroll = 0;
            if (fw->scroll > maxscroll) fw->scroll = maxscroll;
            need_redraw = 1;
        }
        g_wheel = 0;

        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long ms = (now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000;
        if (ms >= 500) {
            update_stats();
            last = now;
            need_redraw = 1;
        }

        /* late USB enumeration: keep looking for a tablet / keyboard */
        if (scans < 12 && (now.tv_sec - scan_at.tv_sec) >= 1) {
            scan_at = now;
            scans++;
            int had_ptr = ptr_fd, had_kbd = kbd_n;
            scan_input(0);
            if (ptr_fd != had_ptr || kbd_n != had_kbd) {
                klog("easyde: rescan ptr=%d abs=%d kbd=%d\n", ptr_fd, ptr_abs, kbd_n);
                need_redraw = 1;
            }
        }

        if (need_redraw) {
            compose();
            need_redraw = 0;
        }
    }

    ioctl(vt, KDSETMODE, KD_TEXT);
    return 0;
}
