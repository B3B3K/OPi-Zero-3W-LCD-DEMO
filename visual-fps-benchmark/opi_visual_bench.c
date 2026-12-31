// SPDX-License-Identifier: MIT
/*
 * opi_visual_bench.c - Hardware Visual FPS Benchmark Suite for Orange Pi Zero 3W (Allwinner A733)
 *
 * Interactive real-time visual benchmark & automated comparison suite testing:
 *   1. GPU             - PowerVR B-Series BXM-4-64 (OpenCL 3.0 GPU 3D Whitted Raytracer)
 *   2. CPU Single-Core - 1 ARM Thread (Identical 3D Whitted Raytracer for 1:1 comparison)
 *   3. CPU Multi-Core  - All 8 ARMv9 Cores (2x Cortex-A76 + 6x Cortex-A55 via OpenMP)
 *   4. NPU             - VeriSilicon VIPLite (/dev/vipcore) live animated YOLOv5 640x640 AI Vision
 *   5. RUN ALL         - Automated 4-stage visual benchmark pass + side-by-side FPS scoreboard
 *
 * Controls (HAT Mouse / Touch / Keyboard):
 *   - Click top tabs [GPU] [1-CORE] [8-CORE] [NPU] [RUN ALL] (or press 1..5 / Left / Right / Space)
 *   - Press 'F' (or click [FS]) to toggle fullscreen, 'Q' / Esc to quit.
 *   - CLI flags: --bench-all (auto-runs all 4 benchmarks visually, prints summary table, stays open)
 *                --auto-exit (combine with --bench-all to exit after printing summary table)
 */

#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XShm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <jpeglib.h>
#include <math.h>
#include <omp.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>
#include <unistd.h>

/* ---------------- Minimal LP64 OpenCL 1.2/3.0 Dynamic ABI ---------------- */
typedef int32_t  cl_int;
typedef uint32_t cl_uint;
typedef uint64_t cl_ulong;
typedef uint64_t cl_bitfield;
typedef cl_bitfield cl_device_type;
typedef cl_bitfield cl_mem_flags;
typedef cl_bitfield cl_command_queue_properties;
typedef uint32_t cl_device_info;
typedef uint32_t cl_program_build_info;
typedef uint32_t cl_bool;
typedef void *cl_platform_id;
typedef void *cl_device_id;
typedef void *cl_context;
typedef void *cl_command_queue;
typedef void *cl_program;
typedef void *cl_kernel;
typedef void *cl_mem;

#define CL_SUCCESS                    0
#define CL_TRUE                       1
#define CL_DEVICE_TYPE_GPU            (1ULL << 2)
#define CL_DEVICE_TYPE_ALL            0xFFFFFFFFULL
#define CL_DEVICE_NAME                0x102B
#define CL_DEVICE_MAX_COMPUTE_UNITS   0x1002
#define CL_MEM_WRITE_ONLY             (1ULL << 1)
#define CL_PROGRAM_BUILD_LOG          0x1183

typedef struct {
    void *handle;
    bool  ready;
    char  dev_name[128];
    cl_platform_id platform;
    cl_device_id   device;
    cl_context     ctx;
    cl_command_queue queue;
    cl_program     prog;
    cl_kernel      kern;
    cl_mem         out_buf;
    int            buf_w;
    int            buf_h;

    cl_int (*clGetPlatformIDs)(cl_uint, cl_platform_id *, cl_uint *);
    cl_int (*clGetDeviceIDs)(cl_platform_id, cl_device_type, cl_uint, cl_device_id *, cl_uint *);
    cl_int (*clGetDeviceInfo)(cl_device_id, cl_device_info, size_t, void *, size_t *);
    cl_context (*clCreateContext)(const void *, cl_uint, const cl_device_id *, void *, void *, cl_int *);
    cl_command_queue (*clCreateCommandQueue)(cl_context, cl_device_id, cl_command_queue_properties, cl_int *);
    cl_program (*clCreateProgramWithSource)(cl_context, cl_uint, const char **, const size_t *, cl_int *);
    cl_int (*clBuildProgram)(cl_program, cl_uint, const cl_device_id *, const char *, void *, void *);
    cl_int (*clGetProgramBuildInfo)(cl_program, cl_device_id, cl_program_build_info, size_t, void *, size_t *);
    cl_kernel (*clCreateKernel)(cl_program, const char *, cl_int *);
    cl_mem (*clCreateBuffer)(cl_context, cl_mem_flags, size_t, void *, cl_int *);
    cl_int (*clSetKernelArg)(cl_kernel, cl_uint, size_t, const void *);
    cl_int (*clEnqueueNDRangeKernel)(cl_command_queue, cl_kernel, cl_uint, const size_t *, const size_t *, const size_t *, cl_uint, const void *, void *);
    cl_int (*clEnqueueReadBuffer)(cl_command_queue, cl_mem, cl_bool, size_t, size_t, void *, cl_uint, const void *, void *);
    cl_int (*clReleaseMemObject)(cl_mem);
    cl_int (*clReleaseKernel)(cl_kernel);
    cl_int (*clReleaseProgram)(cl_program);
    cl_int (*clReleaseCommandQueue)(cl_command_queue);
    cl_int (*clReleaseContext)(cl_context);
} GpuOpenCL;

/* ---------------- VeriSilicon VIPLite NPU (libawnn.so) ABI ---------------- */
#define NPU_IMG_SZ 640
#define MAX_DETS   64

typedef struct {
    int   cls_id;
    float score;
    float x1, y1, x2, y2; /* Normalized 0..1 in current 640x640 NPU viewport */
} Detection;

typedef struct {
    void *handle;
    bool  ready;
    char  hw_name[128];
    void *ctx;
    int   n_out;
    unsigned int out_elems[8];

    uint8_t *src_rgb;
    int      src_w;
    int      src_h;
    uint8_t *nchw_buf;     /* 1 x 3 x 640 x 640 uint8 */
    uint8_t *vis_rgb_640;  /* 640 x 640 x 3 RGB for fast viewport display */

    double   last_npu_ms;
    int      det_count;
    Detection dets[MAX_DETS];

    void   (*awnn_init)(void);
    void   (*awnn_uninit)(void);
    void  *(*awnn_create)(const char *);
    void   (*awnn_destroy)(void *);
    void   (*awnn_set_input_buffers)(void *, void **);
    void   (*awnn_run)(void *);
    float **(*awnn_get_output_buffers)(void *);
    int    (*awnn_py_output_count)(void *);
    void   (*awnn_py_output_meta)(void *, int, unsigned int *, unsigned int *, int *, int *, float *, int *, int *, unsigned int *, char *);
} NpuEngine;

static const char * const COCO_NAMES[80] = {
    "person","bicycle","car","motorcycle","airplane","bus","train","truck","boat","traffic light",
    "fire hydrant","stop sign","parking meter","bench","bird","cat","dog","horse","sheep","cow",
    "elephant","bear","zebra","giraffe","backpack","umbrella","handbag","tie","suitcase","frisbee",
    "skis","snowboard","sports ball","kite","baseball bat","baseball glove","skateboard","surfboard",
    "tennis racket","bottle","wine glass","cup","fork","knife","spoon","bowl","banana","apple",
    "sandwich","orange","broccoli","carrot","hot dog","pizza","donut","cake","chair","couch",
    "potted plant","bed","dining table","toilet","tv","laptop","mouse","remote","keyboard","phone",
    "microwave","oven","toaster","sink","fridge","book","clock","vase","scissors","teddy bear",
    "hair drier","toothbrush"
};

/* ---------------- Built-in 8x8 Crisp Bitmap Font (ASCII 32..126) ---------------- */
static const uint8_t FONT8X8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, /* '!' */
    {0x6C,0x6C,0x24,0x00,0x00,0x00,0x00,0x00}, /* '"' */
    {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, /* '#' */
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, /* '$' */
    {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, /* '%' */
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, /* '&' */
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, /* ''' */
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* '(' */
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* ')' */
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* '*' */
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* '+' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* ',' */
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* '-' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* '.' */
    {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, /* '/' */
    {0x7C,0xC6,0xCE,0xD6,0xE6,0xC6,0x7C,0x00}, /* '0' */
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, /* '1' */
    {0x7C,0xC6,0x06,0x1C,0x30,0x66,0xFE,0x00}, /* '2' */
    {0x7C,0xC6,0x06,0x3C,0x06,0xC6,0x7C,0x00}, /* '3' */
    {0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x1E,0x00}, /* '4' */
    {0xFE,0xC0,0xFC,0x06,0x06,0xC6,0x7C,0x00}, /* '5' */
    {0x38,0x60,0xC0,0xFC,0xC6,0xC6,0x7C,0x00}, /* '6' */
    {0xFE,0xC6,0x0C,0x18,0x30,0x30,0x30,0x00}, /* '7' */
    {0x7C,0xC6,0xC6,0x7C,0xC6,0xC6,0x7C,0x00}, /* '8' */
    {0x7C,0xC6,0xC6,0x7E,0x06,0x0C,0x78,0x00}, /* '9' */
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, /* ':' */
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}, /* ';' */
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, /* '<' */
    {0x00,0x00,0x7E,0x00,0x00,0x7E,0x00,0x00}, /* '=' */
    {0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}, /* '>' */
    {0x7C,0xC6,0x0C,0x18,0x18,0x00,0x18,0x00}, /* '?' */
    {0x7C,0xC6,0xDE,0xDE,0xDE,0xC0,0x78,0x00}, /* '@' */
    {0x38,0x6C,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, /* 'A' */
    {0xFC,0x66,0x66,0x7C,0x66,0x66,0xFC,0x00}, /* 'B' */
    {0x3C,0x66,0xC0,0xC0,0xC0,0x66,0x3C,0x00}, /* 'C' */
    {0xF8,0x6C,0x66,0x66,0x66,0x6C,0xF8,0x00}, /* 'D' */
    {0xFE,0x62,0x68,0x78,0x68,0x62,0xFE,0x00}, /* 'E' */
    {0xFE,0x62,0x68,0x78,0x68,0x60,0xF0,0x00}, /* 'F' */
    {0x3C,0x66,0xC0,0xC0,0xCE,0x66,0x3E,0x00}, /* 'G' */
    {0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, /* 'H' */
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'I' */
    {0x1E,0x0C,0x0C,0x0C,0xCC,0xCC,0x78,0x00}, /* 'J' */
    {0xE6,0x66,0x6C,0x78,0x6C,0x66,0xE6,0x00}, /* 'K' */
    {0xF0,0x60,0x60,0x60,0x62,0x66,0xFE,0x00}, /* 'L' */
    {0xC6,0xEE,0xFE,0xFE,0xD6,0xC6,0xC6,0x00}, /* 'M' */
    {0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0x00}, /* 'N' */
    {0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, /* 'O' */
    {0xFC,0x66,0x66,0x7C,0x60,0x60,0xF0,0x00}, /* 'P' */
    {0x7C,0xC6,0xC6,0xC6,0xD6,0xDE,0x7C,0x06}, /* 'Q' */
    {0xFC,0x66,0x66,0x7C,0x6C,0x66,0xE6,0x00}, /* 'R' */
    {0x7C,0xC6,0x60,0x38,0x0C,0xC6,0x7C,0x00}, /* 'S' */
    {0x7E,0x7E,0x5A,0x18,0x18,0x18,0x3C,0x00}, /* 'T' */
    {0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, /* 'U' */
    {0xC6,0xC6,0xC6,0xC6,0xC6,0x6C,0x38,0x00}, /* 'V' */
    {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, /* 'W' */
    {0xC6,0xC6,0x6C,0x38,0x6C,0xC6,0xC6,0x00}, /* 'X' */
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x3C,0x00}, /* 'Y' */
    {0xFE,0xC6,0x8C,0x18,0x32,0x66,0xFE,0x00}, /* 'Z' */
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* '[' */
    {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, /* '\' */
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* ']' */
    {0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, /* '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF}, /* '_' */
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, /* '`' */
    {0x00,0x00,0x78,0x0C,0x7C,0xCC,0x76,0x00}, /* 'a' */
    {0xE0,0x60,0x7C,0x66,0x66,0x66,0xDC,0x00}, /* 'b' */
    {0x00,0x00,0x7C,0xC6,0xC0,0xC6,0x7C,0x00}, /* 'c' */
    {0x1C,0x0C,0x7C,0xCC,0xCC,0xCC,0x76,0x00}, /* 'd' */
    {0x00,0x00,0x7C,0xC6,0xFE,0xC0,0x7C,0x00}, /* 'e' */
    {0x3C,0x66,0x60,0xF8,0x60,0x60,0xF0,0x00}, /* 'f' */
    {0x00,0x00,0x76,0xCC,0xCC,0x7C,0x0C,0xF8}, /* 'g' */
    {0xE0,0x60,0x6C,0x76,0x66,0x66,0xE6,0x00}, /* 'h' */
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, /* 'i' */
    {0x06,0x00,0x06,0x06,0x06,0x66,0x66,0x3C}, /* 'j' */
    {0xE0,0x60,0x66,0x6C,0x78,0x6C,0xE6,0x00}, /* 'k' */
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'l' */
    {0x00,0x00,0xEC,0xFE,0xD6,0xC6,0xC6,0x00}, /* 'm' */
    {0x00,0x00,0xDC,0x66,0x66,0x66,0x66,0x00}, /* 'n' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0x00}, /* 'o' */
    {0x00,0x00,0xDC,0x66,0x66,0x7C,0x60,0xF0}, /* 'p' */
    {0x00,0x00,0x76,0xCC,0xCC,0x7C,0x0C,0x1E}, /* 'q' */
    {0x00,0x00,0xDC,0x76,0x60,0x60,0xF0,0x00}, /* 'r' */
    {0x00,0x00,0x7E,0xC0,0x7C,0x06,0xFC,0x00}, /* 's' */
    {0x30,0x30,0xFC,0x30,0x30,0x36,0x1C,0x00}, /* 't' */
    {0x00,0x00,0xCC,0xCC,0xCC,0xCC,0x76,0x00}, /* 'u' */
    {0x00,0x00,0xC6,0xC6,0xC6,0x6C,0x38,0x00}, /* 'v' */
    {0x00,0x00,0xC6,0xC6,0xD6,0xFE,0x6C,0x00}, /* 'w' */
    {0x00,0x00,0xC6,0x6C,0x38,0x6C,0xC6,0x00}, /* 'x' */
    {0x00,0x00,0xC6,0xC6,0xCE,0x76,0x06,0x7C}, /* 'y' */
    {0x00,0x00,0xFE,0x8C,0x18,0x32,0xFE,0x00}, /* 'z' */
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, /* '{' */
    {0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* '|' */
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, /* '}' */
    {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}, /* '~' */
};

static inline double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static inline uint32_t rgb_u32(int r, int g, int b)
{
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return 0xFF000000U | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* ---------------- Software 2D Drawing Primitives ---------------- */
static void fill_rect(uint32_t *fb, int fw, int fh, int x, int y, int w, int h, uint32_t col)
{
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w) > fw ? fw : (x + w);
    int y1 = (y + h) > fh ? fh : (y + h);
    for (int py = y0; py < y1; py++) {
        uint32_t *row = fb + py * fw;
        for (int px = x0; px < x1; px++)
            row[px] = col;
    }
}

static void fill_rect_alpha(uint32_t *fb, int fw, int fh, int x, int y, int w, int h, uint32_t col, int alpha)
{
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w) > fw ? fw : (x + w);
    int y1 = (y + h) > fh ? fh : (y + h);
    int sr = (col >> 16) & 0xFF, sg = (col >> 8) & 0xFF, sb = col & 0xFF;
    int ia = 256 - alpha;
    for (int py = y0; py < y1; py++) {
        uint32_t *row = fb + py * fw;
        for (int px = x0; px < x1; px++) {
            uint32_t d = row[px];
            int r = (sr * alpha + ((d >> 16) & 0xFF) * ia) >> 8;
            int g = (sg * alpha + ((d >> 8) & 0xFF) * ia) >> 8;
            int b = (sb * alpha + (d & 0xFF) * ia) >> 8;
            row[px] = 0xFF000000U | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
}

static void stroke_rect(uint32_t *fb, int fw, int fh, int x, int y, int w, int h, int t, uint32_t col)
{
    fill_rect(fb, fw, fh, x, y, w, t, col);
    fill_rect(fb, fw, fh, x, y + h - t, w, t, col);
    fill_rect(fb, fw, fh, x, y, t, h, col);
    fill_rect(fb, fw, fh, x + w - t, y, t, h, col);
}

static void draw_char(uint32_t *fb, int fw, int fh, int x, int y, char c, int scale, uint32_t col)
{
    if (c < 32 || c > 126) c = '?';
    const uint8_t *glyph = FONT8X8[(int)c - 32];
    for (int gy = 0; gy < 8; gy++) {
        uint8_t bits = glyph[gy];
        if (!bits) continue;
        for (int gx = 0; gx < 8; gx++) {
            if (bits & (0x80U >> gx))
                fill_rect(fb, fw, fh, x + gx * scale, y + gy * scale, scale, scale, col);
        }
    }
}

static void draw_text(uint32_t *fb, int fw, int fh, int x, int y, const char *s, int scale, uint32_t col)
{
    int cx = x;
    while (*s) {
        draw_char(fb, fw, fh, cx, y, *s++, scale, col);
        cx += 8 * scale;
    }
}

/* ---------------- Identical 3D Whitted Raytracer (CPU 1C & 8C) ---------------- */
typedef struct { float x, y, z; } Vec3;
static inline Vec3 v3(float x, float y, float z) { Vec3 r = {x, y, z}; return r; }
static inline Vec3 v3_add(Vec3 a, Vec3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline Vec3 v3_sub(Vec3 a, Vec3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline Vec3 v3_mul(Vec3 a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
static inline Vec3 v3_cmul(Vec3 a, Vec3 b) { return v3(a.x * b.x, a.y * b.y, a.z * b.z); }
static inline float v3_dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline Vec3 v3_norm(Vec3 a) {
    float inv = 1.0f / sqrtf(v3_dot(a, a) + 1e-12f);
    return v3_mul(a, inv);
}

typedef struct {
    Vec3  c;
    float r;
    Vec3  col;
    float refl;
} Sphere;

static inline float hit_sphere(Vec3 ro, Vec3 rd, Sphere s)
{
    Vec3 oc = v3_sub(ro, s.c);
    float b = v3_dot(oc, rd);
    float c = v3_dot(oc, oc) - s.r * s.r;
    float disc = b * b - c;
    if (disc <= 0.0f) return -1.0f;
    float sq = sqrtf(disc);
    float t = -b - sq;
    if (t > 0.002f) return t;
    t = -b + sq;
    return (t > 0.002f) ? t : -1.0f;
}

static void setup_scene(Sphere sp[4], float t)
{
    sp[0] = (Sphere){ v3(sinf(t * 1.1f) * 1.25f, 0.78f + fabsf(sinf(t * 2.2f)) * 0.45f, 3.3f + cosf(t * 1.1f) * 0.9f),
                      0.78f, v3(1.00f, 0.42f, 0.08f), 0.55f };
    sp[1] = (Sphere){ v3(cosf(t * 1.4f + 2.0f) * 1.35f, 0.62f + fabsf(cosf(t * 1.9f)) * 0.35f, 3.5f + sinf(t * 1.4f + 2.0f) * 0.95f),
                      0.62f, v3(0.15f, 0.80f, 1.00f), 0.62f };
    sp[2] = (Sphere){ v3(sinf(t * 0.85f + 4.1f) * 1.40f, 0.55f, 3.0f + cosf(t * 0.85f + 4.1f) * 0.85f),
                      0.55f, v3(0.40f, 1.00f, 0.35f), 0.50f };
    sp[3] = (Sphere){ v3(0.0f, 1.10f + sinf(t * 1.7f) * 0.20f, 4.35f),
                      0.95f, v3(0.92f, 0.94f, 0.98f), 0.78f };
}

static void render_cpu_raytrace(uint32_t *out, int w, int h, float t, int n_threads)
{
    Sphere sp[4];
    setup_scene(sp, t);
    Vec3 light_dir = v3_norm(v3(0.55f, 0.82f, -0.45f));
    Vec3 cam = v3(0.0f, 1.15f, -0.35f);
    float inv_h = 1.0f / (float)h;
    float half_w = 0.5f * (float)w;
    float half_h = 0.5f * (float)h;

    #pragma omp parallel for schedule(dynamic, 2) num_threads(n_threads)
    for (int y = 0; y < h; y++) {
        uint32_t *row = out + y * w;
        for (int x = 0; x < w; x++) {
            Vec3 pixel_sum = v3(0.0f, 0.0f, 0.0f);
            /* 2x2 Supersampled Anti-Aliasing (4 primary rays x 3 bounces/shadows per pixel) */
            for (int sy_i = 0; sy_i < 2; sy_i++) {
                float v = (half_h - ((float)y + 0.25f + 0.5f * (float)sy_i)) * inv_h * 1.35f;
                for (int sx_i = 0; sx_i < 2; sx_i++) {
                    float u = (((float)x + 0.25f + 0.5f * (float)sx_i) - half_w) * inv_h * 1.35f;
                    Vec3 ro = cam;
                    Vec3 rd = v3_norm(v3(u, v - 0.12f, 1.0f));
                    Vec3 accum = v3(0.0f, 0.0f, 0.0f);
                    Vec3 throughput = v3(1.0f, 1.0f, 1.0f);

                    for (int bounce = 0; bounce < 3; bounce++) {
                        float best_t = 1e30f;
                        int hit_id = -1;

                        for (int i = 0; i < 4; i++) {
                            float ts = hit_sphere(ro, rd, sp[i]);
                            if (ts > 0.0f && ts < best_t) {
                                best_t = ts;
                                hit_id = i;
                            }
                        }

                        if (rd.y < -0.001f) {
                            float tp = -ro.y / rd.y;
                            if (tp > 0.002f && tp < best_t && tp < 28.0f) {
                                best_t = tp;
                                hit_id = 99;
                            }
                        }

                        if (hit_id < 0) {
                            float sky_t = fminf(fmaxf(rd.y * 1.4f + 0.25f, 0.0f), 1.0f);
                            Vec3 sky = v3(0.04f + 0.06f * (1.0f - sky_t),
                                          0.07f + 0.14f * sky_t,
                                          0.16f + 0.34f * sky_t);
                            float sun = fmaxf(v3_dot(rd, light_dir), 0.0f);
                            float sun_p = sun * sun * sun * sun;
                            sun_p = sun_p * sun_p * sun_p;
                            sky = v3_add(sky, v3_mul(v3(1.0f, 0.85f, 0.60f), sun_p * 1.2f));
                            accum = v3_add(accum, v3_cmul(throughput, sky));
                            break;
                        }

                        Vec3 p = v3_add(ro, v3_mul(rd, best_t));
                        Vec3 n, base_col;
                        float refl;

                        if (hit_id == 99) {
                            n = v3(0.0f, 1.0f, 0.0f);
                            int cx = (int)floorf(p.x * 1.4f);
                            int cz = (int)floorf(p.z * 1.4f - t * 1.2f);
                            int chk = (cx + cz) & 1;
                            float fade = fmaxf(0.0f, 1.0f - best_t * 0.042f);
                            base_col = chk ? v3(0.14f * fade, 0.18f * fade, 0.24f * fade)
                                           : v3(0.85f * fade, 0.45f * fade, 0.10f * fade);
                            refl = 0.28f * fade;
                        } else {
                            n = v3_norm(v3_sub(p, sp[hit_id].c));
                            base_col = sp[hit_id].col;
                            refl = sp[hit_id].refl;
                        }

                        Vec3 s_orig = v3_add(p, v3_mul(n, 0.004f));
                        float shadow = 1.0f;
                        for (int i = 0; i < 4; i++) {
                            if (hit_sphere(s_orig, light_dir, sp[i]) > 0.0f) {
                                shadow = 0.22f;
                                break;
                            }
                        }

                        float diff = fmaxf(v3_dot(n, light_dir), 0.0f) * shadow;
                        Vec3 half_v = v3_norm(v3_sub(light_dir, rd));
                        float spec_b = fmaxf(v3_dot(n, half_v), 0.0f);
                        float s2 = spec_b * spec_b;
                        float s8 = s2 * s2 * s2 * s2;
                        float spec = s8 * s8 * s8 * shadow;

                        Vec3 local = v3_add(v3_mul(base_col, 0.16f + 0.84f * diff),
                                            v3_mul(v3(1.0f, 0.96f, 0.90f), spec * 0.85f));
                        accum = v3_add(accum, v3_cmul(throughput, v3_mul(local, 1.0f - refl)));
                        throughput = v3_mul(throughput, refl);

                        ro = s_orig;
                        rd = v3_sub(rd, v3_mul(n, 2.0f * v3_dot(rd, n)));
                    }
                    pixel_sum = v3_add(pixel_sum, accum);
                }
            }

            Vec3 avg = v3_mul(pixel_sum, 0.25f);
            int rr = (int)(sqrtf(fminf(avg.x, 1.0f)) * 255.0f);
            int gg = (int)(sqrtf(fminf(avg.y, 1.0f)) * 255.0f);
            int bb = (int)(sqrtf(fminf(avg.z, 1.0f)) * 255.0f);
            row[x] = 0xFF000000U | ((uint32_t)rr << 16) | ((uint32_t)gg << 8) | (uint32_t)bb;
        }
    }
}

/* ---------------- PowerVR OpenCL 3.0 GPU 3D Whitted Raytracer ---------------- */
static const char *OPENCL_RAYTRACE_SRC =
"inline float hit_sph(float3 ro, float3 rd, float3 sc, float sr) {\n"
"    float3 oc = ro - sc;\n"
"    float b = dot(oc, rd);\n"
"    float c = dot(oc, oc) - sr * sr;\n"
"    float disc = b * b - c;\n"
"    if (disc <= 0.0f) return -1.0f;\n"
"    float sq = native_sqrt(disc);\n"
"    float t = -b - sq;\n"
"    if (t > 0.002f) return t;\n"
"    t = -b + sq;\n"
"    return (t > 0.002f) ? t : -1.0f;\n"
"}\n"
"__kernel void raytrace(__global uchar4 *out, int w, int h, float t) {\n"
"    int x = get_global_id(0);\n"
"    int y = get_global_id(1);\n"
"    if (x >= w || y >= h) return;\n"
"    float3 sc[4], scol[4];\n"
"    float sr[4], srefl[4];\n"
"    sc[0] = (float3)(native_sin(t * 1.1f) * 1.25f, 0.78f + fabs(native_sin(t * 2.2f)) * 0.45f, 3.3f + native_cos(t * 1.1f) * 0.9f);\n"
"    sr[0] = 0.78f; scol[0] = (float3)(1.00f, 0.42f, 0.08f); srefl[0] = 0.55f;\n"
"    sc[1] = (float3)(native_cos(t * 1.4f + 2.0f) * 1.35f, 0.62f + fabs(native_cos(t * 1.9f)) * 0.35f, 3.5f + native_sin(t * 1.4f + 2.0f) * 0.95f);\n"
"    sr[1] = 0.62f; scol[1] = (float3)(0.15f, 0.80f, 1.00f); srefl[1] = 0.62f;\n"
"    sc[2] = (float3)(native_sin(t * 0.85f + 4.1f) * 1.40f, 0.55f, 3.0f + native_cos(t * 0.85f + 4.1f) * 0.85f);\n"
"    sr[2] = 0.55f; scol[2] = (float3)(0.40f, 1.00f, 0.35f); srefl[2] = 0.50f;\n"
"    sc[3] = (float3)(0.0f, 1.10f + native_sin(t * 1.7f) * 0.20f, 4.35f);\n"
"    sr[3] = 0.95f; scol[3] = (float3)(0.92f, 0.94f, 0.98f); srefl[3] = 0.78f;\n"
"    float3 ldir = fast_normalize((float3)(0.55f, 0.82f, -0.45f));\n"
"    float inv_h = 1.0f / (float)h;\n"
"    float3 psum = (float3)(0.0f, 0.0f, 0.0f);\n"
"    for (int sy_i = 0; sy_i < 2; sy_i++) {\n"
"      float v = (0.5f * (float)h - ((float)y + 0.25f + 0.5f * (float)sy_i)) * inv_h * 1.35f;\n"
"      for (int sx_i = 0; sx_i < 2; sx_i++) {\n"
"        float u = (((float)x + 0.25f + 0.5f * (float)sx_i) - 0.5f * (float)w) * inv_h * 1.35f;\n"
"        float3 ro = (float3)(0.0f, 1.15f, -0.35f);\n"
"        float3 rd = fast_normalize((float3)(u, v - 0.12f, 1.0f));\n"
"        float3 accum = (float3)(0.0f, 0.0f, 0.0f);\n"
"        float3 thru = (float3)(1.0f, 1.0f, 1.0f);\n"
"        for (int b = 0; b < 3; b++) {\n"
"            float best_t = 1e30f;\n"
"            int hid = -1;\n"
"            for (int i = 0; i < 4; i++) {\n"
"                float ts = hit_sph(ro, rd, sc[i], sr[i]);\n"
"                if (ts > 0.0f && ts < best_t) { best_t = ts; hid = i; }\n"
"            }\n"
"            if (rd.y < -0.001f) {\n"
"                float tp = -ro.y / rd.y;\n"
"                if (tp > 0.002f && tp < best_t && tp < 28.0f) { best_t = tp; hid = 99; }\n"
"            }\n"
"            if (hid < 0) {\n"
"                float st = clamp(rd.y * 1.4f + 0.25f, 0.0f, 1.0f);\n"
"                float3 sky = (float3)(0.04f + 0.06f * (1.0f - st), 0.07f + 0.14f * st, 0.16f + 0.34f * st);\n"
"                float sun = fmax(dot(rd, ldir), 0.0f);\n"
"                float sp4 = sun * sun * sun * sun;\n"
"                sky += (float3)(1.0f, 0.85f, 0.60f) * (sp4 * sp4 * sp4 * 1.2f);\n"
"                accum += thru * sky;\n"
"                break;\n"
"            }\n"
"            float3 p = ro + rd * best_t;\n"
"            float3 n, bcol;\n"
"            float refl;\n"
"            if (hid == 99) {\n"
"                n = (float3)(0.0f, 1.0f, 0.0f);\n"
"                int cx = (int)floor(p.x * 1.4f);\n"
"                int cz = (int)floor(p.z * 1.4f - t * 1.2f);\n"
"                float fade = fmax(0.0f, 1.0f - best_t * 0.042f);\n"
"                bcol = ((cx + cz) & 1) ? (float3)(0.14f, 0.18f, 0.24f) * fade : (float3)(0.85f, 0.45f, 0.10f) * fade;\n"
"                refl = 0.28f * fade;\n"
"            } else {\n"
"                n = fast_normalize(p - sc[hid]);\n"
"                bcol = scol[hid];\n"
"                refl = srefl[hid];\n"
"            }\n"
"            float3 sorig = p + n * 0.004f;\n"
"            float sh = 1.0f;\n"
"            for (int i = 0; i < 4; i++) {\n"
"                if (hit_sph(sorig, ldir, sc[i], sr[i]) > 0.0f) { sh = 0.22f; break; }\n"
"            }\n"
"            float diff = fmax(dot(n, ldir), 0.0f) * sh;\n"
"            float3 hv = fast_normalize(ldir - rd);\n"
"            float sb = fmax(dot(n, hv), 0.0f);\n"
"            float s2 = sb * sb; float s8 = s2 * s2 * s2 * s2;\n"
"            float spec = s8 * s8 * s8 * sh;\n"
"            float3 loc = bcol * (0.16f + 0.84f * diff) + (float3)(1.0f, 0.96f, 0.90f) * (spec * 0.85f);\n"
"            accum += thru * loc * (1.0f - refl);\n"
"            thru *= refl;\n"
"            ro = sorig;\n"
"            rd = rd - n * (2.0f * dot(rd, n));\n"
"        }\n"
"        psum += accum;\n"
"      }\n"
"    }\n"
"    float3 avg = psum * 0.25f;\n"
"    uchar rr = (uchar)(native_sqrt(clamp(avg.x, 0.0f, 1.0f)) * 255.0f);\n"
"    uchar gg = (uchar)(native_sqrt(clamp(avg.y, 0.0f, 1.0f)) * 255.0f);\n"
"    uchar bb = (uchar)(native_sqrt(clamp(avg.z, 0.0f, 1.0f)) * 255.0f);\n"
"    out[y * w + x] = (uchar4)(bb, gg, rr, (uchar)255);\n"
"}\n";

static bool gpu_opencl_init(GpuOpenCL *g)
{
    memset(g, 0, sizeof(*g));
    g->handle = dlopen("/usr/lib/libPVROCL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!g->handle) g->handle = dlopen("/usr/lib/libOpenCL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!g->handle) g->handle = dlopen("libOpenCL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!g->handle) return false;

    #define LOAD_CL(fn) do { *(void **)(&g->fn) = dlsym(g->handle, #fn); if (!g->fn) return false; } while (0)
    LOAD_CL(clGetPlatformIDs);
    LOAD_CL(clGetDeviceIDs);
    LOAD_CL(clGetDeviceInfo);
    LOAD_CL(clCreateContext);
    LOAD_CL(clCreateCommandQueue);
    LOAD_CL(clCreateProgramWithSource);
    LOAD_CL(clBuildProgram);
    LOAD_CL(clGetProgramBuildInfo);
    LOAD_CL(clCreateKernel);
    LOAD_CL(clCreateBuffer);
    LOAD_CL(clSetKernelArg);
    LOAD_CL(clEnqueueNDRangeKernel);
    LOAD_CL(clEnqueueReadBuffer);
    LOAD_CL(clReleaseMemObject);
    LOAD_CL(clReleaseKernel);
    LOAD_CL(clReleaseProgram);
    LOAD_CL(clReleaseCommandQueue);
    LOAD_CL(clReleaseContext);
    #undef LOAD_CL

    cl_uint np = 0, nd = 0;
    cl_int err = 0;
    if (g->clGetPlatformIDs(1, &g->platform, &np) != CL_SUCCESS || np == 0) return false;
    if (g->clGetDeviceIDs(g->platform, CL_DEVICE_TYPE_GPU, 1, &g->device, &nd) != CL_SUCCESS || nd == 0) {
        if (g->clGetDeviceIDs(g->platform, CL_DEVICE_TYPE_ALL, 1, &g->device, &nd) != CL_SUCCESS || nd == 0)
            return false;
    }

    g->clGetDeviceInfo(g->device, CL_DEVICE_NAME, sizeof(g->dev_name) - 1, g->dev_name, NULL);
    g->ctx = g->clCreateContext(NULL, 1, &g->device, NULL, NULL, &err);
    if (!g->ctx || err != CL_SUCCESS) return false;
    g->queue = g->clCreateCommandQueue(g->ctx, g->device, 0, &err);
    if (!g->queue || err != CL_SUCCESS) return false;

    const char *src = OPENCL_RAYTRACE_SRC;
    size_t slen = strlen(src);
    g->prog = g->clCreateProgramWithSource(g->ctx, 1, &src, &slen, &err);
    if (!g->prog || err != CL_SUCCESS) return false;

    err = g->clBuildProgram(g->prog, 1, &g->device, "-cl-fast-relaxed-math", NULL, NULL);
    if (err != CL_SUCCESS) {
        char log[2048] = {0};
        g->clGetProgramBuildInfo(g->prog, g->device, CL_PROGRAM_BUILD_LOG, sizeof(log) - 1, log, NULL);
        fprintf(stderr, "OpenCL build error (%d):\n%s\n", err, log);
        return false;
    }

    g->kern = g->clCreateKernel(g->prog, "raytrace", &err);
    if (!g->kern || err != CL_SUCCESS) return false;

    g->ready = true;
    return true;
}

static void render_gpu_raytrace(GpuOpenCL *g, uint32_t *out, int w, int h, float t)
{
    if (!g->ready) {
        render_cpu_raytrace(out, w, h, t, 1);
        return;
    }
    cl_int err = 0;
    if (!g->out_buf || g->buf_w != w || g->buf_h != h) {
        if (g->out_buf) g->clReleaseMemObject(g->out_buf);
        g->out_buf = g->clCreateBuffer(g->ctx, CL_MEM_WRITE_ONLY, (size_t)w * (size_t)h * sizeof(uint32_t), NULL, &err);
        g->buf_w = w;
        g->buf_h = h;
    }
    g->clSetKernelArg(g->kern, 0, sizeof(cl_mem), &g->out_buf);
    g->clSetKernelArg(g->kern, 1, sizeof(int), &w);
    g->clSetKernelArg(g->kern, 2, sizeof(int), &h);
    g->clSetKernelArg(g->kern, 3, sizeof(float), &t);

    size_t gws[2] = { (size_t)((w + 15) & ~15), (size_t)((h + 15) & ~15) };
    size_t lws[2] = { 16, 16 };
    err = g->clEnqueueNDRangeKernel(g->queue, g->kern, 2, NULL, gws, lws, 0, NULL, NULL);
    if (err != CL_SUCCESS)
        g->clEnqueueNDRangeKernel(g->queue, g->kern, 2, NULL, gws, NULL, 0, NULL, NULL);

    g->clEnqueueReadBuffer(g->queue, g->out_buf, CL_TRUE, 0, (size_t)w * (size_t)h * sizeof(uint32_t), out, 0, NULL, NULL);
}

/* ---------------- JPEG Loader & Live NPU YOLOv5 Engine ---------------- */
static uint8_t *load_jpeg_rgb(const char *path, int *out_w, int *out_h)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;

    struct jpeg_decompress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, f);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        fclose(f);
        return NULL;
    }
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);

    int w = (int)cinfo.output_width;
    int h = (int)cinfo.output_height;
    uint8_t *buf = malloc((size_t)w * (size_t)h * 3);
    if (buf) {
        while (cinfo.output_scanline < cinfo.output_height) {
            uint8_t *rowptr = buf + (size_t)cinfo.output_scanline * (size_t)w * 3;
            jpeg_read_scanlines(&cinfo, &rowptr, 1);
        }
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(f);
    *out_w = w;
    *out_h = h;
    return buf;
}

static bool npu_engine_init(NpuEngine *npu)
{
    memset(npu, 0, sizeof(*npu));
    snprintf(npu->hw_name, sizeof(npu->hw_name), "VeriSilicon VIPLite NPU (/dev/vipcore)");

    npu->handle = dlopen("/usr/local/lib/libawnn.so", RTLD_LAZY | RTLD_GLOBAL);
    if (!npu->handle) return false;

    #define LOAD_AW(fn) do { *(void **)(&npu->fn) = dlsym(npu->handle, #fn); if (!npu->fn) return false; } while (0)
    LOAD_AW(awnn_init);
    LOAD_AW(awnn_uninit);
    LOAD_AW(awnn_create);
    LOAD_AW(awnn_destroy);
    LOAD_AW(awnn_set_input_buffers);
    LOAD_AW(awnn_run);
    LOAD_AW(awnn_get_output_buffers);
    LOAD_AW(awnn_py_output_count);
    LOAD_AW(awnn_py_output_meta);
    #undef LOAD_AW

    const char *model_paths[] = {
        "/opt/yolov5/model/yolov5.nb",
        "/home/orangepi/ai-sdk/examples/yolov5/model/v2/yolov5.nb",
        NULL
    };
    const char *chosen_model = NULL;
    for (int i = 0; model_paths[i]; i++) {
        if (access(model_paths[i], R_OK) == 0) {
            chosen_model = model_paths[i];
            break;
        }
    }
    if (!chosen_model) return false;

    npu->awnn_init();
    npu->ctx = npu->awnn_create(chosen_model);
    if (!npu->ctx) return false;

    npu->n_out = npu->awnn_py_output_count(npu->ctx);
    if (npu->n_out <= 0 || npu->n_out > 8) return false;
    for (int i = 0; i < npu->n_out; i++) {
        unsigned int dims[8] = {0}, ndims = 0, elems = 0;
        int dfmt = 0, qfmt = 0, zp = 0, dfp = 0;
        float scale = 1.0f;
        char name[256] = {0};
        npu->awnn_py_output_meta(npu->ctx, i, dims, &ndims, &dfmt, &qfmt, &scale, &zp, &dfp, &elems, name);
        npu->out_elems[i] = elems;
    }

    npu->src_rgb = load_jpeg_rgb("/opt/yolov5/input_data/dog.jpg", &npu->src_w, &npu->src_h);
    if (!npu->src_rgb)
        npu->src_rgb = load_jpeg_rgb("/opt/yolov5/input_data/dog_640_640.jpg", &npu->src_w, &npu->src_h);

    if (!npu->src_rgb) {
        /* Fallback synthetic test image if JPEG sample isn't present */
        npu->src_w = 640; npu->src_h = 640;
        npu->src_rgb = calloc(640 * 640 * 3, 1);
    }

    npu->nchw_buf    = malloc(3 * NPU_IMG_SZ * NPU_IMG_SZ);
    npu->vis_rgb_640 = malloc(3 * NPU_IMG_SZ * NPU_IMG_SZ);
    if (!npu->nchw_buf || !npu->vis_rgb_640) return false;

    npu->ready = true;
    return true;
}

static float box_iou(const Detection *a, const Detection *b)
{
    float xx1 = fmaxf(a->x1, b->x1);
    float yy1 = fmaxf(a->y1, b->y1);
    float xx2 = fminf(a->x2, b->x2);
    float yy2 = fminf(a->y2, b->y2);
    float w = fmaxf(0.0f, xx2 - xx1);
    float h = fmaxf(0.0f, yy2 - yy1);
    float inter = w * h;
    float areaA = (a->x2 - a->x1) * (a->y2 - a->y1);
    float areaB = (b->x2 - b->x1) * (b->y2 - b->y1);
    return inter / (areaA + areaB - inter + 1e-6f);
}

static void decode_yolov5_c(NpuEngine *npu, float **outputs)
{
    static const float ANC_8[3][2]  = {{10,13}, {16,30}, {33,23}};
    static const float ANC_16[3][2] = {{30,61}, {62,45}, {59,119}};
    static const float ANC_32[3][2] = {{116,90}, {156,198}, {373,326}};
    const float conf_thres = 0.28f;
    const float logit_thres = -logf(1.0f / conf_thres - 1.0f);

    Detection raw[256];
    int n_raw = 0;

    for (int o = 0; o < npu->n_out; o++) {
        unsigned int total = npu->out_elems[o];
        unsigned int hw = total / (3 * 85);
        int side = (int)(sqrtf((float)hw) + 0.5f);
        if (side <= 0) continue;
        int stride = NPU_IMG_SZ / side;
        const float (*anc)[2] = (stride == 8) ? ANC_8 : (stride == 16) ? ANC_16 : ANC_32;
        const float *feat = outputs[o];

        for (int a = 0; a < 3; a++) {
            for (int gy = 0; gy < side; gy++) {
                const float *cell = feat + ((a * side + gy) * side) * 85;
                for (int gx = 0; gx < side; gx++, cell += 85) {
                    if (cell[4] < logit_thres) continue;
                    int best_c = 0;
                    float best_l = cell[5];
                    for (int c = 1; c < 80; c++) {
                        if (cell[5 + c] > best_l) {
                            best_l = cell[5 + c];
                            best_c = c;
                        }
                    }
                    if (best_l < logit_thres) continue;
                    float obj_p = 1.0f / (1.0f + expf(-cell[4]));
                    float cls_p = 1.0f / (1.0f + expf(-best_l));
                    float conf = obj_p * cls_p;
                    if (conf < conf_thres) continue;

                    float sx = 1.0f / (1.0f + expf(-cell[0]));
                    float sy = 1.0f / (1.0f + expf(-cell[1]));
                    float sw = 1.0f / (1.0f + expf(-cell[2]));
                    float sh = 1.0f / (1.0f + expf(-cell[3]));

                    float cx = (sx * 2.0f - 0.5f + (float)gx) * (float)stride;
                    float cy = (sy * 2.0f - 0.5f + (float)gy) * (float)stride;
                    float bw = (sw * 2.0f) * (sw * 2.0f) * anc[a][0];
                    float bh = (sh * 2.0f) * (sh * 2.0f) * anc[a][1];

                    if (n_raw < 256) {
                        raw[n_raw].cls_id = best_c;
                        raw[n_raw].score  = conf;
                        raw[n_raw].x1     = fmaxf(0.0f, (cx - bw * 0.5f) / (float)NPU_IMG_SZ);
                        raw[n_raw].y1     = fmaxf(0.0f, (cy - bh * 0.5f) / (float)NPU_IMG_SZ);
                        raw[n_raw].x2     = fminf(1.0f, (cx + bw * 0.5f) / (float)NPU_IMG_SZ);
                        raw[n_raw].y2     = fminf(1.0f, (cy + bh * 0.5f) / (float)NPU_IMG_SZ);
                        n_raw++;
                    }
                }
            }
        }
    }

    /* Greedy class-aware Non-Maximum Suppression (IoU 0.45) */
    bool sup[256] = {false};
    npu->det_count = 0;
    for (int step = 0; step < n_raw && npu->det_count < MAX_DETS; step++) {
        int best = -1;
        for (int i = 0; i < n_raw; i++) {
            if (!sup[i] && (best < 0 || raw[i].score > raw[best].score))
                best = i;
        }
        if (best < 0) break;
        sup[best] = true;
        npu->dets[npu->det_count++] = raw[best];
        for (int i = 0; i < n_raw; i++) {
            if (!sup[i] && raw[i].cls_id == raw[best].cls_id && box_iou(&raw[best], &raw[i]) > 0.45f)
                sup[i] = true;
        }
    }
}

static void render_npu_vision(NpuEngine *npu, uint32_t *out, int w, int h, float t)
{
    if (!npu->ready) {
        fill_rect(out, w, h, 0, 0, w, h, rgb_u32(25, 16, 20));
        draw_text(out, w, h, 16, h / 2 - 8, "NPU (/dev/vipcore) NOT AVAILABLE", 1, rgb_u32(255, 90, 90));
        return;
    }

    /* 1. Generate live animated camera pan/zoom 640x640 RGB + NCHW tensor every frame! */
    float zoom = 0.78f + 0.16f * sinf(t * 0.9f);
    float crop_w = (float)npu->src_w * zoom;
    float crop_h = (float)npu->src_h * zoom;
    float max_ox = (float)npu->src_w - crop_w;
    float max_oy = (float)npu->src_h - crop_h;
    float ox = max_ox * (0.5f + 0.48f * cosf(t * 1.15f));
    float oy = max_oy * (0.5f + 0.48f * sinf(t * 0.80f));

    int sx_lut[NPU_IMG_SZ], sy_lut[NPU_IMG_SZ];
    for (int i = 0; i < NPU_IMG_SZ; i++) {
        int sx = (int)(ox + ((float)i * crop_w) / (float)NPU_IMG_SZ);
        int sy = (int)(oy + ((float)i * crop_h) / (float)NPU_IMG_SZ);
        if (sx < 0) sx = 0; else if (sx >= npu->src_w) sx = npu->src_w - 1;
        if (sy < 0) sy = 0; else if (sy >= npu->src_h) sy = npu->src_h - 1;
        sx_lut[i] = sx * 3;
        sy_lut[i] = sy * npu->src_w * 3;
    }

    uint8_t *ch_r = npu->nchw_buf;
    uint8_t *ch_g = npu->nchw_buf + NPU_IMG_SZ * NPU_IMG_SZ;
    uint8_t *ch_b = npu->nchw_buf + 2 * NPU_IMG_SZ * NPU_IMG_SZ;

    #pragma omp parallel for schedule(static)
    for (int y = 0; y < NPU_IMG_SZ; y++) {
        const uint8_t *srow = npu->src_rgb + sy_lut[y];
        int base = y * NPU_IMG_SZ;
        uint8_t *vrow = npu->vis_rgb_640 + base * 3;
        for (int x = 0; x < NPU_IMG_SZ; x++) {
            const uint8_t *px = srow + sx_lut[x];
            ch_r[base + x] = px[0];
            ch_g[base + x] = px[1];
            ch_b[base + x] = px[2];
            vrow[x * 3 + 0] = px[0];
            vrow[x * 3 + 1] = px[1];
            vrow[x * 3 + 2] = px[2];
        }
    }

    /* 2. Execute hardware NPU YOLOv5 inference on /dev/vipcore */
    void *in_ptrs[1] = { npu->nchw_buf };
    double t_npu0 = now_sec();
    npu->awnn_set_input_buffers(npu->ctx, in_ptrs);
    npu->awnn_run(npu->ctx);
    float **outs = npu->awnn_get_output_buffers(npu->ctx);
    npu->last_npu_ms = (now_sec() - t_npu0) * 1000.0;

    /* 3. Decode YOLOv5 pyramids + NMS */
    decode_yolov5_c(npu, outs);

    /* 4. Blit animated 640x640 camera viewport scaled into out (w x h) */
    #pragma omp parallel for schedule(static)
    for (int y = 0; y < h; y++) {
        int sy = (y * NPU_IMG_SZ) / h;
        const uint8_t *vrow = npu->vis_rgb_640 + sy * NPU_IMG_SZ * 3;
        uint32_t *orow = out + y * w;
        for (int x = 0; x < w; x++) {
            int sx = (x * NPU_IMG_SZ) / w;
            const uint8_t *p = vrow + sx * 3;
            orow[x] = 0xFF000000U | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
        }
    }

    /* 5. Overlay neon AI detection boxes + class pills */
    static const uint32_t PALETTE[6] = {
        0xFF00F090U, 0xFF20B8FFU, 0xFFFF8E18U, 0xFFFF4090U, 0xFFB870FFU, 0xFFFFE030U
    };
    for (int i = 0; i < npu->det_count; i++) {
        const Detection *d = &npu->dets[i];
        int bx1 = (int)(d->x1 * (float)w);
        int by1 = (int)(d->y1 * (float)h);
        int bx2 = (int)(d->x2 * (float)w);
        int by2 = (int)(d->y2 * (float)h);
        int bw = bx2 - bx1, bh = by2 - by1;
        if (bw < 6 || bh < 6) continue;

        uint32_t col = PALETTE[d->cls_id % 6];
        fill_rect_alpha(out, w, h, bx1, by1, bw, bh, col, 28);
        stroke_rect(out, w, h, bx1, by1, bw, bh, 2, col);

        /* Corner target ticks */
        int cl = (bw < bh ? bw : bh) / 4;
        if (cl > 4) {
            fill_rect(out, w, h, bx1, by1, cl, 3, 0xFFFFFFFFU);
            fill_rect(out, w, h, bx1, by1, 3, cl, 0xFFFFFFFFU);
            fill_rect(out, w, h, bx2 - cl, by2 - 3, cl, 3, 0xFFFFFFFFU);
            fill_rect(out, w, h, bx2 - 3, by2 - cl, 3, cl, 0xFFFFFFFFU);
        }

        char lbl[48];
        const char *cname = (d->cls_id >= 0 && d->cls_id < 80) ? COCO_NAMES[d->cls_id] : "obj";
        snprintf(lbl, sizeof(lbl), "%s %d%%", cname, (int)(d->score * 100.0f + 0.5f));
        int lw = (int)strlen(lbl) * 8 + 8;
        int ly = (by1 >= 14) ? (by1 - 14) : by1;
        fill_rect_alpha(out, w, h, bx1, ly, lw, 13, 0xFF0B0F18U, 210);
        fill_rect(out, w, h, bx1, ly, 3, 13, col);
        draw_text(out, w, h, bx1 + 5, ly + 3, lbl, 1, col);
    }
}

/* ---------------- Benchmark Modes & Scoreboard State ---------------- */
enum {
    MODE_GPU      = 0,
    MODE_CPU_1C   = 1,
    MODE_CPU_MC   = 2,
    MODE_NPU      = 3,
    MODE_RESULTS  = 4,
};

typedef struct {
    bool   tested;
    double avg_fps;
    double low1_fps;
    double avg_ms;
    double pure_hw_fps; /* e.g. pure NPU kernel FPS */
} BenchResult;

#define HIST_LEN 120
#define STAGE_DURATION_SEC 3.5

int main(int argc, char **argv)
{
    bool auto_start_suite = false;
    bool auto_exit_after  = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--bench-all") == 0 || strcmp(argv[i], "--all") == 0)
            auto_start_suite = true;
        else if (strcmp(argv[i], "--auto-exit") == 0)
            auto_exit_after = true;
    }

    int n_cores = omp_get_num_procs();
    if (n_cores < 1) n_cores = 1;

    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "Cannot open X11 DISPLAY (try DISPLAY=:0 opi-fps-bench)\n");
        return 1;
    }

    int scr = DefaultScreen(dpy);
    int sw = DisplayWidth(dpy, scr);
    int sh = DisplayHeight(dpy, scr);

    int win_w = (sw <= 512) ? sw : 720;
    int win_h = (sh <= 512) ? (sh - 28) : 560;
    if (sh <= 260) win_h = sh;

    Window win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0,
                                     (unsigned)win_w, (unsigned)win_h, 0, 0x0B0E14, 0x0B0E14);
    XStoreName(dpy, win, "Orange Pi Zero 3W - GPU / CPU / NPU Visual FPS Benchmark");
    XSelectInput(dpy, win, ExposureMask | KeyPressMask | ButtonPressMask | StructureNotifyMask);
    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);
    XMapWindow(dpy, win);
    XFlush(dpy);

    /* Initialize PowerVR OpenCL GPU & VeriSilicon VIPLite NPU */
    GpuOpenCL gpu;
    bool gpu_ok = gpu_opencl_init(&gpu);
    NpuEngine npu;
    bool npu_ok = npu_engine_init(&npu);

    fprintf(stdout, "=== Orange Pi Zero 3W Visual FPS Benchmark ===\n");
    fprintf(stdout, "  GPU : %s\n", gpu_ok ? gpu.dev_name : "Fallback (OpenCL unavailable)");
    fprintf(stdout, "  CPU : 1-Core vs %d-Core OpenMP (ARMv9)\n", n_cores);
    fprintf(stdout, "  NPU : %s\n", npu_ok ? npu.hw_name : "Unavailable");

    /* Allocate XShm backbuffer (reallocated dynamically on window resize) */
    bool use_shm = XShmQueryExtension(dpy);
    XShmSegmentInfo shminfo;
    memset(&shminfo, 0, sizeof(shminfo));
    XImage *ximg = NULL;
    uint32_t *fb = NULL;
    int fb_w = 0, fb_h = 0;

    uint32_t *scene_buf = NULL;
    int scene_cap = 0;

    int mode = MODE_GPU;
    bool fullscreen = false;
    bool suite_running = auto_start_suite;
    int suite_stage = 0;
    double suite_stage_t0 = 0.0;
    int suite_frames = 0;
    double suite_npu_ms_sum = 0.0;
    double stage_ft[2048];
    int stage_ft_n = 0;

    BenchResult results[4];
    memset(results, 0, sizeof(results));

    double fps_hist[HIST_LEN] = {0};
    int hist_idx = 0;
    double smooth_fps = 0.0;
    double smooth_ms  = 0.0;

    double t_boot = now_sec();
    double t_prev = t_boot;
    if (suite_running) {
        mode = MODE_GPU;
        suite_stage = 0;
        suite_stage_t0 = t_boot;
    }

    GC gc = DefaultGC(dpy, scr);
    bool running = true;

    while (running) {
        /* 1. Process X11 Window Events (Mouse Tabs + Keyboard) */
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == wm_delete) {
                running = false;
            } else if (ev.type == ConfigureNotify) {
                if (ev.xconfigure.width > 64 && ev.xconfigure.height > 64) {
                    win_w = ev.xconfigure.width;
                    win_h = ev.xconfigure.height;
                }
            } else if (ev.type == KeyPress) {
                KeySym ks = XLookupKeysym(&ev.xkey, 0);
                if (ks == XK_Escape || ks == XK_q || ks == XK_Q) {
                    running = false;
                } else if (ks == XK_1) { suite_running = false; mode = MODE_GPU; }
                else if (ks == XK_2)   { suite_running = false; mode = MODE_CPU_1C; }
                else if (ks == XK_3)   { suite_running = false; mode = MODE_CPU_MC; }
                else if (ks == XK_4)   { suite_running = false; mode = MODE_NPU; }
                else if (ks == XK_5 || ks == XK_a || ks == XK_A) {
                    suite_running = true;
                    suite_stage = 0;
                    mode = MODE_GPU;
                    suite_stage_t0 = now_sec();
                    suite_frames = 0;
                    suite_npu_ms_sum = 0.0;
                    stage_ft_n = 0;
                } else if (ks == XK_Right || ks == XK_space || ks == XK_Tab) {
                    suite_running = false;
                    mode = (mode + 1) % 5;
                } else if (ks == XK_Left) {
                    suite_running = false;
                    mode = (mode + 4) % 5;
                } else if (ks == XK_f || ks == XK_F) {
                    fullscreen = !fullscreen;
                    Atom wm_state = XInternAtom(dpy, "_NET_WM_STATE", False);
                    Atom wm_fs    = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
                    XEvent xev;
                    memset(&xev, 0, sizeof(xev));
                    xev.type = ClientMessage;
                    xev.xclient.window = win;
                    xev.xclient.message_type = wm_state;
                    xev.xclient.format = 32;
                    xev.xclient.data.l[0] = fullscreen ? 1 : 0;
                    xev.xclient.data.l[1] = (long)wm_fs;
                    XSendEvent(dpy, RootWindow(dpy, scr), False,
                               SubstructureRedirectMask | SubstructureNotifyMask, &xev);
                }
            } else if (ev.type == ButtonPress && ev.xbutton.button == Button1) {
                int mx = ev.xbutton.x;
                int my = ev.xbutton.y;
                int top_h = (win_h < 300) ? 24 : 32;
                if (my <= top_h + 4) {
                    int tab_w = win_w / 5;
                    int clicked = mx / (tab_w > 0 ? tab_w : 1);
                    if (clicked >= 0 && clicked <= 3) {
                        suite_running = false;
                        mode = clicked;
                    } else if (clicked >= 4) {
                        suite_running = true;
                        suite_stage = 0;
                        mode = MODE_GPU;
                        suite_stage_t0 = now_sec();
                        suite_frames = 0;
                        suite_npu_ms_sum = 0.0;
                        stage_ft_n = 0;
                    }
                }
            }
        }
        if (!running) break;

        /* 2. Resize XShm / XImage framebuffer if window geometry changed */
        if (!fb || fb_w != win_w || fb_h != win_h) {
            if (ximg) {
                if (use_shm) {
                    XShmDetach(dpy, &shminfo);
                    XDestroyImage(ximg);
                    shmdt(shminfo.shmaddr);
                    shmctl(shminfo.shmid, IPC_RMID, 0);
                } else {
                    XDestroyImage(ximg);
                }
                ximg = NULL; fb = NULL;
            }
            fb_w = win_w; fb_h = win_h;
            if (use_shm) {
                ximg = XShmCreateImage(dpy, DefaultVisual(dpy, scr), (unsigned)DefaultDepth(dpy, scr),
                                       ZPixmap, NULL, &shminfo, (unsigned)fb_w, (unsigned)fb_h);
                if (ximg) {
                    shminfo.shmid = shmget(IPC_PRIVATE, (size_t)ximg->bytes_per_line * (size_t)ximg->height, IPC_CREAT | 0600);
                    if (shminfo.shmid >= 0) {
                        shminfo.shmaddr = ximg->data = shmat(shminfo.shmid, NULL, 0);
                        shminfo.readOnly = False;
                        XShmAttach(dpy, &shminfo);
                        XSync(dpy, False);
                        fb = (uint32_t *)ximg->data;
                    } else {
                        XDestroyImage(ximg);
                        ximg = NULL;
                        use_shm = false;
                    }
                } else {
                    use_shm = false;
                }
            }
            if (!use_shm) {
                fb = malloc((size_t)fb_w * (size_t)fb_h * sizeof(uint32_t));
                ximg = XCreateImage(dpy, DefaultVisual(dpy, scr), (unsigned)DefaultDepth(dpy, scr),
                                    ZPixmap, 0, (char *)fb, (unsigned)fb_w, (unsigned)fb_h, 32, 0);
            }
        }

        /* 3. Layout regions: Top Tab Bar, Central Visual Viewport, Bottom Telemetry HUD */
        bool compact = (fb_w < 340 || fb_h < 300);
        int top_h = compact ? 22 : 32;
        int hud_h = compact ? 48 : 88;
        int vp_y  = top_h;
        int vp_h  = fb_h - top_h - hud_h;
        if (vp_h < 64) vp_h = 64;
        int vp_w  = fb_w;

        /* Internal benchmark render resolution fixed at 384x288 for apples-to-apples FPS across window sizes */
        int ren_w = 384;
        int ren_h = 288;
        if (ren_w * ren_h > scene_cap) {
            free(scene_buf);
            scene_cap = ren_w * ren_h;
            scene_buf = malloc((size_t)scene_cap * sizeof(uint32_t));
        }

        double t_frame0 = now_sec();
        float anim_t = (float)(t_frame0 - t_boot);

        /* 4. Execute Active Hardware Engine Workload */
        if (mode == MODE_GPU) {
            render_gpu_raytrace(&gpu, scene_buf, ren_w, ren_h, anim_t);
        } else if (mode == MODE_CPU_1C) {
            render_cpu_raytrace(scene_buf, ren_w, ren_h, anim_t, 1);
        } else if (mode == MODE_CPU_MC) {
            render_cpu_raytrace(scene_buf, ren_w, ren_h, anim_t, n_cores);
        } else if (mode == MODE_NPU) {
            render_npu_vision(&npu, scene_buf, ren_w, ren_h, anim_t);
        }

        /* Blit scene_buf into window viewport (or render Summary Scoreboard if MODE_RESULTS) */
        if (mode != MODE_RESULTS) {
            #pragma omp parallel for schedule(static)
            for (int y = 0; y < vp_h; y++) {
                int sy = (y * ren_h) / vp_h;
                const uint32_t *srow = scene_buf + sy * ren_w;
                uint32_t *drow = fb + (vp_y + y) * fb_w;
                for (int x = 0; x < vp_w; x++)
                    drow[x] = srow[(x * ren_w) / vp_w];
            }
        } else {
            /* Render Side-by-Side 4-Engine Comparison Scoreboard */
            fill_rect(fb, fb_w, fb_h, 0, vp_y, vp_w, vp_h, rgb_u32(13, 17, 26));
            draw_text(fb, fb_w, fb_h, 12, vp_y + 10, "BENCHMARK SCOREBOARD (384x288 RT + 640x640 NPU)", 1, rgb_u32(255, 168, 40));

            const char *names[4] = {
                "GPU  PowerVR BXM-4-64",
                "CPU  Single-Core (1T)",
                "CPU  Multi-Core  (8T)",
                "NPU  VIPLite YOLOv5  "
            };
            const uint32_t bcols[4] = {
                rgb_u32(32, 196, 255),
                rgb_u32(255, 142, 24),
                rgb_u32(60, 232, 128),
                rgb_u32(204, 112, 255)
            };

            double max_fps = 10.0;
            for (int i = 0; i < 4; i++)
                if (results[i].tested && results[i].avg_fps > max_fps)
                    max_fps = results[i].avg_fps;

            int row_step = (vp_h - 44) / 4;
            if (row_step > 56) row_step = 56;
            for (int i = 0; i < 4; i++) {
                int ry = vp_y + 30 + i * row_step;
                draw_text(fb, fb_w, fb_h, 12, ry, names[i], 1, rgb_u32(225, 232, 242));

                char val[64];
                if (results[i].tested) {
                    if (i == MODE_NPU && results[i].pure_hw_fps > 0.0)
                        snprintf(val, sizeof(val), "%.1f FPS (NPU %.1f FPS | %.1f ms)",
                                 results[i].avg_fps, results[i].pure_hw_fps, results[i].avg_ms);
                    else
                        snprintf(val, sizeof(val), "%.1f FPS (1%%Low %.1f | %.1f ms)",
                                 results[i].avg_fps, results[i].low1_fps, results[i].avg_ms);
                } else {
                    snprintf(val, sizeof(val), "Click [RUN ALL] to measure");
                }
                draw_text(fb, fb_w, fb_h, 12, ry + 11, val, 1, bcols[i]);

                int bar_max_w = fb_w - 24;
                int bar_h = (row_step >= 44) ? 12 : 7;
                fill_rect(fb, fb_w, fb_h, 12, ry + 22, bar_max_w, bar_h, rgb_u32(28, 35, 48));
                if (results[i].tested) {
                    int bw = (int)((results[i].avg_fps / max_fps) * (double)bar_max_w);
                    if (bw < 4) bw = 4;
                    fill_rect(fb, fb_w, fb_h, 12, ry + 22, bw, bar_h, bcols[i]);
                }
            }

            if (results[MODE_CPU_1C].tested && results[MODE_CPU_MC].tested && results[MODE_CPU_1C].avg_fps > 0.1) {
                char sc[80];
                snprintf(sc, sizeof(sc), "Multi-Core Scaling (%dT / 1T): %.2fx speedup",
                         n_cores, results[MODE_CPU_MC].avg_fps / results[MODE_CPU_1C].avg_fps);
                draw_text(fb, fb_w, fb_h, 12, vp_y + vp_h - 16, sc, 1, rgb_u32(120, 240, 170));
            }
        }

        /* 5. Measure Frame Timing & Update Automated Suite State */
        double t_now = now_sec();
        double dt = t_now - t_prev;
        t_prev = t_now;
        if (dt < 1e-5) dt = 1e-5;
        double inst_fps = 1.0 / dt;
        double inst_ms  = (t_now - t_frame0) * 1000.0;

        smooth_fps = (smooth_fps <= 0.1) ? inst_fps : (smooth_fps * 0.88 + inst_fps * 0.12);
        smooth_ms  = (smooth_ms  <= 0.01) ? inst_ms : (smooth_ms  * 0.88 + inst_ms  * 0.12);
        fps_hist[hist_idx] = inst_fps;
        hist_idx = (hist_idx + 1) % HIST_LEN;

        if (suite_running && mode >= MODE_GPU && mode <= MODE_NPU) {
            double elapsed = t_now - suite_stage_t0;
            /* Ignore first 0.25s warmup per stage */
            if (elapsed > 0.25) {
                suite_frames++;
                if (stage_ft_n < 2048) stage_ft[stage_ft_n++] = dt;
                if (mode == MODE_NPU) suite_npu_ms_sum += npu.last_npu_ms;
            }
            /* Progress bar at top of viewport */
            int pw = (int)((elapsed / STAGE_DURATION_SEC) * (double)fb_w);
            if (pw > fb_w) pw = fb_w;
            fill_rect(fb, fb_w, fb_h, 0, vp_y, fb_w, 4, rgb_u32(25, 32, 44));
            fill_rect(fb, fb_w, fb_h, 0, vp_y, pw, 4, rgb_u32(255, 160, 20));

            if (elapsed >= STAGE_DURATION_SEC) {
                double meas_dur = elapsed - 0.25;
                if (meas_dur < 0.1) meas_dur = 0.1;
                results[mode].tested  = true;
                results[mode].avg_fps = (double)suite_frames / meas_dur;
                results[mode].avg_ms  = 1000.0 / (results[mode].avg_fps > 0.01 ? results[mode].avg_fps : 1.0);

                /* Compute 1% worst frame time -> 1% Low FPS */
                double worst_dt = dt;
                for (int i = 0; i < stage_ft_n; i++)
                    if (stage_ft[i] > worst_dt) worst_dt = stage_ft[i];
                results[mode].low1_fps = 1.0 / worst_dt;

                if (mode == MODE_NPU && suite_frames > 0) {
                    double avg_npu_ms = suite_npu_ms_sum / (double)suite_frames;
                    results[mode].pure_hw_fps = (avg_npu_ms > 0.01) ? (1000.0 / avg_npu_ms) : results[mode].avg_fps;
                }

                const char *snames[4] = {"GPU (PowerVR OpenCL)", "CPU Single-Core (1T)", "CPU Multi-Core (8T)", "NPU (VIPLite YOLOv5)"};
                if (mode == MODE_NPU)
                    printf("  [RESULT] %-22s : %6.2f FPS (Pure NPU: %6.2f FPS | %.2f ms)\n",
                           snames[mode], results[mode].avg_fps, results[mode].pure_hw_fps, results[mode].avg_ms);
                else
                    printf("  [RESULT] %-22s : %6.2f FPS (1%% Low: %6.2f FPS | %.2f ms)\n",
                           snames[mode], results[mode].avg_fps, results[mode].low1_fps, results[mode].avg_ms);
                fflush(stdout);

                suite_stage++;
                if (suite_stage < 4) {
                    mode = suite_stage;
                    suite_stage_t0 = t_now;
                    suite_frames = 0;
                    suite_npu_ms_sum = 0.0;
                    stage_ft_n = 0;
                    smooth_fps = 0.0;
                } else {
                    suite_running = false;
                    mode = MODE_RESULTS;
                    if (results[MODE_CPU_1C].avg_fps > 0.1)
                        printf("  [SCALING] CPU %d-Core vs 1-Core : %.2fx\n",
                               n_cores, results[MODE_CPU_MC].avg_fps / results[MODE_CPU_1C].avg_fps);
                    fflush(stdout);
                    if (auto_exit_after)
                        running = false;
                }
            }
        }

        /* 6. Draw Top Interactive Mode Selector Bar */
        fill_rect(fb, fb_w, fb_h, 0, 0, fb_w, top_h, rgb_u32(16, 21, 32));
        const char *tabs_full[5]  = {"1:GPU", "2:1-CORE", "3:8-CORE", "4:NPU", "RUN ALL"};
        const char *tabs_short[5] = {"GPU", "1C", "8C", "NPU", "ALL"};
        const uint32_t tab_cols[5] = {
            rgb_u32(32, 180, 255), rgb_u32(255, 136, 24),
            rgb_u32(48, 216, 120), rgb_u32(192, 96, 255), rgb_u32(255, 196, 36)
        };
        int tab_w = fb_w / 5;
        for (int i = 0; i < 5; i++) {
            int tx = i * tab_w;
            int tw = (i == 4) ? (fb_w - tx) : (tab_w - 2);
            bool active = (i == mode) || (i == 4 && suite_running);
            fill_rect(fb, fb_w, fb_h, tx, 2, tw, top_h - 4,
                      active ? tab_cols[i] : rgb_u32(28, 36, 52));
            const char *lbl = compact ? tabs_short[i] : tabs_full[i];
            int lx = tx + (tw - (int)strlen(lbl) * 8) / 2;
            int ly = (top_h - 8) / 2;
            draw_text(fb, fb_w, fb_h, lx < tx + 2 ? tx + 2 : lx, ly, lbl, 1,
                      active ? rgb_u32(10, 14, 20) : rgb_u32(210, 220, 235));
        }

        /* 7. Draw Bottom Real-Time Telemetry HUD + 120-Frame Sparkline */
        int hy = fb_h - hud_h;
        fill_rect(fb, fb_w, fb_h, 0, hy, fb_w, hud_h, rgb_u32(11, 15, 23));
        fill_rect(fb, fb_w, fb_h, 0, hy, fb_w, 2, tab_cols[mode < 5 ? mode : 0]);

        char fps_str[32];
        snprintf(fps_str, sizeof(fps_str), "%.1f FPS", smooth_fps);
        draw_text(fb, fb_w, fb_h, 10, hy + (compact ? 6 : 10), fps_str, compact ? 2 : 3,
                  tab_cols[mode < 5 ? mode : 0]);

        char sub1[96], sub2[96];
        if (mode == MODE_GPU) {
            snprintf(sub1, sizeof(sub1), "GPU: %.40s", gpu_ok ? gpu.dev_name : "Fallback");
            snprintf(sub2, sizeof(sub2), "OpenCL 3D Raytrace | %.2f ms/f", smooth_ms);
        } else if (mode == MODE_CPU_1C) {
            snprintf(sub1, sizeof(sub1), "CPU Single-Core (1 Thread)");
            snprintf(sub2, sizeof(sub2), "ARMv9 3D Raytrace  | %.2f ms/f", smooth_ms);
        } else if (mode == MODE_CPU_MC) {
            double mult = (results[MODE_CPU_1C].tested && results[MODE_CPU_1C].avg_fps > 0.1)
                          ? (smooth_fps / results[MODE_CPU_1C].avg_fps) : 0.0;
            snprintf(sub1, sizeof(sub1), "CPU Multi-Core (%d Threads OpenMP)", n_cores);
            if (mult > 0.1)
                snprintf(sub2, sizeof(sub2), "%.2fx vs 1-Core | %.2f ms/f", mult, smooth_ms);
            else
                snprintf(sub2, sizeof(sub2), "ARMv9 8T Raytrace  | %.2f ms/f", smooth_ms);
        } else if (mode == MODE_NPU) {
            double pure_npu_fps = (npu.last_npu_ms > 0.05) ? (1000.0 / npu.last_npu_ms) : 0.0;
            snprintf(sub1, sizeof(sub1), "NPU YOLOv5 640x640 (%d objects)", npu.det_count);
            snprintf(sub2, sizeof(sub2), "NPU HW: %.1f FPS (%.1f ms)", pure_npu_fps, npu.last_npu_ms);
        } else {
            snprintf(sub1, sizeof(sub1), "4-Engine Suite Complete!");
            snprintf(sub2, sizeof(sub2), "Click any tab [1..4] or [RUN ALL]");
        }

        if (!compact) {
            draw_text(fb, fb_w, fb_h, 10, hy + 44, sub1, 1, rgb_u32(228, 234, 244));
            draw_text(fb, fb_w, fb_h, 10, hy + 58, sub2, 1, rgb_u32(150, 165, 185));

            /* Live 120-frame FPS sparkline on right half of HUD */
            int gx = fb_w / 2 + 12;
            int gw = fb_w - gx - 10;
            int gy = hy + 10;
            int gh = hud_h - 20;
            if (gw >= 80 && gh >= 30) {
                fill_rect(fb, fb_w, fb_h, gx, gy, gw, gh, rgb_u32(18, 24, 36));
                stroke_rect(fb, fb_w, fb_h, gx, gy, gw, gh, 1, rgb_u32(38, 48, 68));
                double peak = 30.0;
                for (int i = 0; i < HIST_LEN; i++)
                    if (fps_hist[i] > peak) peak = fps_hist[i];
                uint32_t gcol = tab_cols[mode < 5 ? mode : 0];
                for (int x = 2; x < gw - 2; x++) {
                    int hi = (hist_idx + (x * HIST_LEN) / gw) % HIST_LEN;
                    int bh = (int)((fps_hist[hi] / peak) * (double)(gh - 6));
                    if (bh > 0)
                        fill_rect(fb, fb_w, fb_h, gx + x, gy + gh - 2 - bh, 1, bh, gcol);
                }
            }
        } else {
            draw_text(fb, fb_w, fb_h, 10, hy + 28, sub2, 1, rgb_u32(190, 205, 225));
        }

        /* 8. Present Framebuffer via Zero-Copy XShm or XPutImage */
        if (use_shm)
            XShmPutImage(dpy, win, gc, ximg, 0, 0, 0, 0, (unsigned)fb_w, (unsigned)fb_h, False);
        else
            XPutImage(dpy, win, gc, ximg, 0, 0, 0, 0, (unsigned)fb_w, (unsigned)fb_h);
        XFlush(dpy);

        if (mode == MODE_RESULTS)
            usleep(33000); /* Idle scoreboard at 30 Hz so CPU rests at ~0% after bench */
    }

    /* Cleanup */
    if (ximg) {
        if (use_shm) {
            XShmDetach(dpy, &shminfo);
            XDestroyImage(ximg);
            shmdt(shminfo.shmaddr);
            shmctl(shminfo.shmid, IPC_RMID, 0);
        } else {
            XDestroyImage(ximg);
        }
    }
    free(scene_buf);
    if (npu_ok) {
        npu.awnn_destroy(npu.ctx);
        npu.awnn_uninit();
        free(npu.src_rgb);
        free(npu.nchw_buf);
        free(npu.vis_rgb_640);
    }
    if (gpu_ok) {
        if (gpu.out_buf) gpu.clReleaseMemObject(gpu.out_buf);
        gpu.clReleaseKernel(gpu.kern);
        gpu.clReleaseProgram(gpu.prog);
        gpu.clReleaseCommandQueue(gpu.queue);
        gpu.clReleaseContext(gpu.ctx);
    }
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return 0;
}
