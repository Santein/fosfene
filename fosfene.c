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
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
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
static uint8_t cur[H][W], out[H][W], prev[H][W];
static uint16_t screen[SH][SW], saved[SH][SW], pal[256];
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
    for (int i = 0; i < 256; i++) {
        int s = i / 64, f = i % 64, c[3];
        for (int k = 0; k < 3; k++) {
            int a = stop[s] >> (16 - 8 * k) & 255, b = stop[s + 1] >> (16 - 8 * k) & 255;
            c[k] = a + (b - a) * f / 63;
        }
        pal[i] = (c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3;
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
    memcpy(prev, cur, sizeof cur);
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
    memcpy(cur, heat, sizeof cur);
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
    memset(cur, 0, sizeof cur);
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
    memset(cur, 0, sizeof cur);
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

static void (*const scenes[])(const Frame *) = {
    scene_plasma, scene_tunnel, scene_echo, scene_stars, scene_fire, scene_kaleido, scene_blobs, scene_spectrum,
    scene_ridges, scene_aurora};
static const char *scene_name[] = {"PLASMA", "TUNNEL", "ECHO", "STARS", "FIRE", "KALEIDOSCOPE", "BLOBS", "SPECTRUM",
                                   "RIDGES", "AURORA"};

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
static void effects(const int *on, const Frame *f, double t) {
    static double last_flash;
    static uint8_t tmp[H][W], trail[H][W];
    static float zoom = 1, wave, cycle;
    uint8_t *px = (uint8_t *)out;
    memcpy(out, cur, sizeof out);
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
        memcpy(trail, out, sizeof trail);
    } else memset(trail, 0, sizeof trail);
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
}

static void blit(void) {
    for (int y = 0; y < H; y++) {
        uint16_t *d = screen[y * 2];
        for (int x = 0; x < W; x++) d[x * 2] = d[x * 2 + 1] = pal[out[y][x]];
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
#define PAGES 4
static void draw_help(int page) {
    static const char *name[PAGES] = {"SCENES", "EFFECTS", "COLOURS & MOVES", "SOUND & MORE"};
    static const char *scene_key[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
    static const char *fx_key[] = {"A", "S", "D", "F", "G"};
    static const struct { const char *key, *what; } list[2][5] = {
        {{"P", "next palette"}, {"SHIFT + P", "random colours"}, {"Z X C V", "move left, down, right, up"},
         {"T", "tilt on or off, and re-centre"}},
        {{"SPACE", "tap the tempo, for quiet rooms"}, {"M", "microphone on or off"},
         {"BACKSPACE", "all effects off"}, {"BACKSPACE 3 s", "reset everything"}, {"ESC", "quit"}}};
    char n[24];
    dim(0, 0, SW, SH); dim(0, 0, SW, SH);
    title(10, 5, name[page], 0xFFFF);
    snprintf(n, sizeof n, "%d/%d", page + 1, PAGES);
    text(SW - 28, 11, n, GREY);
    if (page == 0)
        for (int i = 0; i < 10; i++) text(keycap(22 + i / 5 * 150, 39 + i % 5 * 21, scene_key[i]), 39 + i % 5 * 21, scene_name[i], 0xFFFF);
    else if (page == 1) {
        text(70, 34, "HOLD", CYAN); text(190, 34, "ALT + HOLD", CYAN);
        for (int i = 0; i < 5; i++) {
            int y = 50 + i * 16;
            keycap(22, y, fx_key[i]);
            text(70, y, fx_name[i], i == STROBE ? YELLOW : 0xFFFF); text(190, y, fx_name[i + 5], 0xFFFF);
        }
        text(keycap(22, 134, "FN"), 134, "+ key: stays on, again: off", 0xFFFF);
        text(226, 134, "flashing light", YELLOW);
    } else
        for (int i = 0; i < 5 && list[page - 2][i].key; i++) {
            keycap(22, 39 + i * 21, list[page - 2][i].key);
            text(122, 39 + i * 21, list[page - 2][i].what, 0xFFFF);
        }
    text(10, SH - 15, "< Z", page ? CYAN : 0x4208); text(34, SH - 15, "page", GREY);
    text(64, SH - 15, "C >", page < PAGES - 1 ? CYAN : 0x4208);
    text(SW - 58, SH - 15, "H", CYAN); text(SW - 46, SH - 15, "close", GREY);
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
    pthread_t th;
    mic_start();
    if (!pthread_create(&th, NULL, imu_thread, NULL)) pthread_detach(th);

    int scene = 0, help = 0, page = 0, mic_on = 1, tilt_on = 1, have_zero = 0, beats = 0, shift = 0;
    int held[NFX] = {0}, lock_on[NFX] = {0}, fx[NFX], alt = 0, fn = 0, arrow[4] = {0};
    float zero[2] = {0}, ax = 0, ay = 0, period = .5f;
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
                scene = ev.code - KEY_1; SAY("%d %s", (scene + 1) % 10, scene_name[scene]); break;
            case KEY_P:
                if (shift) { random_palette(); SAY("COLOURS: RANDOM"); break; }
                palette = (palette + 1) % NPAL; make_palette(pal_stop[palette]);
                SAY("COLOURS: %s", pal_name[palette]); break;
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
                SAY("TEMPO %d BPM", (int)(60 / period + .5f)); break;
            }
        }
        if (r < 0 && errno != EAGAIN && errno != EINTR) { perror("keyboard"); break; }

        if (panic && t - panic >= PANIC) { /* back to how it starts */
            panic = 0;
            scene = palette = help = 0;
            make_palette(pal_stop[0]);
            memset(held, 0, sizeof held); memset(lock_on, 0, sizeof lock_on); memset(arrow, 0, sizeof arrow); memset(cur, 0, sizeof cur);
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

        scenes[scene](&f);
        for (int i = 0; i < NFX; i++) fx[i] = held[i] || lock_on[i];
        effects(fx, &f, t);
        blit();
        if (panic && t - panic > .3) {
            int w = (t - panic) / PANIC * SW;
            dim(0, SH - 18, SW, SH);
            text(8, SH - 17, "HOLD TO RESET EVERYTHING", 0xFFFF);
            for (int y = SH - 4; y < SH; y++)
                for (int x = 0; x < w && x < SW; x++) screen[y][x] = 0xFE60;
        } else if (help) draw_help(page);
        else if (t < msg_until) {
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
            fprintf(stderr, "beats %d fps %.1f draw %.1fms write %.1fms | %s rms %.0f bass %.2f mid %.2f high %.2f | tilt %.2f %.2f | scene %d pal %d tempo %.0f fx %s\n",
                    beats, st_n / (w1 - st_t), st_work * 1000 / st_n, st_write * 1000 / st_n, live ? "MIC" : "INTERNAL",
                    rms, f.bass, f.mid, f.high, f.tx, f.ty, scene + 1, palette, 60 / period, on);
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
