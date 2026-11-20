/* Synthetic game loop to measure pacing quality, input latency, judder, and CPU burn per mode.
 *   build/tests/pacing_test [fps] [seconds_per_mode]
 * Uses PACER_CONFIG_DIR / PACER_STATE_DIR so it never touches the real config. */
#define _GNU_SOURCE
#include "core.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static uint64_t rng_state = 42;
static uint32_t rng_u32(void) {
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(rng_state >> 32);
}
static double rng_unit(void) { return (double)rng_u32() / 4294967296.0; }
static double rng_normal(double mean, double sd) {
    double u1 = rng_unit();
    double u2 = rng_unit();
    if (u1 < 1e-12) u1 = 1e-12;
    return mean + sd * sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

static int64_t thread_cpu_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static void write_preset(const char *dir, const char *mode, double fps) {
    char p[512], tmp[528];
    snprintf(p, sizeof p, "%s/presets/pacing_test.conf", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "enabled = 1\nfps = %g\nmode = %s\n", fps, mode);
    fclose(f);
    rename(tmp, p);
}

static void busy(int64_t ns) {
    int64_t end = pacer_now_ns() + ns;
    while (pacer_now_ns() < end) {}
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

struct bench_res {
    double avg_fps;
    double ft_sd;
    double ft_p99;
    double ft_max;
    double jitter;
    double in_pres;
    double spin_cpu_pct;
};

static struct bench_res run_mode(const char *cfg, const char *mode, double fps, double secs,
                                 double work_frac, double noise_frac, int spike_mod, double spike_mult) {
    write_preset(cfg, mode, fps);
    pacer_reload_now();
    usleep(50000); /* brief settle */

    double ival = 1e3 / fps;
    size_t cap = (size_t)(fps * secs * 2.0) + 1024;
    double *ft = (double *)malloc(cap * sizeof(double));
    double *lat = (double *)malloc(cap * sizeof(double));
    size_t nft = 0, nlat = 0;

    /* warmup 20 frames so estimators converge before measurement */
    for (int w = 0; w < 20; w++) {
        busy((int64_t)(ival * work_frac * 1e6));
        pacer_pre_present();
        busy(150000);
        pacer_post_present();
    }

    int64_t t_start = pacer_now_ns();
    int64_t t_end = t_start + (int64_t)(secs * 1e9);
    int64_t last = 0;
    int64_t frame_start = pacer_now_ns();
    int64_t work_cpu_total = 0;
    int64_t cpu_t0 = thread_cpu_ns();

    while (pacer_now_ns() < t_end && nft < cap && nlat < cap) {
        double w = rng_normal(ival * work_frac, ival * noise_frac);
        if (w < 0.2) w = 0.2;
        if (spike_mod > 0 && (rng_u32() % (uint32_t)spike_mod) == 0) w *= spike_mult;
        int64_t wc0 = thread_cpu_ns();
        busy((int64_t)(w * 1e6));
        work_cpu_total += thread_cpu_ns() - wc0;

        pacer_pre_present();
        int64_t pres = pacer_now_ns();
        lat[nlat++] = (double)(pres - frame_start) * 1e-6;
        if (last) ft[nft++] = (double)(pres - last) * 1e-6;
        last = pres;

        int64_t pc0 = thread_cpu_ns();
        busy(150000); /* driver present cost */
        work_cpu_total += thread_cpu_ns() - pc0;

        pacer_post_present();
        frame_start = pacer_now_ns();
    }

    int64_t cpu_used = thread_cpu_ns() - cpu_t0;
    int64_t wall_used = pacer_now_ns() - t_start;
    int64_t limiter_cpu = cpu_used > work_cpu_total ? (cpu_used - work_cpu_total) : 0;

    double sum = 0.0, sq = 0.0, mx = 0.0, jit = 0.0;
    for (size_t i = 0; i < nft; i++) {
        sum += ft[i];
        sq += ft[i] * ft[i];
        if (ft[i] > mx) mx = ft[i];
        if (i) jit += fabs(ft[i] - ft[i - 1]);
    }
    double mean = sum / (double)nft;
    double var = sq / (double)nft - mean * mean;
    double sd = var > 0.0 ? sqrt(var) : 0.0;
    qsort(ft, nft, sizeof(double), cmp_double);
    double p99 = ft[(size_t)((double)nft * 0.99)];
    double lsum = 0.0;
    for (size_t i = 0; i < nlat; i++) lsum += lat[i];

    free(ft);
    free(lat);

    struct bench_res r;
    r.avg_fps = 1e3 / mean;
    r.ft_sd = sd;
    r.ft_p99 = p99;
    r.ft_max = mx;
    r.jitter = nft > 1 ? jit / (double)(nft - 1) : 0.0;
    r.in_pres = lsum / (double)nlat;
    r.spin_cpu_pct = wall_used > 0 ? 100.0 * (double)limiter_cpu / (double)wall_used : 0.0;
    return r;
}

int main(int argc, char **argv) {
    double fps = argc > 1 ? atof(argv[1]) : 120.0;
    double secs = argc > 2 ? atof(argv[2]) : 2.5;
    char cwd[512];
    if (!getcwd(cwd, sizeof cwd)) return 1;
    char root[600], cfg[640], pre[680], st[640];
    snprintf(root, sizeof root, "%s/build/tests/sandbox", cwd);
    snprintf(cfg, sizeof cfg, "%s/config", root);
    snprintf(pre, sizeof pre, "%s/presets", cfg);
    snprintf(st, sizeof st, "%s/state", root);
    mkdir(root, 0755); mkdir(cfg, 0755); mkdir(pre, 0755); mkdir(st, 0755);
    setenv("PACER_CONFIG_DIR", cfg, 1);
    setenv("PACER_STATE_DIR", st, 1);
    setenv("PACER_KEY", "pacing_test", 1);
    write_preset(cfg, "smooth", fps);

    pacer_attach(1);

    const char *modes[3] = {"smooth", "latency", "balanced"};
    int bad = 0;

    printf("=== Standard workload: target %.1f fps (%.3f ms), %.1fs per mode ===\n", fps, 1e3 / fps, secs);
    printf("%-9s %8s %8s %8s %8s %8s %10s %8s\n",
           "mode", "avg_fps", "ft_sd", "ft_p99", "ft_max", "jitter", "in->pres", "lim_cpu%");
    for (int i = 0; i < 3; i++) {
        rng_state = 42;
        struct bench_res r = run_mode(cfg, modes[i], fps, secs, 0.35, 0.06, 200, 1.8);
        printf("%-9s %8.2f %8.3f %8.3f %8.3f %8.3f %8.3fms %7.2f%%\n",
               modes[i], r.avg_fps, r.ft_sd, r.ft_p99, r.ft_max, r.jitter, r.in_pres, r.spin_cpu_pct);
        if (fabs(r.avg_fps - fps) > fps * 0.02) {
            printf("  FAIL: %s average off target (%.2f vs %.2f)\n", modes[i], r.avg_fps, fps);
            bad = 1;
        }
    }

    /* Spike-stress workload: heavier jitter + periodic 2.2x spikes to verify no zigzag / spike poisoning */
    printf("\n=== Spike stress workload: target %.1f fps, frequent spikes ===\n", fps);
    printf("%-9s %8s %8s %8s %8s %8s %10s %8s\n",
           "mode", "avg_fps", "ft_sd", "ft_p99", "ft_max", "jitter", "in->pres", "lim_cpu%");
    for (int i = 0; i < 3; i++) {
        rng_state = 1337;
        struct bench_res r = run_mode(cfg, modes[i], fps, secs * 0.6, 0.35, 0.08, 40, 2.0);
        printf("%-9s %8.2f %8.3f %8.3f %8.3f %8.3f %8.3fms %7.2f%%\n",
               modes[i], r.avg_fps, r.ft_sd, r.ft_p99, r.ft_max, r.jitter, r.in_pres, r.spin_cpu_pct);
        if (fabs(r.avg_fps - fps) > fps * 0.03) {
            printf("  FAIL: %s spike-stress average off target\n", modes[i]);
            bad = 1;
        }
    }
    return bad;
}
