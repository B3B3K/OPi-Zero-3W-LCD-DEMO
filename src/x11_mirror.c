#define _GNU_SOURCE
#include "x11_mirror.h"
#include "config.h"
#include "font5x7.h"
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>

/* Headerless dynamic X11 / XShm / XTest loader so no libx11-dev is needed to compile */
typedef void Display;
typedef void Visual;
typedef unsigned long XID;
typedef XID Window;
typedef XID Drawable;
typedef unsigned long KeySym;
typedef unsigned char KeyCode;

typedef struct { unsigned long shmseg; int shmid; char *shmaddr; int readOnly; } XShmSegmentInfo;
typedef struct _XImage {
    int width, height, xoffset, format; char *data;
    int byte_order, bitmap_unit, bitmap_bit_order, bitmap_pad, depth, bytes_per_line, bits_per_pixel;
    unsigned long red_mask, green_mask, blue_mask; void *obdata;
    struct {
        void *create_image; int (*destroy_image)(struct _XImage *);
        unsigned long (*get_pixel)(struct _XImage *, int, int);
        int (*put_pixel)(struct _XImage *, int, int, unsigned long);
        void *sub_image; int (*add_pixel)(struct _XImage *, long);
    } f;
} XImage;

#define ZPixmap 2
#define XK_Tab       0xff09
#define XK_Control_L 0xffe3
#define XK_Alt_L     0xffe9
#define XK_c         0x0063
#define XK_v         0x0076

static int (*pXInitThreads)(void);
static Display *(*pXOpenDisplay)(const char *);
static int (*pXCloseDisplay)(Display *);
static int (*pXDefaultScreen)(Display *);
static Window (*pXRootWindow)(Display *, int);
static Visual *(*pXDefaultVisual)(Display *, int);
static int (*pXGetGeometry)(Display *, Drawable, Window *, int *, int *, unsigned int *, unsigned int *, unsigned int *, unsigned int *);
static int (*pXQueryPointer)(Display *, Window, Window *, Window *, int *, int *, int *, int *, unsigned int *);
static KeyCode (*pXKeysymToKeycode)(Display *, KeySym);
static XImage *(*pXGetImage)(Display *, Drawable, int, int, unsigned int, unsigned int, unsigned long, int);
static int (*pXFlush)(Display *);
static int (*pXSync)(Display *, int);
static void *(*pXSetErrorHandler)(int (*)(Display *, void *));
static XImage *(*pXShmCreateImage)(Display *, Visual *, unsigned int, int, char *, XShmSegmentInfo *, unsigned int, unsigned int);
static int (*pXShmAttach)(Display *, XShmSegmentInfo *);
static int (*pXShmDetach)(Display *, XShmSegmentInfo *);
static int (*pXShmGetImage)(Display *, Drawable, XImage *, int, int, unsigned long);
static int (*pXTestFakeRelativeMotionEvent)(Display *, int, int, unsigned long);
static int (*pXTestFakeButtonEvent)(Display *, unsigned int, int, unsigned long);
static int (*pXTestFakeKeyEvent)(Display *, unsigned int, int, unsigned long);

static volatile int g_x11_err = 0;
static int g_loaded = 0;

static Display *g_dpy_cap = NULL;
static Display *g_dpy_in = NULL;
static Window g_root_cap = 0;
static XImage *g_ximg = NULL;
static XShmSegmentInfo g_shminfo = {0, -1, NULL, 0};
static unsigned int g_cur_w = 0, g_cur_h = 0;
static int g_use_shm = 1;
static int g_x0_lut[LCD_W], g_x1_lut[LCD_W], g_y0_lut[LCD_H], g_y1_lut[LCD_H];

static int on_xerr(Display *d, void *ev) {
    (void)d;
    (void)ev;
    g_x11_err = 1;
    return 0;
}

int x11_mirror_init(void) {
    void *lx11  = dlopen("libX11.so.6",  RTLD_LAZY | RTLD_GLOBAL);
    void *lxext = dlopen("libXext.so.6", RTLD_LAZY | RTLD_GLOBAL);
    void *lxtst = dlopen("libXtst.so.6", RTLD_LAZY | RTLD_GLOBAL);
    if (!lx11 || !lxext || !lxtst) return -1;

    pXInitThreads = dlsym(lx11, "XInitThreads");
    pXOpenDisplay = dlsym(lx11, "XOpenDisplay");
    pXCloseDisplay = dlsym(lx11, "XCloseDisplay");
    pXDefaultScreen = dlsym(lx11, "XDefaultScreen");
    pXRootWindow = dlsym(lx11, "XRootWindow");
    pXDefaultVisual = dlsym(lx11, "XDefaultVisual");
    pXGetGeometry = dlsym(lx11, "XGetGeometry");
    pXQueryPointer = dlsym(lx11, "XQueryPointer");
    pXKeysymToKeycode = dlsym(lx11, "XKeysymToKeycode");
    pXGetImage = dlsym(lx11, "XGetImage");
    pXFlush = dlsym(lx11, "XFlush");
    pXSync = dlsym(lx11, "XSync");
    pXSetErrorHandler = dlsym(lx11, "XSetErrorHandler");

    pXShmCreateImage = dlsym(lxext, "XShmCreateImage");
    pXShmAttach = dlsym(lxext, "XShmAttach");
    pXShmDetach = dlsym(lxext, "XShmDetach");
    pXShmGetImage = dlsym(lxext, "XShmGetImage");

    pXTestFakeRelativeMotionEvent = dlsym(lxtst, "XTestFakeRelativeMotionEvent");
    pXTestFakeButtonEvent = dlsym(lxtst, "XTestFakeButtonEvent");
    pXTestFakeKeyEvent = dlsym(lxtst, "XTestFakeKeyEvent");

    if (!pXOpenDisplay || !pXShmGetImage || !pXTestFakeButtonEvent) return -1;
    if (pXInitThreads) pXInitThreads();
    if (pXSetErrorHandler) pXSetErrorHandler(on_xerr);
    g_loaded = 1;
    return 0;
}

static Display *ensure_input_dpy(void) {
    if (!g_loaded) return NULL;
    if (!g_dpy_in) g_dpy_in = pXOpenDisplay(NULL);
    return g_dpy_in;
}

void x11_input_move(int dx, int dy) {
    Display *d = ensure_input_dpy();
    if (!d) return;
    pXTestFakeRelativeMotionEvent(d, dx, dy, 0);
    pXFlush(d);
}

void x11_input_button(unsigned int btn, int down) {
    Display *d = ensure_input_dpy();
    if (!d) return;
    pXTestFakeButtonEvent(d, btn, down, 0);
    pXFlush(d);
}

void x11_input_click(unsigned int btn) {
    Display *d = ensure_input_dpy();
    if (!d) return;
    pXTestFakeButtonEvent(d, btn, 1, 0);
    pXTestFakeButtonEvent(d, btn, 0, 0);
    pXFlush(d);
}

static void send_combo(KeySym mod_sym, KeySym key_sym) {
    Display *d = ensure_input_dpy();
    if (!d) return;
    KeyCode mod = pXKeysymToKeycode(d, mod_sym);
    KeyCode key = pXKeysymToKeycode(d, key_sym);
    if (!mod || !key) return;
    pXTestFakeKeyEvent(d, mod, 1, 0);
    pXTestFakeKeyEvent(d, key, 1, 0);
    pXTestFakeKeyEvent(d, key, 0, 0);
    pXTestFakeKeyEvent(d, mod, 0, 0);
    pXFlush(d);
}

void x11_input_ctrl_c(void) { send_combo(XK_Control_L, XK_c); }
void x11_input_ctrl_v(void) { send_combo(XK_Control_L, XK_v); }

void x11_input_alt_tab_step(int *alt_held) {
    Display *d = ensure_input_dpy();
    if (!d) return;
    KeyCode alt_kc = pXKeysymToKeycode(d, XK_Alt_L);
    KeyCode tab_kc = pXKeysymToKeycode(d, XK_Tab);
    if (!alt_kc || !tab_kc) return;
    if (!(*alt_held)) {
        pXTestFakeKeyEvent(d, alt_kc, 1, 0);
        *alt_held = 1;
    }
    pXTestFakeKeyEvent(d, tab_kc, 1, 0);
    pXTestFakeKeyEvent(d, tab_kc, 0, 0);
    pXFlush(d);
}

void x11_input_alt_release(int *alt_held) {
    if (!(*alt_held)) return;
    Display *d = ensure_input_dpy();
    if (d) {
        KeyCode alt_kc = pXKeysymToKeycode(d, XK_Alt_L);
        if (alt_kc) {
            pXTestFakeKeyEvent(d, alt_kc, 0, 0);
            pXFlush(d);
        }
    }
    *alt_held = 0;
}

int x11_mirror_render(uint16_t *fb_out, int holding_left) {
    if (!g_loaded) return -1;
    if (!g_dpy_cap) {
        g_dpy_cap = pXOpenDisplay(NULL);
        if (!g_dpy_cap) return -1;
        int scr = pXDefaultScreen(g_dpy_cap);
        g_root_cap = pXRootWindow(g_dpy_cap, scr);
        g_cur_w = 0;
        g_cur_h = 0;
    }

    Window rret = 0;
    int gx = 0, gy = 0;
    unsigned int gw = 0, gh = 0, gbw = 0, gdepth = 0;
    if (!pXGetGeometry(g_dpy_cap, g_root_cap, &rret, &gx, &gy, &gw, &gh, &gbw, &gdepth) || gw == 0 || gh == 0) {
        return -1;
    }

    if (gw != g_cur_w || gh != g_cur_h || (g_use_shm && !g_ximg)) {
        if (g_ximg) {
            if (g_use_shm) pXShmDetach(g_dpy_cap, &g_shminfo);
            pXSync(g_dpy_cap, 0);
            if (g_ximg->f.destroy_image) {
                if (g_use_shm) g_ximg->data = NULL;
                g_ximg->f.destroy_image(g_ximg);
            }
            g_ximg = NULL;
        }
        if (g_shminfo.shmaddr && g_shminfo.shmaddr != (char *)-1) {
            shmdt(g_shminfo.shmaddr);
            g_shminfo.shmaddr = NULL;
        }
        if (g_use_shm) {
            int scr = pXDefaultScreen(g_dpy_cap);
            Visual *vis = pXDefaultVisual(g_dpy_cap, scr);
            g_ximg = pXShmCreateImage(g_dpy_cap, vis, gdepth, ZPixmap, NULL, &g_shminfo, gw, gh);
            if (g_ximg) {
                size_t shm_sz = (size_t)g_ximg->bytes_per_line * (size_t)g_ximg->height;
                /* 0666 allows non-root X server (e.g. Xtigervnc running as UID 1000) to attach segment */
                g_shminfo.shmid = shmget(IPC_PRIVATE, shm_sz, IPC_CREAT | 0666);
                if (g_shminfo.shmid >= 0) {
                    g_shminfo.shmaddr = (char *)shmat(g_shminfo.shmid, 0, 0);
                    g_ximg->data = g_shminfo.shmaddr;
                    g_shminfo.readOnly = 0;
                    g_x11_err = 0;
                    pXShmAttach(g_dpy_cap, &g_shminfo);
                    pXSync(g_dpy_cap, 0);
                    shmctl(g_shminfo.shmid, IPC_RMID, 0);
                    if (g_x11_err) {
                        g_use_shm = 0;
                        g_ximg->data = NULL;
                        if (g_ximg->f.destroy_image) g_ximg->f.destroy_image(g_ximg);
                        g_ximg = NULL;
                        shmdt(g_shminfo.shmaddr);
                        g_shminfo.shmaddr = NULL;
                    }
                } else {
                    g_use_shm = 0;
                }
            } else {
                g_use_shm = 0;
            }
        }
        g_cur_w = gw;
        g_cur_h = gh;
        for (int ox = 0; ox < LCD_W; ox++) {
            g_x0_lut[ox] = (ox * (int)g_cur_w) / LCD_W;
            g_x1_lut[ox] = ((ox + 1) * (int)g_cur_w) / LCD_W;
            if (g_x1_lut[ox] <= g_x0_lut[ox]) g_x1_lut[ox] = g_x0_lut[ox] + 1;
        }
        for (int oy = 0; oy < LCD_H; oy++) {
            g_y0_lut[oy] = (oy * (int)g_cur_h) / LCD_H;
            g_y1_lut[oy] = ((oy + 1) * (int)g_cur_h) / LCD_H;
            if (g_y1_lut[oy] <= g_y0_lut[oy]) g_y1_lut[oy] = g_y0_lut[oy] + 1;
        }
    }

    XImage *active = NULL;
    if (g_use_shm) {
        g_x11_err = 0;
        if (pXShmGetImage(g_dpy_cap, g_root_cap, g_ximg, 0, 0, ~0UL) && !g_x11_err) {
            active = g_ximg;
        } else {
            g_use_shm = 0;
            g_cur_w = 0;
            return -1;
        }
    } else if (pXGetImage) {
        active = pXGetImage(g_dpy_cap, g_root_cap, 0, 0, g_cur_w, g_cur_h, ~0UL, ZPixmap);
        if (!active) return -1;
    }

    const uint8_t *base = (const uint8_t *)active->data;
    int stride = active->bytes_per_line;
    for (int oy = 0; oy < LCD_H; oy++) {
        int sy0 = g_y0_lut[oy], sy1 = g_y1_lut[oy];
        int ystep = (sy1 - sy0 > 3) ? 2 : 1;
        uint16_t *dst_row = &fb_out[oy * LCD_W];
        for (int ox = 0; ox < LCD_W; ox++) {
            int sx0 = g_x0_lut[ox], sx1 = g_x1_lut[ox];
            int xstep = (sx1 - sx0 > 4) ? 2 : 1;
            uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int sy = sy0; sy < sy1; sy += ystep) {
                const uint32_t *row32 = (const uint32_t *)(base + sy * stride);
                for (int sx = sx0; sx < sx1; sx += xstep) {
                    uint32_t px = row32[sx];
                    sr += (px >> 16) & 0xFFU;
                    sg += (px >> 8)  & 0xFFU;
                    sb += px         & 0xFFU;
                    cnt++;
                }
            }
            dst_row[ox] = rgb565_be(sr / cnt, sg / cnt, sb / cnt);
        }
    }
    if (!g_use_shm && active->f.destroy_image) active->f.destroy_image(active);

    Window qroot = 0, qchild = 0;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned int qmask = 0;
    if (pXQueryPointer(g_dpy_cap, g_root_cap, &qroot, &qchild, &rx, &ry, &wx, &wy, &qmask)) {
        if (rx < 0) rx = 0;
        if (ry < 0) ry = 0;
        if (rx >= (int)g_cur_w) rx = (int)g_cur_w - 1;
        if (ry >= (int)g_cur_h) ry = (int)g_cur_h - 1;
        int cx = (rx * LCD_W) / (int)g_cur_w;
        int cy = (ry * LCD_H) / (int)g_cur_h;
        uint16_t fill_col = holding_left ? rgb565_be(255, 220, 0) : rgb565_be(255, 255, 255);
        uint16_t border_col = rgb565_be(0, 0, 0);
        for (int py = 0; py < 14; py++) {
            for (int px = 0; px < 10; px++) {
                uint8_t c = CURSOR_SPRITE[py][px];
                if (c) put_px(fb_out, cx + px, cy + py, (c == 1) ? border_col : fill_col);
            }
        }
    }
    return 0;
}

void x11_mirror_shutdown(void) {
    if (g_dpy_in)  { pXCloseDisplay(g_dpy_in);  g_dpy_in = NULL; }
    if (g_dpy_cap) { pXCloseDisplay(g_dpy_cap); g_dpy_cap = NULL; }
}
