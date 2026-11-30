/*
 * easyboot - the boot splash, as an X client.
 *
 * The splash used to live inside easyDE, which is no longer the default
 * session, so it never appeared. Drawing it here - right after the X server
 * comes up, before the window manager - means it works the same way whatever
 * session runs afterwards.
 *
 * Reads the pre-baked 256-colour blob (scripts/mksplash.py), shows it with a
 * progress bar, exits.  argc[1] = seconds to stay up (default 2.2).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include "font8x16.h"

#define SPLASH_PATH "/usr/share/easyos/splash.bin"

static Display *dpy;
static Window win;
static GC gc;
static XImage *img;

static int W, H;
static uint32_t *buf;

static int art_w, art_h;
static unsigned char *art; /* 768-byte palette, then indices */

static uint32_t rgb(int r, int g, int b) { return (uint32_t)((r << 16) | (g << 8) | b); }

static void px(int x, int y, uint32_t c) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    buf[(size_t)y * W + x] = c;
}

static void fill(int x, int y, int w, int h, uint32_t c) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) px(x + i, y + j, c);
}

static void text(int x, int y, uint32_t c, const char *s) {
    for (; *s; s++, x += 8) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) continue;
        const unsigned char *g = font8x16[ch - 32];
        for (int row = 0; row < 16; row++)
            for (int col = 0; col < 8; col++)
                if (g[row] & (0x80 >> col)) px(x + col, y + row, c);
    }
}

static int text_w(const char *s) { return (int)strlen(s) * 8; }

static int load_art(void) {
    FILE *f = fopen(SPLASH_PATH, "rb");
    if (!f) return 0;
    unsigned char head[8];
    if (fread(head, 1, 8, f) != 8 || memcmp(head, "ESPL", 4) != 0) {
        fclose(f);
        return 0;
    }
    art_w = head[4] | (head[5] << 8);
    art_h = head[6] | (head[7] << 8);
    size_t n = (size_t)art_w * art_h;
    art = malloc(768 + n);
    if (!art || fread(art, 1, 768 + n, f) != 768 + n) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

static void blit_art(void) {
    const unsigned char *pal = art;
    const unsigned char *idx = art + 768;
    for (int y = 0; y < H; y++) {
        int sy = (int)((long)y * art_h / H);
        const unsigned char *row = idx + (size_t)sy * art_w;
        uint32_t *out = buf + (size_t)y * W;
        for (int x = 0; x < W; x++) {
            const unsigned char *c = pal + row[(int)((long)x * art_w / W)] * 3;
            out[x] = rgb(c[0], c[1], c[2]);
        }
    }
}

static void gradient(void) {
    for (int y = 0; y < H; y++) {
        int f = y * 255 / H;
        int r = (0x08 * (255 - f) + 0x14 * f) / 255;
        int g = (0x10 * (255 - f) + 0x26 * f) / 255;
        int b = (0x1c * (255 - f) + 0x38 * f) / 255;
        fill(0, y, W, 1, rgb(r, g, b));
    }
}

static void logo(int cx, int cy, int cell) {
    static const char *rows[] = {"####  ##   ### #   #  ##   ###", "#    #  # #    #   # #  # #   ",
                                 "###  ####  ##   # #  #  #  ## ", "#    #  #    #   #   #  #    #",
                                 "#### #  # ###    #    ##   ### "};
    int w = 30 * cell, h = 5 * cell;
    int ox = cx - w / 2, oy = cy - h / 2;
    for (int r = 0; r < 5; r++)
        for (int i = 0; rows[r][i]; i++)
            if (rows[r][i] == '#')
                fill(ox + i * cell, oy + r * cell, cell - 1, cell - 1, rgb(0x36, 0xd3, 0xe3));
}

static void flip(void) {
    XPutImage(dpy, win, gc, img, 0, 0, 0, 0, (unsigned)W, (unsigned)H);
    XFlush(dpy);
}

/* Draw a single frame straight to /dev/fb0.  Used before X exists, so the
   first seconds of boot are not a black screen. */
static int fb_frame(void) {
    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) return 0;

    struct fb_fix_screeninfo fi;
    struct fb_var_screeninfo vi;
    if (ioctl(fd, FBIOGET_FSCREENINFO, &fi) != 0 || ioctl(fd, FBIOGET_VSCREENINFO, &vi) != 0) {
        close(fd);
        return 0;
    }
    W = (int)vi.xres;
    H = (int)vi.yres;
    int bpp = (int)vi.bits_per_pixel;
    if (bpp != 32 && bpp != 16) {
        close(fd);
        return 0;
    }

    buf = calloc((size_t)W * H, 4);
    if (!buf) {
        close(fd);
        return 0;
    }

    int have_art = load_art();
    if (have_art)
        blit_art();
    else
        gradient();

    int cell = W / 32;
    if (cell < 6) cell = 6;
    if (cell > 16) cell = 16;
    int base_y = H * 44 / 100;
    logo(W / 2, base_y - 30, cell);
    const char *ver = "easyOS 0.1";
    text(W / 2 - text_w(ver) / 2, base_y + 44, 0xa8bccd, ver);
    const char *hint = "starting the desktop";
    text(W / 2 - text_w(hint) / 2, base_y + 104, 0x5c7085, hint);

    int bw = W / 4, bx = W / 2 - bw / 2, by = base_y + 84;
    fill(bx - 1, by - 1, bw + 2, 5, 0x1a2734);
    fill(bx, by, bw, 3, 0x2c4257);
    fill(bx, by, bw / 3, 3, rgb(0x36, 0xd3, 0xe3));

    size_t len = fi.smem_len;
    unsigned char *mem = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return 0;
    }
    for (int y = 0; y < H; y++) {
        const uint32_t *src = buf + (size_t)y * W;
        if (bpp == 32) {
            uint32_t *dst = (uint32_t *)(mem + (size_t)y * fi.line_length);
            for (int x = 0; x < W; x++) dst[x] = src[x];
        } else {
            uint16_t *dst = (uint16_t *)(mem + (size_t)y * fi.line_length);
            for (int x = 0; x < W; x++) {
                uint32_t c = src[x];
                dst[x] = (uint16_t)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x001f));
            }
        }
    }
    munmap(mem, len);
    close(fd);
    return 1;
}

/* Draw a single frame straight to /dev/fb0.  Used before X exists, so the
   first seconds of boot are not a black screen. */
int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--fb") == 0) return fb_frame() ? 0 : 1;

    if (argc > 1 && strcmp(argv[1], "--fb") == 0) return fb_frame() ? 0 : 1;

    double seconds = 2.2;
    if (argc > 1) {
        double v = atof(argv[1]);
        if (v > 0) seconds = v > 15 ? 15 : v;
    }

    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "easyboot: no display\n");
        return 1;
    }
    int scr = DefaultScreen(dpy);
    W = DisplayWidth(dpy, scr);
    H = DisplayHeight(dpy, scr);

    buf = calloc((size_t)W * H, 4);
    if (!buf) return 1;

    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0, (unsigned)W, (unsigned)H, 0, 0, 0);
    XSetWindowAttributes at;
    at.override_redirect = True; /* no window manager involved */
    at.background_pixel = 0;
    XChangeWindowAttributes(dpy, win, CWOverrideRedirect | CWBackPixel, &at);
    XMapRaised(dpy, win);
    XSync(dpy, False);

    /* hide the server pointer: it has no business on a boot screen */
    char data = 0;
    Pixmap pm = XCreateBitmapFromData(dpy, win, &data, 1, 1);
    XColor black = {0};
    XDefineCursor(dpy, win, XCreatePixmapCursor(dpy, pm, pm, &black, &black, 0, 0));

    gc = XCreateGC(dpy, win, 0, NULL);
    img = XCreateImage(dpy, DefaultVisual(dpy, scr), (unsigned)DefaultDepth(dpy, scr), ZPixmap, 0,
                       (char *)buf, (unsigned)W, (unsigned)H, 32, 0);
    if (!img) return 1;

    int have_art = load_art();
    int cell = W / 32;
    if (cell < 6) cell = 6;
    if (cell > 16) cell = 16;
    int base_y = H * 44 / 100;
    int bw = W / 4, bx = W / 2 - bw / 2, by = base_y + 84;

    int frames = (int)(seconds * 15);
    for (int f = 0; f <= frames; f++) {
        if (have_art)
            blit_art();
        else
            gradient();

        logo(W / 2, base_y - 30, cell);
        const char *ver = "easyOS 0.1";
        text(W / 2 - text_w(ver) / 2, base_y + 44, 0xa8bccd, ver);
        const char *hint = "starting the desktop";
        text(W / 2 - text_w(hint) / 2, base_y + 104, 0x5c7085, hint);

        fill(bx - 1, by - 1, bw + 2, 5, 0x1a2734);
        fill(bx, by, bw, 3, 0x2c4257);
        int filled = bw * f / (frames ? frames : 1);
        if (filled > 0) fill(bx, by, filled, 3, rgb(0x36, 0xd3, 0xe3));

        flip();
        usleep(1000000 / 15);
    }

    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return 0;
}
