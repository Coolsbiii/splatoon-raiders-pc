/* The gyro zero-drift correction of runtime/motion_fusion.c, on synthetic samples. Build and run from the repository
 * root with the MSYS2 UCRT64 Clang:
 *   clang -std=gnu11 -O1 -Iruntime tests/motion_fusion.c -o build/tests/motion_fusion.exe && build/tests/motion_fusion.exe
 */
#include "../runtime/motion_fusion.c"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>

void plat_mutex_init(PlatMutex *m) { m->p = NULL; }
void plat_mutex_lock(PlatMutex *m) { assert(!m->p); m->p = m; }
void plat_mutex_unlock(PlatMutex *m) { assert(m->p); m->p = NULL; }
void plat_mutex_lock_shared(PlatMutex *m) { plat_mutex_lock(m); }
void plat_mutex_unlock_shared(PlatMutex *m) { plat_mutex_unlock(m); }
void plat_once(PlatOnce *o, void (*fn)(void *), void *arg) { (void)o; fn(arg); }
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}
_Noreturn void rt_fatal(const char *fmt, ...) { (void)fmt; abort(); }

static const double down[3] = {0, 0, -1};
static uint64_t t = 1000000000ull;

static void feed(MotionFusion *m, const double gyro[3], int samples) {
    for (int i = 0; i < samples; i++) motion_feed(m, down, gyro, t += 4000000);
}

static double angle_z(MotionFusion *m) {
    MotionState s;
    assert(motion_read(m, &s, 1, t + 1000000) == 1);
    return s.angle[2];
}

static double noise(double sd) {   // close to normal: the sum of 12 uniform values
    double u = 0;
    for (int i = 0; i < 12; i++) u += (double)rand() / RAND_MAX;
    return (u - 6) * sd;
}

// 20 s of a flat controller turning about z at turn rad/s with a gyro bias, sensor noise that differs from sample to
// sample, a hand's tremor at 9 Hz (amplitude in rad/s) and an accelerometer that reads g at rest: the bias learnt.
static double learnt(double bias, double turn, double gyro_sd, double acc_sd, double tremor, double g) {
    MotionFusion *m = motion_new();
    srand(3);
    for (int i = 0; i < 5000; i++) {
        double w = tremor * sin(i * 0.004 * 2 * M_PI * 9);
        double r[3] = {w + noise(gyro_sd), w + noise(gyro_sd), bias + turn + w + noise(gyro_sd)};
        double a[3] = {noise(acc_sd), noise(acc_sd), -g + noise(acc_sd)};
        motion_feed(m, a, r, t += 4000000);
    }
    double b = m->bias[2];
    free(m);
    return b;
}

int main(void) {
    int fails = 0;
    // Real sensors at rest: an accelerometer a few percent off and noisy samples still let the bias be learnt.
    static const struct { const char *name; double bias, turn, gyro_sd, acc_sd, tremor, g; } cases[] = {
        {"accelerometer reads 1.04 G", 0.02, 0, 0.002, 0.003, 0, 1.04},
        {"accelerometer reads 0.92 G", 0.02, 0, 0.002, 0.003, 0, 0.92},
        {"noisy gyro", 0.02, 0, 0.01, 0.003, 0, 1},
        {"noisy accelerometer", 0.02, 0, 0.002, 0.015, 0, 1},
        // Slow aiming in a hand is no bias, however even the turn is.
        {"aiming at 3 degrees a second", 0, 0.052, 0.002, 0.003, 0.05, 1},
        {"aiming at 8 degrees a second", 0, 0.14, 0.002, 0.003, 0.05, 1},
        {"aiming at 8 degrees a second, noisy hand", 0, 0.14, 0.02, 0.01, 0, 1},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        double b = learnt(cases[i].bias, cases[i].turn, cases[i].gyro_sd, cases[i].acc_sd, cases[i].tremor, cases[i].g);
        printf("%s: bias %.5f rad/s learnt of %.5f\n", cases[i].name, b, cases[i].bias);
        fails += fabs(b - cases[i].bias) >= 0.002;
    }
    // A controller lying flat whose gyro reads 0.03 rad/s about z: after 3 s at rest the bias is learnt, and 4 s more
    // turn the angle by almost nothing (uncorrected, 0.03 rad/s for 4 s is 0.019 revolutions).
    MotionFusion *m = motion_new();
    const double bias[3] = {0, 0, 0.03}, turn[3] = {0, 0, M_PI / 2 + 0.03};
    feed(m, bias, 750);
    double a0 = angle_z(m);
    feed(m, bias, 1000);
    double drift = angle_z(m) - a0;
    printf("at rest with a 0.03 rad/s bias: %.5f rev in 4 s\n", drift);
    fails += fabs(drift) >= 0.002;
    // A real turn of 90 degrees a second afterwards still reads a quarter turn in a second.
    double a1 = angle_z(m);
    feed(m, turn, 250);
    double quarter = angle_z(m) - a1;
    printf("quarter turn after learning: %.5f rev\n", quarter);
    fails += fabs(quarter - 0.25) >= 0.003;

    // A steady turn is not still: 90 degrees a second for 5 s teaches no bias.
    MotionFusion *s = motion_new();
    const double steady[3] = {0, 0, M_PI / 2};
    feed(s, steady, 1250);
    double b0 = angle_z(s);
    feed(s, steady, 250);
    double steady_turn = angle_z(s) - b0;
    printf("steady turn: %.5f rev in 1 s (bias %.5f rad/s)\n", steady_turn, s->bias[2]);
    fails += fabs(steady_turn - 0.25) >= 0.001 || s->bias[2] != 0;

    // A hand holding it trembles: 0.05 rad/s of noise around a 0.03 rad/s bias teaches nothing.
    MotionFusion *h = motion_new();
    srand(1);
    for (int i = 0; i < 2500; i++) {
        double g[3];
        for (int k = 0; k < 3; k++) g[k] = bias[k] + 0.05 * (2.0 * rand() / RAND_MAX - 1);
        motion_feed(h, down, g, t += 4000000);
    }
    printf("trembling hand: bias %.5f rad/s after 10 s\n", h->bias[2]);
    fails += fabs(h->bias[2]) >= 0.0005;

    // The same hand with a bias about x, the tilt: gravity shows it, so after 60 s it is gone although the controller
    // never rested, and a real tilt and back still ends where it began.
    MotionFusion *p = motion_new();
    for (int i = 0; i < 15000; i++) {
        double g[3] = {0.03, 0, 0}, a[3] = {0, 0, -1};
        for (int k = 0; k < 3; k++) g[k] += 0.05 * (2.0 * rand() / RAND_MAX - 1), a[k] += 0.04 * (2.0 * rand() / RAND_MAX - 1);
        motion_feed(p, a, g, t += 4000000);
    }
    printf("trembling hand, tilt bias: %.5f rad/s left of 0.03 after 60 s\n", 0.03 - p->bias[0]);
    fails += fabs(0.03 - p->bias[0]) >= 0.004;
    MotionFusion *q = motion_new();
    double pitch = 0;
    for (int i = 0; i < 15000; i++) {   // +-30 degrees every 4 s, no bias
        double rate = 0.8 * cos(i * 0.004 * M_PI / 2), g[3] = {rate, 0, 0};
        pitch += rate * 0.004;
        double a[3] = {0, -sin(pitch), -cos(pitch)};
        motion_feed(q, a, g, t += 4000000);
    }
    printf("tilting without a bias: learnt %.5f rad/s\n", q->bias[0]);
    fails += fabs(q->bias[0]) >= 0.004;

    // The measurement the player asks for, in a trembling hand: it finds the bias about z, which nothing else does
    // without rest, and hands it out once. One made while the controller turns is refused and changes nothing.
    MotionFusion *c = motion_new();
    double kept[3] = {0};
    motion_calibrate(c, t);
    for (int i = 0; i < 700; i++) {
        double g[3];
        for (int k = 0; k < 3; k++) g[k] = bias[k] + 0.05 * (2.0 * rand() / RAND_MAX - 1);
        motion_feed(c, down, g, t += 4000000);
    }
    int state = motion_calib_state(c, t), took = motion_bias_take(c, kept), again = motion_bias_take(c, kept);
    printf("calibrated in the hand: bias %.5f rad/s of 0.03\n", kept[2]);
    fails += state != MOTION_CALIB_DONE || took != 1 || again != 0 || fabs(kept[2] - 0.03) >= 0.004;
    motion_calibrate(c, t);
    for (int i = 0; i < 700; i++) {
        double g[3] = {0, 0, sin(i * 0.01)};
        motion_feed(c, down, g, t += 4000000);
    }
    fails += motion_calib_state(c, t) != MOTION_CALIB_FAILED || motion_bias_take(c, kept) || fabs(c->bias[2] - 0.03) >= 0.004;
    motion_calibrate(c, t);   // no samples come
    fails += motion_calib_state(c, t + 1000000000) != MOTION_CALIB_RUNNING ||
             motion_calib_state(c, t + 7000000000) != MOTION_CALIB_FAILED;
    // The next run starts with the kept bias: no drift from the first second on, in the hand too.
    MotionFusion *n = motion_new();
    motion_bias_set(n, bias);
    feed(n, bias, 1);
    double n0 = angle_z(n);
    feed(n, bias, 200);
    fails += fabs(angle_z(n) - n0) >= 0.0001 || motion_bias_take(n, kept);
    // The bias learnt at rest is handed out too, once.
    MotionFusion *r = motion_new();
    feed(r, bias, 2500);
    fails += motion_bias_take(r, kept) != 1 || fabs(kept[2] - 0.03) >= 0.003;
    int more = 0;
    for (int i = 0; i < 10; i++) feed(r, bias, 250), more += motion_bias_take(r, kept);
    fails += more > 1;   // at most once more, when it has settled further

    // Held raised by 50 degrees with the tilt set to that, turning about the vertical: the game sees a flat controller
    // turning about its z axis. Raised 10 degrees more, it sees 10.
    MotionFusion *phone = motion_new();
    MotionState hs;
    const double deg = M_PI / 180, held[3] = {0, -sin(50 * deg), -cos(50 * deg)};
    const double pan[3] = {0, M_PI / 2 * sin(50 * deg), M_PI / 2 * cos(50 * deg)}, up[3] = {10 * deg, 0, 0};
    motion_tilt_set(phone, 50 * deg);
    motion_feed(phone, held, pan, t += 4000000);
    for (int i = 0; i < 250; i++) motion_feed(phone, held, pan, t += 4000000);
    assert(motion_read(phone, &hs, 1, t) == 1);
    printf("raised 50 degrees, tilt 50: acceleration (%.3f %.3f %.3f), turned (%.3f %.3f %.3f)\n", hs.acc[0], hs.acc[1],
           hs.acc[2], hs.angle[0], hs.angle[1], hs.angle[2]);
    fails += fabs(hs.acc[1]) > 1e-5 || fabs(hs.acc[2] + 1) > 1e-5 || fabs(hs.angle[1]) > 1e-4 ||
             fabs(hs.angle[2] - 0.25) > 0.002 || fabs(hs.dir[8] - 1) > 1e-3 || fabs(hs.dir[1] - 1) > 0.01;
    for (int i = 1; i <= 250; i++) {
        double p = (50 + i * 0.04) * deg, a[3] = {0, -sin(p), -cos(p)};
        motion_feed(phone, a, up, t += 4000000);
    }
    assert(motion_read(phone, &hs, 1, t) == 1);
    fails += fabs(hs.dir[5] - sin(10 * deg)) > 0.01 || fabs(hs.acc[1] + sin(10 * deg)) > 1e-3;

    // Another controller: the bias is forgotten.
    motion_bias_reset(m);
    fails += m->bias[2] != 0;
    printf(fails ? "motion_fusion: %d FAILED\n" : "motion_fusion: ok\n", fails);
    return fails != 0;
}
