// SPDX-License-Identifier: GPL-3.0-only
/* Fosfene: a standalone video synth for the M5Stack CardputerZero.
 * Draws at 160x85 in 256 colours and doubles it onto /dev/fb0 (320x170 RGB565).
 * The microphone is only analysed, never recorded; M really stops the capture.
 *
 * Options: --grab         take the keyboard exclusively (testing over SSH with the launcher open)
 *          --input FILE   read the keys from another device or a fifo
 *          --seconds N    quit by itself after N seconds
 *          --stats        speed and levels on stderr every 2 seconds
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <math.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "font.h"

#define W 160
#define H 85
#define SW 320
#define SH 170
#define RATE 16000
#define N 512
#define FPS 30
#define PI 3.14159265f
#define BANDS 16
#define PANIC 3.0 /* seconds to hold BACKSPACE */

static volatile sig_atomic_t quit;
static void on_signal(int s) { (void)s; quit = 1; }

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}
static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

/* ---------- microphone ---------- */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct { float bass, mid, high, rms; int beats; double t; float wave[W], spec[BANDS]; } shared;
static pid_t mic_pid;
static void *mic_thread(void *arg);

static void mic_stop(void) {
    if (mic_pid > 0) { kill(mic_pid, SIGTERM); waitpid(mic_pid, NULL, 0); }
    mic_pid = 0;
}
static void mic_start(void) {
    int p[2];
    pthread_t th;
    if (pipe2(p, O_CLOEXEC)) return;
    pid_t parent = getpid();
    mic_pid = fork();
    if (mic_pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(1);
        dup2(p[1], 1);
        execlp("arecord", "arecord", "-q", "-t", "raw", "-f", "S16_LE", "-r", "16000",
               "-c", "1", "--buffer-time=120000", (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (mic_pid < 0 || pthread_create(&th, NULL, mic_thread, (void *)(intptr_t)p[0])) {
        close(p[0]);
        mic_stop();
        return;
    }
    pthread_detach(th);
}

static void fft(float *re, float *im) {
    for (int i = 1, j = 0; i < N; i++) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; }
    }
    for (int len = 2; len <= N; len <<= 1) {
        float a = -2 * PI / len, wr = cosf(a), wi = sinf(a);
        for (int i = 0; i < N; i += len) {
            float cr = 1, ci = 0;
            for (int k = i; k < i + len / 2; k++) {
                int m = k + len / 2;
                float xr = re[m] * cr - im[m] * ci, xi = re[m] * ci + im[m] * cr;
                re[m] = re[k] - xr; im[m] = im[k] - xi;
                re[k] += xr; im[k] += xi;
                float n = cr * wr - ci * wi;
                ci = cr * wi + ci * wr; cr = n;
            }
        }
    }
}

static void *mic_thread(void *arg) {
    int fd = (intptr_t)arg;
    int16_t pcm[N];
    float re[N], im[N];
    static const uint8_t edge[BANDS + 1] = {2, 3, 4, 5, 6, 8, 11, 15, 20, 27, 36, 47, 63, 84, 112, 150, 200};
    float peak[3] = {0}, speak[BANDS] = {0}, spec[BANDS], avg = 0;
    double last_beat = 0;
    while (!quit) {
        size_t got = 0;
        while (got < sizeof pcm) {
            ssize_t r = read(fd, (char *)pcm + got, sizeof pcm - got);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { close(fd); return NULL; } /* shared.t goes stale: the internal beat takes over */
            got += r;
        }
        float mean = 0, e = 0, band[3] = {0};
        for (int i = 0; i < N; i++) mean += pcm[i];
        mean /= N;
        for (int i = 0; i < N; i++) {
            float s = pcm[i] - mean;
            e += s * s;
            re[i] = s * (0.5f - 0.5f * cosf(2 * PI * i / N));
            im[i] = 0;
        }
        e = sqrtf(e / N);
        fft(re, im);
        for (int k = 2; k < 220; k++) { /* 31 Hz per bin */
            float m = sqrtf(re[k] * re[k] + im[k] * im[k]) / N;
            int b = k < 8 ? 0 : k < 64 ? 1 : 2;
            band[b] += m * m;
        }
        for (int b = 0; b < 3; b++) { /* automatic gain */
            band[b] = sqrtf(band[b]);
            peak[b] = fmaxf(fmaxf(band[b], peak[b] * 0.996f), 8);
            band[b] /= peak[b];
        }
        float top = 4;
        for (int b = 0; b < BANDS; b++) {
            float m = 0;
            for (int k = edge[b]; k < edge[b + 1]; k++) m += re[k] * re[k] + im[k] * im[k];
            spec[b] = sqrtf(m) / N;
            speak[b] = fmaxf(spec[b], speak[b] * 0.996f);
            top = fmaxf(top, speak[b]);
        }
        for (int b = 0; b < BANDS; b++) spec[b] /= fmaxf(speak[b], top * .1f);
        double t = now();
        int beat = band[0] > 0.45f && band[0] > avg * 1.5f && t - last_beat > 0.25;
        if (beat) last_beat = t;
        avg += (band[0] - avg) * 0.06f;
        pthread_mutex_lock(&lock);
        shared.bass = band[0]; shared.mid = band[1]; shared.high = band[2];
        shared.rms = e; shared.beats += beat; shared.t = t;
        for (int i = 0; i < W; i++) shared.wave[i] = pcm[i * 3] - mean;
        memcpy(shared.spec, spec, sizeof spec);
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

/* ---------- tilt ---------- */
static volatile float acc[3];
static volatile int acc_ok;

static int iio_open(const char *file) {
    char p[128], name[32];
    for (int i = 0; i < 8; i++) {
        snprintf(p, sizeof p, "/sys/bus/iio/devices/iio:device%d/name", i);
        int f = open(p, O_RDONLY | O_CLOEXEC);
        if (f < 0) continue;
        ssize_t n = read(f, name, sizeof name - 1);
        close(f);
        if (n < 6 || strncmp(name, "bmi270", 6)) continue;
        snprintf(p, sizeof p, "/sys/bus/iio/devices/iio:device%d/%s", i, file);
        return open(p, O_RDONLY | O_CLOEXEC);
    }
    return -1;
}
static int iio_read(int f, float *v) {
    char b[32];
    ssize_t n = pread(f, b, sizeof b - 1, 0);
    if (n <= 0) return 0;
    b[n] = 0;
    *v = atof(b);
    return 1;
}
static void *imu_thread(void *arg) {
    (void)arg;
    int s = iio_open("in_accel_scale");
    int f[3] = {iio_open("in_accel_x_raw"), iio_open("in_accel_y_raw"), iio_open("in_accel_z_raw")};
    float k, v;
    if (s < 0 || f[0] < 0 || f[1] < 0 || f[2] < 0 || !iio_read(s, &k)) return NULL;
    close(s);
    while (!quit) {
        int ok = 1;
        for (int i = 0; i < 3; i++) {
            if (iio_read(f[i], &v)) acc[i] = v * k / 9.81f;
            else ok = 0;
        }
        acc_ok = ok;
        usleep(ok ? 40000 : 500000);
    }
    return NULL;
}

/* ---------- picture ---------- */
/* Two layers: the one on show, and during a transition the one that is leaving */
static uint8_t pic[2][H][W], fx_out[2][H][W], prev[H][W];
static int top; /* the layer on show */
static uint8_t (*cur)[W] = pic[0]; /* what the scene is drawing on */
static uint16_t screen[SH][SW], saved[SH][SW], pal[2][256];
static uint32_t stops[5]; /* the palette on show */
static int8_t sn[256];
static float fsin[1024]; /* 1024 steps a turn */
static uint16_t lut_f[SH][SW]; /* the angle, 65536 a turn */
static uint8_t lut_r[SH][SW], lut_a[SH][SW], lut_d[SH][SW]; /* distance, angle, depth */

static const char *pal_name[] = {"NEON", "LAVA", "ICE", "ACID", "PHOSPHOR"};
#define NPAL 5
static const uint32_t pal_stop[NPAL][5] = {
    {0x05000f, 0x3b0a8c, 0xe0218a, 0x22d3ee, 0xffffff},
    {0x080000, 0x7a0c0c, 0xf0480c, 0xffc21f, 0xfffbe0},
    {0x00040c, 0x063a78, 0x1597c9, 0x9be8f0, 0xffffff},
    {0x060010, 0x6a00c8, 0x00b060, 0xd8ff1a, 0xffffff},
    {0x000300, 0x003c10, 0x00902c, 0x50ff70, 0xeaffea},
};
static void make_palette(const uint32_t *stop) {
    memmove(stops, stop, sizeof stops);
    for (int i = 0; i < 256; i++) {
        int s = i / 64, f = i % 64, c[3];
        for (int k = 0; k < 3; k++) {
            int a = stop[s] >> (16 - 8 * k) & 255, b = stop[s + 1] >> (16 - 8 * k) & 255;
            c[k] = a + (b - a) * f / 63;
        }
        pal[top][i] = (c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3;
    }
}
static void random_palette(void) { /* any hues, but always from dark to light so the scenes keep their shape */
    static const float light[5] = {.015f, .13f, .38f, .70f, .96f};
    static float hue;
    uint32_t stop[5];
    hue += .15f + .7f * rand() / RAND_MAX; /* never close to the last one */
    for (int i = 0; i < 5; i++) {
        float h = hue + (i ? (float)rand() / RAND_MAX : 0), c[3], l = 0;
        for (int k = 0; k < 3; k++) {
            float d = h + (3 - k) % 3 / 3.0f;
            c[k] = clampf(fabsf((d - floorf(d)) * 6 - 3) - 1, 0, 1);
            l += c[k] * (k == 0 ? .30f : k == 1 ? .59f : .11f);
        }
        stop[i] = 0;
        for (int k = 0; k < 3; k++) { /* reach the wanted lightness: darken, or mix with white */
            float v = l > light[i] ? c[k] * light[i] / l : c[k] + (1 - c[k]) * (light[i] - l) / (1 - l);
            stop[i] = stop[i] << 8 | (uint32_t)(v * 255);
        }
    }
    make_palette(stop);
}
static void make_tables(void) {
    for (int i = 0; i < 256; i++) sn[i] = lrintf(127 * sinf(i * 2 * PI / 256));
    for (int i = 0; i < 1024; i++) fsin[i] = sinf(i * 2 * PI / 1024);
    for (int y = 0; y < SH; y++)
        for (int x = 0; x < SW; x++) {
            float dx = x - W + .5f, dy = y - H + .5f, r = sqrtf(dx * dx + dy * dy);
            lut_r[y][x] = r * 1.4f;
            lut_a[y][x] = (int)(atan2f(dy, dx) * 128 / PI) & 255;
            lut_f[y][x] = (int)(atan2f(dy, dx) * 32768 / PI) & 65535;
            lut_d[y][x] = fminf(255, 2600 / (r + 4));
        }
}

typedef struct { float bass, mid, high, kick, t, dt, tx, ty; float wave[W], spec[BANDS]; } Frame;

static void scene_plasma(const Frame *f) {
    int t1 = f->t * 40, t2 = f->t * 27, t3 = f->t * 61;
    int ox = W / 2 + f->tx * 70, oy = H / 2 + f->ty * 38;
    int warp = 2 + f->bass * 5, lift = f->kick * 60, grain = f->high * 40;
    for (int y = 0; y < H; y++) {
        int sy = sn[(y * 3 + t2) & 255];
        for (int x = 0; x < W; x++) {
            int r = lut_r[y + H - oy][x + W - ox];
            int v = sn[(x * 2 + t1 + (sy >> 2)) & 255] + sy + sn[((x + y) * 2 - t2) & 255]
                  + sn[(r * warp / 2 - t3) & 255];
            v = 118 + v / 4 + lift;
            if (grain > 14) v += (rand() & 31) * grain >> 5;
            cur[y][x] = v > 255 ? 255 : v < 0 ? 0 : v;
        }
    }
}
static void scene_tunnel(const Frame *f) {
    int go = f->t * 55, spin = f->t * 14;
    int ox = W / 2 + f->tx * 75, oy = H / 2 + f->ty * 40;
    int glow = 150 + f->bass * 105, ring = f->kick * 110;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int d = lut_d[y + H - oy][x + W - ox], a = lut_a[y + H - oy][x + W - ox], r = lut_r[y + H - oy][x + W - ox];
            int tex = ((d + go) & 32 ? 190 : 70) + (sn[(a * 4 + spin + d) & 255] >> 1);
            int shade = r * 4 > 255 ? 255 : r * 4;
            int v = (tex * shade >> 8) * glow >> 8;
            if (((d * 2 + go) & 63) < 8) v += ring;
            cur[y][x] = v > 255 ? 255 : v < 0 ? 0 : v;
        }
}
static void plot(int x, int y, int v) {
    if (x >= 0 && y >= 0 && x < W && y < H && cur[y][x] < v) cur[y][x] = v;
}
static void scene_echo(const Frame *f) {
    memcpy(prev, cur, sizeof prev);
    float zoom = 0.955f - f->kick * 0.05f, rot = 0.025f * sinf(f->t * .4f) + f->tx * .06f;
    int c = cosf(rot) * zoom * 65536, s = sinf(rot) * zoom * 65536;
    for (int y = 0; y < H; y++) {
        int u = -W / 2 * c - (y - H / 2) * s + (W / 2 << 16);
        int v = -W / 2 * s + (y - H / 2) * c + (H / 2 << 16) - (int)(f->ty * 120000);
        for (int x = 0; x < W; x++, u += c, v += s) {
            int px = u >> 16, py = v >> 16;
            int q = 0;
            if (px >= 0 && py >= 0 && px < W - 1 && py < H - 1) { /* bilinear */
                int fx = u >> 8 & 255, fy = v >> 8 & 255;
                int a = prev[py][px] * (256 - fx) + prev[py][px + 1] * fx;
                int b = prev[py + 1][px] * (256 - fx) + prev[py + 1][px + 1] * fx;
                q = (a * (256 - fy) + b * fy) >> 16;
            }
            cur[y][x] = q > 3 ? q - 3 : 0;
        }
    }
    float base = 11 + f->bass * 13, lx = 0, ly = 0;
    for (int i = 0; i <= W; i++) { /* ring bent by the waveform */
        float a = i * 2 * PI / W + f->t * .3f, r = base + f->wave[i % W] * 12;
        float x = W / 2 + cosf(a) * r * 1.25f, y = H / 2 + sinf(a) * r;
        if (i) {
            int n = 1 + fmaxf(fabsf(x - lx), fabsf(y - ly));
            for (int k = 0; k < n; k++)
                plot(lx + (x - lx) * k / n, ly + (y - ly) * k / n, 205 + f->kick * 50);
        }
        lx = x; ly = y;
    }
    for (int i = 0; i < (int)(f->high * 8); i++) plot(rand() % W, rand() % H, 255);
}

static float rnd(void) { return rand() / (RAND_MAX + 1.0f); }
static uint8_t byte(float v) { return v <= 0 ? 0 : v >= 255 ? 255 : v; }

static void scene_stars(const Frame *f) {
    static struct { float x, y, z; } st[220];
    float speed = f->dt * (.22f + f->bass * .35f + f->kick * 1.1f);
    float ox = W / 2 + f->tx * 70, oy = H / 2 + f->ty * 38;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) cur[y][x] = cur[y][x] * 3 / 5;
    for (int i = 0; i < 220; i++) {
        if (st[i].z <= .04f) { st[i].x = rnd() * 2 - 1; st[i].y = rnd() * 2 - 1; st[i].z = .1f + rnd() * .9f; }
        float z0 = st[i].z, z1 = z0 - speed;
        if (z1 <= .04f) { st[i].z = 0; continue; }
        float x0 = ox + st[i].x * 60 / z0, y0 = oy + st[i].y * 60 / z0;
        float x1 = ox + st[i].x * 60 / z1, y1 = oy + st[i].y * 60 / z1;
        int v = byte(70 + (1 - z1) * 190), n = 1 + fminf(60, fmaxf(fabsf(x1 - x0), fabsf(y1 - y0)));
        st[i].z = z1;
        if (x1 < -20 || x1 > W + 20 || y1 < -20 || y1 > H + 20) { st[i].z = 0; continue; }
        for (int k = 0; k <= n; k++) plot(x0 + (x1 - x0) * k / n, y0 + (y1 - y0) * k / n, v * (k + n) / (2 * n));
        if (z1 < .3f) { plot(x1 + 1, y1, v); plot(x1, y1 + 1, v); plot(x1 + 1, y1 + 1, v); }
    }
}
static void scene_fire(const Frame *f) {
    static uint8_t heat[H + 1][W];
    static float ember[W / 4], goal[W / 4];
    static float level; /* follows the beat smoothly: a jump here would climb the screen as a line */
    level += (f->bass * .6f + f->kick * .4f - level) * .25f;
    float cool = 3.1f + f->ty * 2 - level * 1.7f;
    if (cool < 1) cool = 1;
    for (int step = 0; step < 2; step++) { /* the flames rise two rows a frame */
        for (int i = 0; i < W / 4; i++) { /* embers glow and fade slowly, so each feeds a tongue of flame */
            if (rnd() < .07f) goal[i] = rnd() < .55f ? .75f + rnd() * .25f : rnd() * .3f;
            ember[i] += (goal[i] - ember[i]) * .2f;
        }
        for (int x = 0; x < W; x++) {
            float p = x / 4.0f, w = p - (int)p, e = ember[x / 4] * (1 - w) + ember[(x / 4 + 1) % (W / 4)] * w;
            heat[H][x] = byte(255 * e * clampf(1.5f - fabsf(x - W / 2 - f->tx * 60) / 62, 0, 1));
        }
        for (int y = 0; y < H; y++) {
            int sway = sn[(int)(y * 4 + f->t * 190) & 255] + (int)(f->tx * 220);
            for (int x = 0; x < W; x++) { /* 1/256 of a pixel */
                int o = x * 256 + sway + sn[(int)(x * 5 - y * 7 + f->t * 260) & 255] * 3 / 2;
                int a = o >> 8, w = o & 255;
                if (a < 1 || a > W - 3) { heat[y][x] = 0; continue; }
                const uint8_t *q = &heat[y + 1][a];
                int v = ((q[0] * 6 + q[-1]) * (256 - w) + (q[1] * 6 + q[2]) * w) / 1792;
                v -= (int)(cool + rnd());
                heat[y][x] = v < 0 ? 0 : v;
            }
        }
    }
    memcpy(cur, heat, W * H);
}
static void scene_kaleido(const Frame *f) {
    const int sector = 65536 / 6;
    int turn = (int)(f->t * 2600) & 65535;
    float ox = f->tx * 40, oy = f->ty * 40, zoom = 1.5f - f->bass * .25f - f->kick * .2f;
    int t1 = f->t * 34, t2 = f->t * 23, t3 = f->t * 47;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int a = (lut_f[y + H / 2 + 1][x + W / 2] + turn) % 65536 % sector;
            if (a > sector / 2) a = sector - a;
            float r = lut_r[y + H / 2 + 1][x + W / 2] * zoom;
            int u = r * fsin[((a >> 6) + 256) & 1023] + ox + 512, v = r * fsin[a >> 6] + oy + 512;
            int c = sn[(u * 2 + t1) & 255] + sn[(v * 5 - t2) & 255] + sn[(u + v * 3 + t3) & 255];
            c = 120 + c * 2 / 5 + (sn[(u * 3 - t3) & 255] * (int)(f->mid * 60) >> 7);
            cur[y][x] = c < 0 ? 0 : c > 255 ? 255 : c;
        }
}
static void scene_blobs(const Frame *f) {
    float bx[7], by[7], br[7];
    for (int i = 0; i < 7; i++) {
        bx[i] = W / 2 + f->tx * 50 + 62 * sinf(f->t * (.31f + i * .07f) + i * 2.1f);
        by[i] = H / 2 + f->ty * 30 + 31 * sinf(f->t * (.43f + i * .05f) + i * 1.3f);
        br[i] = (7 + i % 3 * 3) * (1 + f->bass * .35f + f->kick * .25f);
        br[i] *= br[i];
    }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float s = 0;
            for (int i = 0; i < 7; i++) {
                float dx = x - bx[i], dy = y - by[i];
                s += br[i] / (dx * dx + dy * dy + 1);
            }
            cur[y][x] = byte(s < 1 ? s * s * 75 : 235 - 110 * (1 - 1 / s) - (s < 1.12f ? 0 : 25));
        }
}
static void scene_spectrum(const Frame *f) {
    static float bar[BANDS], cap[BANDS];
    int ox = f->tx * 50, base = 66 + f->ty * 18;
    memset(cur, 0, W * H);
    for (int b = 0; b < BANDS; b++) {
        float v = clampf(f->spec[b], 0, 1);
        bar[b] = v > bar[b] ? bar[b] + (v - bar[b]) * .7f : fmaxf(v, bar[b] - f->dt * 1.8f);
        cap[b] = fmaxf(bar[b], cap[b] - f->dt * .45f);
        int h = bar[b] * 54, top = cap[b] * 54 + 2;
        for (int x = b * 10 + 1 + ox; x < b * 10 + 9 + ox; x++) {
            if (x < 0 || x >= W) continue;
            for (int y = 0; y <= h; y++) {
                if (y % 4 == 3) continue;
                plot(x, base - y, 95 + y * 2 + f->kick * 30);
                if (y < h / 3) plot(x, base + 3 + y, 70 - y * 3); /* reflection */
            }
            plot(x, base - top, 255);
        }
    }
}

static void scene_ridges(const Frame *f) { /* the sound drawn as a mountain range that moves away */
    enum { ROWS = 18, PTS = 41 };
    static float hist[ROWS][PTS], go;
    int low[W];
    for (go += f->dt * (7 + f->bass * 5); go >= 1; go -= 1) {
        memmove(hist[1], hist[0], sizeof hist - sizeof hist[0]);
        for (int i = 0; i < PTS; i++) { /* bass in the middle, highs at the sides */
            float p = abs(i - PTS / 2) * .7f, w = p - (int)p;
            float v = f->spec[(int)p] * (1 - w) + f->spec[(int)p + 1] * w;
            hist[0][i] = (v * 20 + 4 * rnd()) * (1 - abs(i - PTS / 2) / (PTS * .5f)) + f->kick * 5 * rnd();
        }
    }
    memset(cur, 0, W * H);
    for (int x = 0; x < W; x++) low[x] = H;
    for (int r = 0; r < ROWS; r++) { /* near to far: whatever is behind a nearer ridge stays hidden */
        float z = 1 + (r + go) * .05f, base = 79 - f->ty * 14 - (r + go) * 2.7f, rise = r ? 1 : go;
        int v = byte(250 - (r + go) * 9), last = -1;
        for (int x = 0; x < W; x++) {
            float p = (x - W / 2 - f->tx * 50 / z) * z * .25f + PTS / 2, h;
            if (p < 0 || p >= PTS - 1) continue;
            int i = p;
            h = hist[r][i] * (1 - p + i) + hist[r][i + 1] * (p - i);
            int y = base - h * rise * 1.5f / z, to = last < 0 ? y : last;
            last = y < 0 ? 0 : y;
            int y0 = y < to ? y : to, y1 = y < to ? to : y;
            for (int k = y0; k <= y1; k++) if (k < low[x]) plot(x, k, v);
            if (y0 < low[x]) low[x] = y0 < 0 ? 0 : y0;
        }
    }
}
static void scene_aurora(const Frame *f) { /* curtains of light over mountains and a lake */
    static const int shore = 66;
    float sky[3][W], foot[3][W];
    for (int c = 0; c < 3; c++)
        for (int x = 0; x < W; x++) {
            float p = x + f->tx * (20 + c * 12), t = f->t * (.5f + c * .17f);
            float fold = sinf(p * .035f + t + c * 2) + .6f * sinf(p * .083f - t * 1.3f + c);
            foot[c][x] = 40 - c * 9 + fold * 7 + f->ty * 14;
            float glow = .5f + .5f * sinf(p * .026f - t * .8f + c * 2.4f);
            float ray = .72f + .28f * sinf(p * .55f + fold * 5 + t * 3) * sinf(p * .21f - t * 2);
            sky[c][x] = glow * ray * (105 + f->bass * 90 + f->kick * 55) * (1 - c * .16f);
        }
    for (int x = 0; x < W; x++) {
        int hill = shore - 5 - 6 * fabsf(sinf(x * .031f + 1)) - 4 * fabsf(sinf(x * .083f)) - 1.5f * sinf(x * .31f);
        for (int y = 0; y < shore; y++) {
            if (y >= hill) { cur[y][x] = 0; continue; }
            float v = 10 + y * .35f;
            for (int c = 0; c < 3; c++) {
                float up = foot[c][x] - y; /* a sharp lower edge, a long fade upwards */
                v += sky[c][x] * (up < 0 ? clampf(1 + up * .22f, 0, 1) : 1 / (1 + up * up * .0035f));
            }
            cur[y][x] = byte(v);
        }
    }
    for (int i = 0; i < 45; i++) { /* stars, only where the sky is dark */
        int x = i * 67 % W, y = i * i * 13 % 50, v = 120 + sn[(int)(i * 40 + f->t * 90) & 255] / 2 + f->high * 80;
        if (cur[y][x] > 4 && cur[y][x] < 90) cur[y][x] = byte(v);
    }
    for (int y = shore; y < H; y++) /* the lake */
        for (int x = 0; x < W; x++) {
            int u = x + sn[(int)(y * 34 + f->t * 120) & 255] * (y - shore + 3) / 700;
            int v = shore - 1 - (y - shore) * 3;
            cur[y][x] = cur[v < 0 ? 0 : v][u < 0 ? 0 : u >= W ? W - 1 : u] * 2 / 5 + 6;
        }
}

/* ---------- the second ten, on ALT + 1 to 0 ---------- */
static void fade(int keep) { /* what was drawn before dims: keep is out of 256 */
    uint8_t *p = (uint8_t *)cur;
    for (int i = 0; i < W * H; i++) p[i] = p[i] * keep >> 8;
}
static void line(float x0, float y0, float x1, float y1, int v) {
    int n = 1 + fmaxf(fabsf(x1 - x0), fabsf(y1 - y0));
    if (n > 2 * W) return;
    for (int k = 0; k <= n; k++) plot(lrintf(x0 + (x1 - x0) * k / n), lrintf(y0 + (y1 - y0) * k / n), v);
}
static uint32_t mixhash(uint32_t a, uint32_t b) {
    uint32_t h = a * 374761393u + b * 668265263u;
    h = (h ^ h >> 13) * 1274126177u;
    return h ^ h >> 16;
}

static void scene_orbit(const Frame *f) { /* moons on tilted orbits round a core that beats */
    fade(220);
    float cx = W / 2 + f->tx * 60, cy = H / 2 + f->ty * 30, swell = 1 + f->bass * .3f + f->kick * .2f;
    for (int ring = 0; ring < 5; ring++) {
        float rx = (13 + ring * 12) * swell, ry = rx * (.3f + .06f * ring), tilt = ring * .55f - .9f + f->t * .04f;
        float ct = cosf(tilt), st = sinf(tilt);
        int moons = 2 + ring;
        for (int m = 0; m < moons; m++) {
            float a = f->t * (1.9f - ring * .28f) * (ring & 1 ? -1 : 1) + m * 2 * PI / moons + ring;
            float ex = cosf(a) * rx, ey = sinf(a) * ry;
            int x = lrintf(cx + ex * ct - ey * st), y = lrintf(cy + ex * st + ey * ct), v = byte(165 + sinf(a) * 65 + f->high * 40);
            plot(x, y, v); plot(x + 1, y, v); plot(x, y + 1, v); plot(x + 1, y + 1, v);
        }
    }
    float r = 6 + f->bass * 4 + f->kick * 4;
    for (int y = cy - r; y <= cy + r; y++)
        for (int x = cx - r; x <= cx + r; x++) {
            float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
            if (d < r) plot(x, y, byte(255 - d / r * 150));
        }
}

static void solid(const int8_t (*p)[3], int np, const uint8_t (*e)[2], int ne, float size, const float *ang,
                  float cx, float cy, int glow) {
    float sx[8], sy[8], sz[8], c[3], s[3];
    for (int i = 0; i < 3; i++) { c[i] = cosf(ang[i]); s[i] = sinf(ang[i]); }
    for (int i = 0; i < np; i++) {
        float x = p[i][0], y = p[i][1], z = p[i][2];
        float x1 = x * c[0] + z * s[0], z1 = z * c[0] - x * s[0];
        float y1 = y * c[1] - z1 * s[1], z2 = y * s[1] + z1 * c[1];
        float x2 = x1 * c[2] - y1 * s[2], y2 = x1 * s[2] + y1 * c[2], k = 4 / (z2 + 4.5f);
        sx[i] = cx + x2 * size * k; sy[i] = cy + y2 * size * k; sz[i] = z2;
    }
    for (int i = 0; i < ne; i++) /* the near edges brighter */
        line(sx[e[i][0]], sy[e[i][0]], sx[e[i][1]], sy[e[i][1]], byte(glow - (sz[e[i][0]] + sz[e[i][1]]) * 25));
}
static void scene_solids(const Frame *f) { /* a cube inside an octahedron, turning; the beat spins them */
    static const int8_t cube[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
                                      {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1}};
    static const int8_t octa[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    static const uint8_t ce[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6}, {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    static const uint8_t oe[12][2] = {{0, 2}, {0, 3}, {0, 4}, {0, 5}, {1, 2}, {1, 3}, {1, 4}, {1, 5}, {2, 4}, {2, 5}, {3, 4}, {3, 5}};
    static float spin;
    spin = fmodf(spin + f->dt * (.5f + f->bass * .7f + f->kick * 2), 2000 * PI);
    fade(150);
    float cx = W / 2 + f->tx * 55, cy = H / 2 + f->ty * 28, s = 1 + f->bass * .25f + f->kick * .15f;
    float a[3] = {spin, spin * .63f, f->t * .2f}, b[3] = {-spin * .8f, spin * .4f + 1, -f->t * .15f};
    solid(octa, 6, oe, 12, 30 * s, b, cx, cy, 120 + f->mid * 60);
    solid(cube, 8, ce, 12, 17 * s, a, cx, cy, 170 + f->kick * 60);
}

static void scene_rain(const Frame *f) { /* slanting rain that splashes at the bottom; the highs make more */
    enum { DROPS = 170, SPL = 32, FLOOR = H - 5 };
    static struct { float x, y, v; } d[DROPS];
    static struct { float x, life; } sp[SPL];
    static int nsp;
    fade(110);
    float wind = .2f + f->tx * .9f, speed = 75 + f->bass * 60 + f->kick * 50 - f->ty * 25;
    int live = 60 + f->high * 110;
    for (int x = 0; x < W; x++) plot(x, FLOOR + 1, 28);
    for (int i = 0; i < DROPS; i++) {
        if (d[i].v <= 0) {
            if (i >= live) continue;
            d[i].x = rnd() * W * 1.5f - W * .25f; d[i].y = -rnd() * H; d[i].v = .55f + rnd() * .7f;
        }
        float dy = speed * d[i].v * f->dt, dx = dy * wind;
        line(d[i].x - dx, d[i].y - dy, d[i].x + dx, d[i].y + dy, byte(90 + d[i].v * 120));
        d[i].x += dx; d[i].y += dy;
        if (d[i].y >= FLOOR) { d[i].v = 0; sp[nsp].x = d[i].x; sp[nsp].life = 1; nsp = (nsp + 1) % SPL; }
    }
    for (int i = 0; i < SPL; i++) {
        float l = sp[i].life;
        if (l <= 0) continue;
        int v = byte(l * 210), y = FLOOR - lrintf(sinf((1 - l) * PI) * 3), r = lrintf((1 - l) * 4);
        plot(sp[i].x - r, y, v); plot(sp[i].x + r, y, v);
        sp[i].life -= f->dt * 4;
    }
}

static void scene_drops(const Frame *f) { /* drops on still water: the rings spread, bounce and cross */
    static int16_t wa[H][W], wb[H][W];
    static int16_t (*a)[W] = wa, (*b)[W] = wb;
    static float wait;
    wait -= f->dt;
    if (f->kick > .99f || wait < 0) {
        wait = .5f + rnd() * 1.5f;
        int x = clampf(W / 2 + f->tx * 50 + (rnd() - .5f) * W * .8f, 4, W - 5);
        int y = clampf(H / 2 + f->ty * 30 + (rnd() - .5f) * H * .8f, 4, H - 5), depth = 900 + f->bass * 1400;
        for (int v = -2; v <= 2; v++)
            for (int u = -2; u <= 2; u++)
                if (u * u + v * v <= 5) a[y + v][x + u] -= depth;
    }
    for (int step = 0; step < 2; step++) { /* two steps a frame, so the rings travel fast enough */
        for (int y = 1; y < H - 1; y++)
            for (int x = 1; x < W - 1; x++) {
                int v = (a[y - 1][x] + a[y + 1][x] + a[y][x - 1] + a[y][x + 1]) / 2 - b[y][x];
                v -= v >> 5;
                b[y][x] = v < -12000 ? -12000 : v > 12000 ? 12000 : v;
            }
        int16_t (*s)[W] = a; a = b; b = s;
    }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int slope = 0;
            if (x > 0 && y > 0 && x < W - 1 && y < H - 1) slope = a[y][x - 1] - a[y][x + 1] + a[y - 1][x] - a[y + 1][x];
            cur[y][x] = byte(40 + y * .5f + slope / 14.0f);
        }
}

static void scene_cells(const Frame *f) { /* cells that drift and press on each other; the beat lights one */
    enum { SEEDS = 12 };
    static float glow[SEEDS];
    float sx[SEEDS], sy[SEEDS], tone[SEEDS], edge = 1.6f + f->bass * 1.5f;
    if (f->kick > .99f) glow[rand() % SEEDS] = 1;
    for (int i = 0; i < SEEDS; i++) {
        sx[i] = W / 2 + f->tx * 30 + 68 * sinf(f->t * (.19f + i * .031f) + i * 1.7f);
        sy[i] = H / 2 + f->ty * 18 + 36 * sinf(f->t * (.23f + i * .027f) + i * 2.9f);
        glow[i] *= expf(-f->dt * 2.5f);
        tone[i] = 40 + i * 37 % 90 + glow[i] * 130;
    }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float d1 = 1e9f, d2 = 1e9f;
            int n = 0;
            for (int i = 0; i < SEEDS; i++) {
                float dx = x - sx[i], dy = y - sy[i], d = dx * dx + dy * dy;
                if (d < d1) { d2 = d1; d1 = d; n = i; } else if (d < d2) d2 = d;
            }
            float r1 = sqrtf(d1), e = sqrtf(d2) - r1;
            cur[y][x] = byte(e < edge ? 200 + f->high * 55 - e / edge * 70 : tone[n] - r1 * 1.3f);
        }
}

static void scene_flow(const Frame *f) { /* specks carried by currents that slowly change */
    enum { NP = 450 };
    static float px[NP], py[NP];
    static int age[NP];
    fade(238);
    float sp = 16 + f->bass * 34 + f->kick * 26, ox = f->tx * 40, oy = f->ty * 30;
    for (int i = 0; i < NP; i++) {
        if (--age[i] <= 0 || px[i] < 0 || py[i] < 0 || px[i] >= W || py[i] >= H) {
            px[i] = rnd() * W; py[i] = rnd() * H; age[i] = 40 + rand() % 120;
        }
        float x = px[i] + ox, y = py[i] + oy;
        float a = (sinf(x * .043f + f->t * .31f) + sinf(y * .061f - f->t * .23f) + sinf((x - y) * .021f + f->t * .13f)) * 1.7f;
        float nx = px[i] + cosf(a) * sp * f->dt, ny = py[i] + sinf(a) * sp * f->dt;
        line(px[i], py[i], nx, ny, 110 + i % 8 * 16 + f->high * 30);
        px[i] = nx; py[i] = ny;
    }
}

static void scene_scope(const Frame *f) { /* an oscilloscope drawing figures, bent by the sound */
    static const float ratio[][2] = {{1, 2}, {2, 3}, {3, 4}, {1, 3}, {3, 5}, {2, 5}};
    static float a = 1, b = 2, ph;
    int k = (int)(f->t / 9) % 6;
    float glide = 1 - expf(-f->dt * .8f);
    a += (ratio[k][0] - a) * glide; b += (ratio[k][1] - b) * glide;
    ph = fmodf(ph + f->dt * (.35f + f->mid * .9f), 2000 * PI);
    fade(175);
    for (int y = 0; y < H; y += 2)
        for (int x = 0; x < W; x += 16) plot(x, y, 22);
    for (int y = 8; y < H; y += 17)
        for (int x = 0; x < W; x += 2) plot(x, y, 22);
    float cx = W / 2 + f->tx * 40, cy = H / 2 + f->ty * 20, rx = 64 * (.85f + f->bass * .2f), ry = 36 * (.85f + f->bass * .2f);
    float lx = 0, ly = 0;
    for (int i = 0; i <= 360; i++) {
        float u = i * 2 * PI / 360, w = 1 + f->wave[i * W / 361] * .3f;
        float x = cx + sinf(a * u + ph) * rx * w, y = cy + sinf(b * u) * ry * w;
        if (i) line(lx, ly, x, y, byte(190 + f->kick * 65));
        lx = x; ly = y;
    }
}

static void scene_city(const Frame *f) { /* a city at night, a road running to the sun; windows go on and off */
    enum { HZ = 52 };
    static float go;
    go = fmodf(go + f->dt * (1.1f + f->bass * 1.6f), 1000);
    int sx = W / 2 + f->tx * 25, sy = HZ - 3 + f->ty * 6, near = f->tx * 30, far = f->tx * 12;
    for (int x = 0; x < W; x++) {
        int fb = (x + far + 1000) / 7, fh = 14 + mixhash(fb, 1) % 16;
        int nb = (x + near + 1000) / 11, nx = (x + near + 1000) % 11;
        int nh = 6 + mixhash(nb, 2) % 22 + f->spec[nb % BANDS] * 9;
        for (int y = 0; y < HZ; y++) {
            int v = 12 + y * 3 / 2, dx = x - sx, dy = y - sy;
            if (dx * dx + dy * dy < 22 * 22 && !(dy > 0 && dy % 5 < 1 + dy / 6)) v = 225 - dy * 2; /* the sun, with its stripes */
            if (y >= HZ - fh) v = 34;
            if (y >= HZ - nh && nx > 0) {
                v = 8;
                if (nx % 3 == 2 && y % 3 == 1 && y > HZ - nh + 1 && y < HZ - 2) { /* each window on its own clock */
                    uint32_t id = nb * 64 + nx + y * 4096;
                    int when = f->t * .4f + (mixhash(id, 9) & 1023) / 1024.0f;
                    if (mixhash(id, when) % 10 < 3 + f->high * 4) v = 170;
                }
            }
            cur[y][x] = byte(v);
        }
    }
    for (int y = HZ; y < H; y++) { /* the ground: lines run to the horizon and come forward */
        int r = y - HZ + 1;
        int row = (int)(26.0f / r + go) != (int)(26.0f / (r + 1) + go);
        for (int x = 0; x < W; x++) {
            float u = (x - sx) * 2.0f / r;
            cur[y][x] = byte(row || fabsf(u - rintf(u)) * r < 1 ? 70 + r * 5 + f->kick * 60 : 6 + r);
        }
    }
}

static void scene_fractal(const Frame *f) { /* a Julia set; its seed goes round, so the shape keeps changing */
    enum { ITER = 26 };
    float a = f->t * .17f, cr = .7885f * cosf(a), ci = .7885f * sinf(a);
    float s = 3.1f / W * (1.1f - f->bass * .12f - f->kick * .08f), ox = -f->tx * .6f, oy = -f->ty * .4f;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float zr = (x - W / 2) * s + ox, zi = (y - H / 2) * s + oy, m = 0;
            int i = 0;
            for (; i < ITER; i++) {
                float r2 = zr * zr, i2 = zi * zi;
                if ((m = r2 + i2) > 16) break;
                zi = 2 * zr * zi + ci; zr = r2 - i2 + cr;
            }
            cur[y][x] = i == ITER ? 0 : byte(25 + (i + 1 - log2f(log2f(m) * .5f)) * 9);
        }
}

static void scene_storm(const Frame *f) { /* clouds, rain and lightning; the sky lights at most once a second */
    enum { DROPS = 90, PTS = 22, ARM = 8 };
    static float clock, last = -9, life, rain[DROPS][2], bx[PTS], by[PTS], ax[ARM], ay[ARM];
    static int nb, na;
    clock = fmodf(clock + f->dt, 10000);
    if (clock < last) last = -9;
    if (f->kick > .99f && clock - last > 1.0f && rnd() < .7f) { /* a new bolt, down to the hills */
        last = clock; life = 1;
        bx[0] = W * (.15f + rnd() * .7f) + f->tx * 30; by[0] = 0;
        for (nb = 1; nb < PTS && by[nb - 1] < H - 10; nb++) { bx[nb] = bx[nb - 1] + (rnd() - .5f) * 9; by[nb] = by[nb - 1] + 3 + rnd() * 4; }
        int from = 2 + rand() % (nb / 2 + 1);
        float side = rnd() < .5f ? -1 : 1;
        ax[0] = bx[from]; ay[0] = by[from];
        for (na = 1; na < ARM; na++) { ax[na] = ax[na - 1] + side * (2 + rnd() * 4); ay[na] = ay[na - 1] + 1 + rnd() * 4; }
    }
    float flash = life > .6f ? (life - .6f) / .4f : 0;
    int drift = clock * 9 + f->tx * 30, roll = clock * 23;
    for (int x = 0; x < W; x++) {
        int hill = H - 8 - 4 * fabsf(sinf(x * .05f + .7f)) - 2 * sinf(x * .17f);
        for (int y = 0; y < H; y++) {
            if (y >= hill) { cur[y][x] = 3 + flash * 25; continue; }
            int u = x + drift;
            int c = sn[(u * 3 + sn[(y * 5 + roll) & 255] / 4) & 255] + sn[(u * 7 / 3 - y * 4 + roll) & 255] / 2
                  + sn[(y * 9 + u - roll / 2) & 255] / 2;
            cur[y][x] = byte((34 + c / 5) * (1 - y * .6f / H) + flash * 70 * (1 - y / (H * 1.3f)));
        }
    }
    for (int i = 0; i < DROPS; i++) {
        if (rain[i][1] <= 0 || rain[i][1] > H) { rain[i][0] = rnd() * W * 1.3f; rain[i][1] = rnd() * H + 1; }
        rain[i][0] -= f->dt * 40; rain[i][1] += f->dt * (150 + f->bass * 60);
        line(rain[i][0], rain[i][1], rain[i][0] - 2, rain[i][1] + 5, 75 + flash * 80);
    }
    if (life > 0) {
        int v = byte(255 * life);
        for (int i = 1; i < nb; i++) { line(bx[i - 1] + 1, by[i - 1], bx[i] + 1, by[i], v * 3 / 5); line(bx[i - 1], by[i - 1], bx[i], by[i], v); }
        for (int i = 1; i < na; i++) line(ax[i - 1], ay[i - 1], ax[i], ay[i], v * 4 / 5);
        life -= f->dt * 3.5f;
    }
}

static void (*const scenes[])(const Frame *) = {
    scene_plasma, scene_tunnel, scene_echo, scene_stars, scene_fire, scene_kaleido, scene_blobs, scene_spectrum,
    scene_ridges, scene_aurora,
    scene_orbit, scene_solids, scene_rain, scene_drops, scene_cells, scene_flow, scene_scope, scene_city,
    scene_fractal, scene_storm};
static const char *scene_name[] = {"PLASMA", "TUNNEL", "ECHO", "STARS", "FIRE", "KALEIDOSCOPE", "BLOBS", "SPECTRUM",
                                   "RIDGES", "AURORA",
                                   "ORBIT", "SOLIDS", "RAIN", "DROPS", "CELLS", "FLOW", "SCOPE", "CITY",
                                   "FRACTAL", "STORM"};

/* the first five are on A S D F G, the others on the same keys with ALT */
enum { STROBE, INVERT, MIRROR, ZOOM, GLITCH, TRAILS, PIXELS, TILES, WAVES, CYCLE, NFX };
static const char *fx_name[] = {"STROBE", "INVERT", "MIRROR", "ZOOM", "GLITCH", "TRAILS", "PIXELS", "TILES", "WAVES", "CYCLE"};

/* src enlarged by z around the centre, smoothly; z < 1 shrinks it and leaves black around */
static void scale(uint8_t dst[H][W], uint8_t src[H][W], float z) {
    int step = 65536 / z;
    for (int y = 0; y < H; y++) {
        int v = (y - H / 2) * step + (H / 2 << 16), py = v >> 16, fy = v >> 8 & 255;
        for (int x = 0; x < W; x++) {
            int u = (x - W / 2) * step + (W / 2 << 16), px = u >> 16, fx = u >> 8 & 255;
            if (px < 0 || py < 0 || px > W - 2 || py > H - 2) { dst[y][x] = 0; continue; }
            int a = src[py][px] * (256 - fx) + src[py][px + 1] * fx;
            int b = src[py + 1][px] * (256 - fx) + src[py + 1][px + 1] * fx;
            dst[y][x] = (a * (256 - fy) + b * fy) >> 16;
        }
    }
}
static struct { uint8_t trail[H][W]; float zoom, wave, cycle; } fx_state[2] = {{.zoom = 1}, {.zoom = 1}};

static void effects(int layer, const int *on, const Frame *f, double t) {
    static double last_flash; /* one for both layers: the limit on flashes holds in transitions too */
    static uint8_t tmp[H][W];
    uint8_t (*cur)[W] = pic[layer], (*out)[W] = fx_out[layer], (*trail)[W] = fx_state[layer].trail;
    float zoom = fx_state[layer].zoom, wave = fx_state[layer].wave, cycle = fx_state[layer].cycle;
    uint8_t *px = (uint8_t *)out;
    memcpy(out, cur, W * H);
    zoom += ((on[ZOOM] ? 2.2f : 1) - zoom) * (1 - expf(-f->dt * 9)); /* glides in and out, so the eye can follow */
    if (zoom > 1.02f) scale(out, cur, zoom * (1 + (on[ZOOM] ? f->kick * .12f : 0)));
    if (on[WAVES]) {
        wave = fmodf(wave + f->dt * 170, 256);
        memcpy(tmp, out, sizeof tmp);
        for (int y = 0; y < H; y++) {
            int dx = sn[(int)(y * 6 + wave) & 255] * (7 + f->bass * 9) / 127;
            for (int x = 0; x < W; x++) {
                int dy = sn[(int)(x * 2 - wave) & 255] * 5 / 127, u = x + dx, v = y + dy;
                u = u < 0 ? -u : u >= W ? 2 * W - 2 - u : u;
                v = v < 0 ? -v : v >= H ? 2 * H - 2 - v : v;
                out[y][x] = tmp[v][u];
            }
        }
    }
    if (on[MIRROR])
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                out[y][x] = out[y < H / 2 ? y : H - 1 - y][x < W / 2 ? x : W - 1 - x];
    if (on[TILES]) { /* three by three, every other one flipped so the edges meet */
        memcpy(tmp, out, sizeof tmp);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                int u = (x * 3 + 2 * W - W / 2 * 3 + W / 2) % (2 * W), v = (y * 3 + 2 * H - H / 2 * 3 + H / 2) % (2 * H);
                out[y][x] = tmp[v < H ? v : 2 * H - 1 - v][u < W ? u : 2 * W - 1 - u];
            }
    }
    if (on[GLITCH])
        for (int n = 0; n < 7; n++) {
            uint8_t row[W];
            int y0 = rand() % H, h = 1 + rand() % 9, d = rand() % W, add = rand() % 3 ? 0 : 90;
            for (int y = y0; y < y0 + h && y < H; y++) {
                memcpy(row, out[y], W);
                for (int x = 0; x < W; x++) out[y][x] = row[(x + d) % W] + add;
            }
        }
    if (on[TRAILS]) { /* what was there flies outwards and fades */
        scale(tmp, trail, 1.035f + f->kick * .04f);
        for (int i = 0; i < W * H; i++) {
            int old = ((uint8_t *)tmp)[i] * 61 >> 6;
            if (old > px[i]) px[i] = old;
        }
        memcpy(trail, out, W * H);
    } else memset(trail, 0, W * H);
    if (on[PIXELS]) {
        int n = 8 + f->kick * 5;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                int u = x / n * n, v = y / n * n;
                out[y][x] = out[v][u]; /* the corner of each block is read before anything changes it */
            }
    }
    if (on[CYCLE]) { /* the colours run through the picture, up and back down the palette */
        cycle = fmodf(cycle + f->dt * (70 + f->mid * 90), 512);
        for (int i = 0; i < W * H; i++) { int v = (px[i] + (int)cycle) & 511; px[i] = v > 255 ? 511 - v : v; }
    }
    if (on[INVERT])
        for (int i = 0; i < W * H; i++) px[i] = 255 - px[i];
    if (on[STROBE]) { /* never more than 3 flashes a second */
        if (f->kick > .8f && t - last_flash > .34) last_flash = t;
        int flash = t - last_flash < .07;
        for (int i = 0; i < W * H; i++) px[i] = flash ? 255 : px[i] / 3;
    }
    fx_state[layer].zoom = zoom; fx_state[layer].wave = wave; fx_state[layer].cycle = cycle;
}

/* ---------- sequences: looks one after the other ---------- */
enum { CUT, FADE, WIPE, MELT, THROUGH, NTRANS };
static const char *trans_name[] = {"CUT", "FADE", "WIPE", "MELT", "THROUGH"};
#define NSEQ 4
#define MAXSTEP 16
#define NSCENE ((int)(sizeof scenes / sizeof *scenes))
typedef struct { int scene, fx, beats, trans; float x, y; uint32_t stop[5]; } Step;
static struct { int n; Step s[MAXSTEP]; } seq[NSEQ];
static int which, playing, at; /* the sequence, whether it runs, the step it is on */
static float pos;              /* beats into the step */

static int scene, lock_on[NFX];
static float ax, ay; /* where the picture is */
static int old_scene, old_fx[NFX], trans;
static float trans_p = 1; /* 1: no transition going on */

static void show(const Step *s, int how) { /* how: one of the transitions */
    if (how != CUT) {
        old_scene = scene; trans = how; trans_p = 0;
        memcpy(old_fx, lock_on, sizeof old_fx);
        top ^= 1;
        if (s->scene == scene) memcpy(pic[top], pic[!top], sizeof pic[0]); else memset(pic[top], 0, sizeof pic[0]);
        fx_state[top] = fx_state[!top];
        memset(fx_state[top].trail, 0, sizeof fx_state[0].trail);
        fx_state[top].zoom = s->fx >> ZOOM & 1 ? 2.2f : 1;
    } else trans_p = 1;
    scene = s->scene; ax = s->x; ay = s->y;
    for (int i = 0; i < NFX; i++) lock_on[i] = s->fx >> i & 1;
    make_palette(s->stop);
}
static Step look(void) { /* what is on show, as a step */
    Step s = {.scene = scene, .beats = 16, .trans = FADE, .x = ax, .y = ay};
    for (int i = 0; i < NFX; i++) s.fx |= lock_on[i] << i;
    memcpy(s.stop, stops, sizeof stops);
    return s;
}
static void seq_play(int i, int how) { playing = 1; at = i; pos = 0; show(&seq[which].s[i], how); }
static void seq_run(float beats) {
    if (trans_p < 1) trans_p = fminf(1, trans_p + beats / 2); /* a transition lasts two beats */
    if (!playing) return;
    int n = seq[which].n;
    pos += beats;
    if (pos < seq[which].s[at].beats) return;
    if (n < 2) { pos = 0; return; }
    float over = pos - seq[which].s[at].beats;
    at = (at + 1) % n;
    seq_play(at, seq[which].s[at].trans);
    pos = over;
}
static const char *seq_file(int make) {
    static char p[512];
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (!home || !*home) { struct passwd *u = getpwuid(getuid()); home = u ? u->pw_dir : "/tmp"; }
    if (data && *data) snprintf(p, sizeof p - 16, "%s/fosfene", data);
    else snprintf(p, sizeof p - 16, "%s/.local/share/fosfene", home);
    if (make)
        for (char *c = p + 1; ; c++)
            if (!*c || *c == '/') { char k = *c; *c = 0; mkdir(p, 0755); *c = k; if (!k) break; }
    strcat(p, "/sequences");
    return p;
}
static int seq_save(void) {
    const char *p = seq_file(1);
    char part[520];
    snprintf(part, sizeof part, "%s.new", p);
    FILE *f = fopen(part, "we");
    if (!f) return 0;
    fprintf(f, "fosfene 1 %d\n", which);
    for (int q = 0; q < NSEQ; q++)
        for (int i = 0; i < seq[q].n; i++) {
            const Step *s = &seq[q].s[i];
            fprintf(f, "%d %d %d %d %d %d %d %06x %06x %06x %06x %06x\n", q, s->scene, s->fx, s->beats, s->trans,
                    (int)(s->x * 1000), (int)(s->y * 1000), s->stop[0], s->stop[1], s->stop[2], s->stop[3], s->stop[4]);
        }
    int bad = ferror(f);
    if (fclose(f) || bad) { unlink(part); return 0; }
    return !rename(part, p);
}
static void seq_load(void) {
    FILE *f = fopen(seq_file(0), "re");
    int v = 0, q, x, y;
    Step s;
    char line[200];
    if (!f) return;
    if (!fgets(line, sizeof line, f) || sscanf(line, "fosfene %d %d", &v, &which) != 2 || v != 1) { which = 0; fclose(f); return; }
    if (which < 0 || which >= NSEQ) which = 0;
    while (fgets(line, sizeof line, f)) { /* a damaged line is skipped, the others are kept */
        if (sscanf(line, "%d %d %d %d %d %d %d %x %x %x %x %x", &q, &s.scene, &s.fx, &s.beats, &s.trans, &x, &y,
                   &s.stop[0], &s.stop[1], &s.stop[2], &s.stop[3], &s.stop[4]) != 12) continue;
        if (q < 0 || q >= NSEQ || seq[q].n >= MAXSTEP || s.scene < 0 || s.scene >= NSCENE || s.fx < 0 || s.fx >> NFX
            || s.beats < 4 || s.beats > 64 || s.trans < 0 || s.trans >= NTRANS) continue;
        s.x = clampf(x / 1000.0f, -1, 1); s.y = clampf(y / 1000.0f, -1, 1);
        seq[q].s[seq[q].n++] = s;
    }
    fclose(f);
}

static uint16_t mix(uint16_t a, uint16_t b, int k) { /* k from 0 to 32 */
    uint32_t x = (a | (uint32_t)a << 16) & 0x07E0F81F, y = (b | (uint32_t)b << 16) & 0x07E0F81F;
    x = ((x * (32 - k) + y * k) >> 5) & 0x07E0F81F;
    return x | x >> 16;
}
static void blit(void) {
    static uint8_t far[H][W];
    const uint16_t *np = pal[top], *op = pal[!top];
    uint8_t (*n)[W] = fx_out[top], (*o)[W] = fx_out[!top];
    float p = trans_p * trans_p * (3 - 2 * trans_p);
    int k = p * 32;
    if (trans_p < 1 && trans == THROUGH) { scale(far, o, 1 + p * 3); o = far; } /* into the old picture, out in the new */
    for (int y = 0; y < H; y++) {
        uint16_t *d = screen[y * 2];
        for (int x = 0; x < W; x++) {
            uint16_t c = np[n[y][x]];
            if (trans_p < 1) {
                uint16_t b = op[o[y][x]];
                int edge;
                uint32_t hash;
                switch (trans) {
                case WIPE: /* a slanted, soft edge */
                    edge = p * (W + H / 2 + 24) - x - y / 2;
                    c = mix(b, c, edge < 0 ? 0 : edge > 24 ? 32 : edge * 4 / 3); break;
                case MELT: /* little blocks, each at its own moment */
                    hash = (x / 4 * 374761393u + y / 4 * 668265263u); hash = (hash ^ hash >> 13) * 1274126177u; edge = hash >> 24;
                    if (edge >= p * 256) c = b;
                    break;
                default: c = mix(b, c, k);
                }
            }
            d[x * 2] = d[x * 2 + 1] = c;
        }
        memcpy(screen[y * 2 + 1], d, sizeof screen[0]);
    }
}
static void text(int x, int y, const char *s, uint16_t c) {
    for (; *s; s++, x += 6) {
        if (*s < 32 || *s > 126 || x < 0 || x + 6 > SW || y + FH > SH) continue;
        for (int r = 0; r < FH; r++)
            for (int b = 0; b < 6; b++)
                if (font[*s - 32][r] & 128 >> b) screen[y + r][x + b] = c;
    }
}
static void dim(int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) screen[y][x] = screen[y][x] >> 2 & 0x39E7;
}
#define CYAN 0x27FD
#define YELLOW 0xFE60
#define GREY 0xAD55
static void title(int x, int y, const char *s, uint16_t c) { /* twice the size */
    for (; *s; s++, x += 12)
        for (int r = 0; r < FH * 2; r++)
            for (int b = 0; b < 12; b++)
                if (font[*s - 32][r / 2] & 128 >> b / 2) screen[y + r][x + b] = c;
}
static int keycap(int x, int y, const char *s) { /* returns where the text after it goes */
    int w = strlen(s) * 6 + 7;
    for (int r = -1; r < FH + 1; r++)
        for (int c = 0; c < w; c++)
            if ((r > -1 && r < FH) || (c && c < w - 1)) screen[y + r][x + c] = CYAN;
    text(x + 4, y, s, 0);
    return x + w + 6;
}
#define PAGES 7
static void draw_help(int page) {
    static const char *name[PAGES] = {"SCENES", "MORE SCENES", "EFFECTS", "LET IT PLAY", "SEQUENCES", "COLOURS & MOVES", "SOUND & MORE"};
    static const char *scene_key[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
    static const char *fx_key[] = {"A", "S", "D", "F", "G"};
    static const struct { const char *key, *what; } list[4][5] = {
        {{"(ALT +) 1 - 0", "pick a scene"}, {"P  SHIFT + P", "pick the colours"}, {"FN + A S D F G", "leave effects on"},
         {"FN+ALT + A S D F G", "leave the others on too"}, {"BACKSPACE", "take the effects off"}},
        {{"ENTER", "add what you see as a step"}, {"TAB", "play or stop, it goes round"},
         {"E", "steps: order, length, change"}, {"SPACE", "tap the tempo, the steps follow"}},
        {{"P", "next palette"}, {"SHIFT + P", "random colours"}, {"Z X C V", "move left, down, right, up"},
         {"T", "tilt on or off, and re-centre"}},
        {{"SPACE", "tap the tempo, for quiet rooms"}, {"M", "microphone on or off"},
         {"BACKSPACE", "all effects off"}, {"BACKSPACE 3 s", "reset everything"}, {"ESC", "quit"}}};
    char n[24];
    dim(0, 0, SW, SH); dim(0, 0, SW, SH);
    title(10, 5, name[page], 0xFFFF);
    snprintf(n, sizeof n, "%d/%d", page + 1, PAGES);
    text(SW - 28, 11, n, GREY);
    if (page < 2)
        for (int i = 0; i < 10; i++)
            text(keycap(22 + i / 5 * 150, 39 + i % 5 * 21, scene_key[i]), 39 + i % 5 * 21, scene_name[page * 10 + i], 0xFFFF);
    if (page == 1) text(22, 140, "Hold ALT and press the number.", YELLOW);
    if (page == 2) {
        text(70, 34, "HOLD", CYAN); text(190, 34, "ALT + HOLD", CYAN);
        for (int i = 0; i < 5; i++) {
            int y = 50 + i * 16;
            keycap(22, y, fx_key[i]);
            text(70, y, fx_name[i], i == STROBE ? YELLOW : 0xFFFF); text(190, y, fx_name[i + 5], 0xFFFF);
        }
        text(keycap(22, 134, "FN"), 134, "+ key: stays on, again: off", 0xFFFF);
        text(226, 134, "flashing light", YELLOW);
    } else if (page > 2)
        for (int i = 0; i < 5 && list[page - 3][i].key; i++) {
            keycap(22, (page == 3 ? 34 : 39) + i * (page == 3 ? 20 : 21), list[page - 3][i].key);
            text(page == 3 ? 146 : 122, (page == 3 ? 34 : 39) + i * (page == 3 ? 20 : 21), list[page - 3][i].what, 0xFFFF);
        }
    if (page == 3) text(22, 138, "Now hands off: it plays by itself.", YELLOW);
    if (page == 4) {
        text(22, 124, "Saved by itself, with effects and colours.", YELLOW);
        text(22, 138, "Just one step? That is how to keep a picture.", YELLOW);
    }
    text(10, SH - 15, "< Z", page ? CYAN : 0x4208); text(34, SH - 15, "page", GREY);
    text(64, SH - 15, "C >", page < PAGES - 1 ? CYAN : 0x4208);
    text(SW - 58, SH - 15, "H", CYAN); text(SW - 46, SH - 15, "close", GREY);
}

static void hint(int x, int y, const char *s) { /* the part between stars is a key */
    uint16_t c = GREY;
    char one[2] = {0};
    for (; *s; s++) {
        if (*s == '*') { c = c == GREY ? CYAN : GREY; continue; }
        one[0] = *s; text(x, y, one, c); x += 6;
    }
}
static void draw_editor(int sel, float period) {
    char b[64];
    int n = seq[which].n, rows = 7, first = sel < rows ? 0 : sel - rows + 1, beats = 0;
    dim(0, 0, SW, SH); dim(0, 0, SW, SH);
    snprintf(b, sizeof b, "SEQUENCE %d", which + 1);
    title(10, 5, b, 0xFFFF);
    for (int i = 0; i < n; i++) beats += seq[which].s[i].beats;
    int sec = beats * period + .5f;
    snprintf(b, sizeof b, "%d:%02d", sec / 60, sec % 60);
    if (n) text(146, 11, b, GREY);
    snprintf(b, sizeof b, "%d BPM", (int)(60 / period + .5f));
    text(180, 11, b, GREY);
    hint(SW - 64, 11, playing ? "*TAB* stop" : "*TAB* play");
    if (!n) {
        text(22, 56, "No steps yet.", 0xFFFF);
        hint(22, 74, "*ENTER* adds the picture behind this page.");
        hint(22, 88, "Change it, press *ENTER* again, then *TAB* to play.");
    }
    for (int r = 0; r < rows && first + r < n; r++) {
        int i = first + r, y = 33 + r * 15;
        const Step *s = &seq[which].s[i];
        uint16_t c = i == sel ? 0xFFFF : GREY;
        if (i == sel)
            for (int v = y - 2; v < y + FH + 1; v++)
                for (int x = 4; x < SW - 4; x++) screen[v][x] = x < 7 ? CYAN : 0x1967;
        if (playing && i == at) {
            int w = clampf(pos / s->beats, 0, 1) * (SW - 12);
            for (int x = 8; x < 8 + w; x++) screen[y + FH][x] = YELLOW;
        }
        snprintf(b, sizeof b, "%2d %s", i + 1, scene_name[s->scene]);
        text(10, y, b, c);
        if (s->fx) { snprintf(b, sizeof b, "%d fx", __builtin_popcount(s->fx)); text(112, y, b, c); }
        for (int k = 0; k < 5; k++)
            for (int v = 1; v < FH - 1; v++)
                for (int x = 0; x < 8; x++)
                    screen[y + v][148 + k * 8 + x] = (s->stop[k] >> 19 & 31) << 11 | (s->stop[k] >> 10 & 63) << 5 | (s->stop[k] >> 3 & 31);
        snprintf(b, sizeof b, "%2d beats", s->beats);
        text(200, y, b, c);
        text(262, y, trans_name[s->trans], c);
    }
    hint(6, SH - 29, "*F X* pick  *SHIFT* moves it  *Z C* beats  *T* transition");
    hint(6, SH - 15, "*S* show  *R* replace  *BACKSP.* delete  *1-4*  *E* close");
}

/* Which effect key is this? FN turns A S D F into volume and arrow keys, see the keyboard's FN layer. */
static int effect_key(int code, int fn) {
    switch (code) {
    case KEY_A: case KEY_MUTE: return 0;
    case KEY_S: case KEY_VOLUMEDOWN: return 1;
    case KEY_D: case KEY_VOLUMEUP: return 2;
    case KEY_F: return 3;
    case KEY_UP: return fn ? 3 : -1;
    case KEY_G: return 4;
    }
    return -1;
}

/* ---------- main ---------- */
int main(int argc, char **argv) {
    const char *input = "/dev/input/cardputer-zero-internal";
    int grab = 0, stats = 0;
    double limit = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--grab")) grab = 1;
        else if (!strcmp(argv[i], "--stats")) stats = 1;
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) input = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) limit = atof(argv[++i]);
        else { fprintf(stderr, "unknown option: %s\n", argv[i]); return 2; }
    }
    struct sigaction sa = {.sa_handler = on_signal};
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL); sigaction(SIGHUP, &sa, NULL);

    int fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    struct fb_var_screeninfo vi;
    struct fb_fix_screeninfo fi;
    if (fb < 0 || ioctl(fb, FBIOGET_VSCREENINFO, &vi) || ioctl(fb, FBIOGET_FSCREENINFO, &fi)) {
        perror("/dev/fb0"); return 1;
    }
    if (vi.xres != SW || vi.yres != SH || vi.bits_per_pixel != 16 || fi.line_length != SW * 2) {
        fprintf(stderr, "unexpected screen: %ux%u, %u bit\n", vi.xres, vi.yres, vi.bits_per_pixel);
        return 1;
    }
    int kb = open(input, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (kb < 0) { perror(input); return 1; }
    if (grab && ioctl(kb, EVIOCGRAB, 1)) perror("grab");
    int have_saved = pread(fb, saved, sizeof saved, 0) == sizeof saved;

    srand(time(NULL));
    make_tables();
    int palette = 0;
    make_palette(pal_stop[palette]);
    seq_load();
    pthread_t th;
    mic_start();
    if (!pthread_create(&th, NULL, imu_thread, NULL)) pthread_detach(th);

    int help = 0, page = 0, edit = 0, sel = 0, mic_on = 1, tilt_on = 1, have_zero = 0, beats = 0, shift = 0;
    int held[NFX] = {0}, fx[NFX], alt = 0, fn = 0, arrow[4] = {0};
    float zero[2] = {0}, period = .5f;
    double start = now(), last = start, next = start, last_tap = 0, beat0 = start, msg_until = start + 4, heard = -10;
    double st_t = start, st_work = 0, st_write = 0;
    int st_n = 0;
    double panic = 0; /* since when BACKSPACE is held */
    long beat_n = -1;
    char msg[96] = "FOSFENE    H = help";
    Frame f = {0};
#define SAY(...) do { snprintf(msg, sizeof msg, __VA_ARGS__); msg_until = t + 1.5; } while (0)

    while (!quit) {
        double t = now();
        float dt = clampf(t - last, 0, .1f);
        last = t;
        if (limit && t - start > limit) break;

        struct input_event ev;
        ssize_t r;
        while ((r = read(kb, &ev, sizeof ev)) == sizeof ev) {
            if (ev.type != EV_KEY || ev.value == 2) continue;
            int down = ev.value;
            if (edit && down && ev.code != KEY_DVD && ev.code != KEY_LEFTALT && ev.code != KEY_LEFTSHIFT && ev.code != KEY_TAB && ev.code != KEY_ENTER
                && ev.code != KEY_SPACE && ev.code != KEY_BRIGHTNESSUP && ev.code != KEY_BRIGHTNESSDOWN) {
                int n = seq[which].n, d = 0, changed = 0;
                Step *s = &seq[which].s[sel], keep;
                switch (ev.code) {
                case KEY_E: case KEY_ESC: edit = 0; break;
                case KEY_H: case KEY_HELP: edit = 0; help = 1; page = 4; break;
                case KEY_1: case KEY_2: case KEY_3: case KEY_4:
                    which = ev.code - KEY_1; sel = 0; changed = 1;
                    if (playing) { if (seq[which].n) seq_play(0, seq[which].s[0].trans); else playing = 0; }
                    break;
                case KEY_UP: case KEY_F: d = -1; break;
                case KEY_DOWN: case KEY_X: d = 1; break;
                case KEY_LEFT: case KEY_Z: if (n && s->beats > 4) { s->beats /= 2; changed = 1; } break;
                case KEY_RIGHT: case KEY_C: if (n && s->beats < 64) { s->beats *= 2; changed = 1; } break;
                case KEY_T: if (n) { s->trans = (s->trans + 1) % NTRANS; changed = 1; } break;
                case KEY_S: if (n) { if (playing) seq_play(sel, FADE); else show(s, FADE); } break;
                case KEY_R:
                    if (!n) break;
                    keep = look(); keep.beats = s->beats; keep.trans = s->trans; *s = keep; changed = 1;
                    SAY("STEP %d REPLACED", sel + 1); break;
                case KEY_BACKSPACE:
                    if (!n) break;
                    memmove(s, s + 1, (n - sel - 1) * sizeof *s);
                    seq[which].n = --n; changed = 1;
                    if (!n) playing = 0;
                    else if (playing && at > sel) at--;
                    else if (playing && at == sel) seq_play(at % n, FADE);
                    if (sel >= n) sel = n ? n - 1 : 0;
                    break;
                }
                if (d && sel + d >= 0 && sel + d < n) {
                    if (shift) {
                        keep = s[d]; s[d] = *s; *s = keep; changed = 1;
                        if (playing) at = at == sel ? sel + d : at == sel + d ? sel : at;
                    }
                    sel += d;
                }
                if (changed && !seq_save()) SAY("CANNOT SAVE THE SEQUENCES");
                continue;
            }
            int e = effect_key(ev.code, fn);
            if (e >= 0) {
                if (!down) { held[e] = held[e + 5] = 0; if (ev.code == KEY_UP) arrow[2] = 0; continue; }
                if (alt) e += 5;
                if (!fn && (ev.code == KEY_A || ev.code == KEY_S || ev.code == KEY_D || ev.code == KEY_F || ev.code == KEY_G)) {
                    held[e] = 1; SAY("%s", fx_name[e]); continue;
                }
                lock_on[e] = !lock_on[e];
                int n = snprintf(msg, sizeof msg, "ON:");
                for (int i = 0; i < NFX; i++)
                    if (lock_on[i] && n < (int)sizeof msg) n += snprintf(msg + n, sizeof msg - n, " %s", fx_name[i]);
                if (n == 3) snprintf(msg, sizeof msg, "%s OFF", fx_name[e]);
                msg_until = t + 1.5;
                continue;
            }
            if (help && down) { /* turning its pages; a release still goes on, so no arrow stays stuck */
                if (ev.code == KEY_RIGHT || ev.code == KEY_C) { page += page < PAGES - 1; continue; }
                if (ev.code == KEY_LEFT || ev.code == KEY_Z) { page -= page > 0; continue; }
                if (ev.code == KEY_ESC) { help = 0; continue; }
            }
            switch (ev.code) { /* keys to hold */
            case KEY_DVD: /* FN. Its keys also set the volume in the launcher: keep them to ourselves meanwhile */
                fn = down;
                if (!grab) ioctl(kb, EVIOCGRAB, down);
                continue;
            case KEY_LEFTALT: alt = down; continue;
            case KEY_LEFT: case KEY_Z: arrow[0] = down; continue;
            case KEY_RIGHT: case KEY_C: arrow[1] = down; continue;
            case KEY_UP: case KEY_V: arrow[2] = down; continue;
            case KEY_DOWN: case KEY_X: arrow[3] = down; continue;
            case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: shift = down; continue;
            case KEY_BACKSPACE:
                panic = down ? t : 0;
                if (down) { memset(lock_on, 0, sizeof lock_on); SAY("ALL EFFECTS OFF"); }
                continue;
            }
            if (!down) continue;
            switch (ev.code) {
            case KEY_ESC: quit = 1; break;
            case KEY_1: case KEY_2: case KEY_3: case KEY_4: case KEY_5: case KEY_6: case KEY_7: case KEY_8:
            case KEY_9: case KEY_0:
                scene = ev.code - KEY_1 + (alt ? 10 : 0);
                SAY("%s%d %s", alt ? "ALT+" : "", (scene + 1) % 10, scene_name[scene]); break;
            case KEY_P:
                if (shift) { random_palette(); SAY("COLOURS: RANDOM"); break; }
                palette = (palette + 1) % NPAL; make_palette(pal_stop[palette]);
                SAY("COLOURS: %s", pal_name[palette]); break;
            case KEY_ENTER:
                if (seq[which].n == MAXSTEP) { SAY("SEQUENCE %d IS FULL", which + 1); break; }
                seq[which].s[sel = seq[which].n++] = look();
                if (seq_save()) SAY("SEQUENCE %d: STEP %d ADDED", which + 1, seq[which].n); else SAY("ADDED, BUT IT CANNOT BE SAVED");
                break;
            case KEY_TAB:
                if (playing) { playing = 0; SAY("SEQUENCE %d STOPPED", which + 1); }
                else if (!seq[which].n) SAY("SEQUENCE %d IS EMPTY: ENTER ADDS A STEP", which + 1);
                else { seq_play(0, FADE); SAY("SEQUENCE %d PLAYING", which + 1); }
                break;
            case KEY_E: edit = 1; help = 0; sel = playing ? at : 0; break;
            case KEY_HELP: case KEY_H: help = !help; page = 0; break;
            case KEY_M: mic_on = !mic_on;
                if (mic_on) mic_start(); else mic_stop();
                SAY("MICROPHONE %s", mic_on ? "ON" : "OFF"); break;
            case KEY_T:
                tilt_on = !tilt_on; have_zero = 0; ax = ay = 0;
                if (acc_ok) SAY("TILT %s", tilt_on ? "ON" : "OFF"); else SAY("NO TILT SENSOR");
                break;
            case KEY_BRIGHTNESSUP: case KEY_BRIGHTNESSDOWN: /* FN keys too, but the launcher's: hand them back */
                if (fn && !grab && !ioctl(kb, EVIOCGRAB, 0)) {
                    struct input_event back[4] = {{.type = EV_KEY, .code = ev.code, .value = 0}, {.type = EV_SYN},
                                                  {.type = EV_KEY, .code = ev.code, .value = 1}, {.type = EV_SYN}};
                    if (write(kb, back, sizeof back) < 0) perror("brightness key");
                    ioctl(kb, EVIOCGRAB, 1);
                }
                break;
            case KEY_SPACE:
                if (t - last_tap > .25 && t - last_tap < 1.5) {
                    float p = t - last_tap;
                    period = fabsf(p - period) < .12f ? period * .6f + p * .4f : p;
                }
                last_tap = beat0 = t; beat_n = -1;
                if (playing) pos = floorf(pos + .5f); /* the steps fall on the beat that was tapped */
                SAY("TEMPO %d BPM", (int)(60 / period + .5f)); break;
            }
        }
        if (r < 0 && errno != EAGAIN && errno != EINTR) { perror("keyboard"); break; }

        if (panic && t - panic >= PANIC) { /* back to how it starts */
            panic = 0;
            scene = palette = help = edit = playing = 0;
            trans_p = 1;
            make_palette(pal_stop[0]);
            memset(held, 0, sizeof held); memset(lock_on, 0, sizeof lock_on); memset(arrow, 0, sizeof arrow); memset(pic, 0, sizeof pic);
            ax = ay = 0; tilt_on = 1; have_zero = 0;
            period = .5f; beat0 = t; last_tap = 0; beat_n = -1;
            if (!mic_on) { mic_on = 1; mic_start(); }
            SAY("ALL BACK TO NORMAL");
        }

        /* audio, or the internal beat when it is quiet */
        float b, m, h;
        int kick = 0;
        pthread_mutex_lock(&lock);
        int alive = mic_on && t - shared.t < .5;
        float rms = shared.rms;
        if (alive && rms > 60) heard = t;
        int live = alive && t - heard < 2;
        b = shared.bass; m = shared.mid; h = shared.high;
        if (live) {
            float g = 1 / fmaxf(rms * 2.5f, 150);
            for (int i = 0; i < W; i++) f.wave[i] = clampf(shared.wave[i] * g, -1, 1);
            kick = shared.beats != beats;
            memcpy(f.spec, shared.spec, sizeof f.spec);
        }
        beats = shared.beats;
        pthread_mutex_unlock(&lock);
        long bn = (t - beat0) / period;
        if (!live) {
            float ph = (t - beat0) / period - bn;
            b = .75f * expf(-4 * ph); m = .35f; h = .12f;
            for (int i = 0; i < W; i++)
                f.wave[i] = .35f * sinf(i * 2 * PI * 5 / W + t * 3) * (.4f + b);
            for (int i = 0; i < BANDS; i++)
                f.spec[i] = (.3f + .25f * sinf(t * 2.3f + i * .9f) + .12f * sinf(t * 5.1f - i * 1.7f)) * (.6f + b);
            kick = bn != beat_n;
        }
        beat_n = bn;
        float k = 1 - expf(-dt * 14);
        f.bass += (b - f.bass) * (b > f.bass ? .7f : k);
        f.mid += (m - f.mid) * k;
        f.high += (h - f.high) * k;
        f.kick = kick ? 1 : f.kick * expf(-dt * 7);
        f.dt = dt;
        f.t = fmodf(f.t + dt * (.5f + f.mid * 1.3f), 20000);

        /* position: arrows + tilt */
        ax = clampf(ax + (arrow[1] - arrow[0]) * dt * 1.5f, -1, 1);
        ay = clampf(ay + (arrow[3] - arrow[2]) * dt * 1.5f, -1, 1);
        float tx = ax, ty = ay;
        if (tilt_on && acc_ok) {
            if (!have_zero) { zero[0] = acc[0]; zero[1] = acc[1]; have_zero = 1; }
            tx += (acc[0] - zero[0]) * 2; ty += (acc[1] - zero[1]) * 2;
        }
        f.tx += (clampf(tx, -1, 1) - f.tx) * k;
        f.ty += (clampf(ty, -1, 1) - f.ty) * k;

        seq_run(dt / period);
        cur = pic[top];
        scenes[scene](&f);
        for (int i = 0; i < NFX; i++) fx[i] = held[i] || lock_on[i];
        effects(top, fx, &f, t);
        if (trans_p < 1) { /* the picture that is leaving goes on moving */
            int was[NFX];
            if (old_scene == scene) memcpy(pic[!top], pic[top], sizeof pic[0]);
            else { cur = pic[!top]; scenes[old_scene](&f); }
            for (int i = 0; i < NFX; i++) was[i] = held[i] || old_fx[i];
            effects(!top, was, &f, t);
        }
        blit();
        if (panic && t - panic > .3) {
            int w = (t - panic) / PANIC * SW;
            dim(0, SH - 18, SW, SH);
            text(8, SH - 17, "HOLD TO RESET EVERYTHING", 0xFFFF);
            for (int y = SH - 4; y < SH; y++)
                for (int x = 0; x < w && x < SW; x++) screen[y][x] = 0xFE60;
        } else if (help) draw_help(page);
        else if (edit) draw_editor(sel, period);
        if (!(panic && t - panic > .3) && !help && t < msg_until) {
            dim(0, SH - 18, SW, SH);
            text(8, SH - 15, msg, 0xFFFF);
        }
        double w0 = now();
        if (pwrite(fb, screen, sizeof screen, 0) != sizeof screen) { perror("screen"); break; }
        double w1 = now();

        st_work += w0 - t; st_write += w1 - w0; st_n++;
        if (stats && w1 - st_t > 2) {
            char on[NFX + 1] = {0};
            for (int i = 0; i < NFX; i++) on[i] = '0' + fx[i];
            fprintf(stderr, "beats %d fps %.1f draw %.1fms write %.1fms | %s rms %.0f bass %.2f mid %.2f high %.2f | tilt %.2f %.2f | scene %d pal %d tempo %.0f step %d.%d fx %s\n",
                    beats, st_n / (w1 - st_t), st_work * 1000 / st_n, st_write * 1000 / st_n, live ? "MIC" : "INTERNAL",
                    rms, f.bass, f.mid, f.high, f.tx, f.ty, scene + 1, palette, 60 / period, which + 1, playing ? at + 1 : 0, on);
            st_t = w1; st_work = st_write = 0; st_n = 0;
        }
        next += 1.0 / FPS;
        if (next < w1) next = w1;
        else usleep((next - w1) * 1e6);
    }
    quit = 1;
    mic_stop();
    if (have_saved && pwrite(fb, saved, sizeof saved, 0) < 0) perror("restoring the screen");
    return 0;
}
