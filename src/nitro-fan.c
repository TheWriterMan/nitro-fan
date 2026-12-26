// nitro-fan: fan control for the Acer Nitro 5 AN515-52, slower than Acer's own curve too, down to standing still.
// How the fan chip works, and where every number here comes from: docs/fan-chip.md.
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define VERSION "1.0.0"
#define FIRMWARE "1.26"  // the fan chip's firmware this was worked out on (it comes with BIOS 1.28)
// Acer publishes the same BIOS 1.28 file, byte for byte, for both.
static const char *const models[] = {"Nitro AN515-52", "Nitro AN515-53", NULL};

static const char *conf_path = "/etc/nitro-fan.conf";
static const char *run_dir = "/run/nitro-fan";
static const char *lock_path = "/run/nitro-fan.lock";
static const char *conf_lock_path = "/run/nitro-fan-conf.lock";
static const char *sys_cpu = "/sys/devices/system/cpu";
static const char *sys_dmi = "/sys/class/dmi/id";

static double seconds(clockid_t c) { struct timespec t; clock_gettime(c, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void nap_ms(long ms) { nanosleep(&(struct timespec){ms / 1000, ms % 1000 * 1000000}, NULL); }

// ---------------------------------------------------------------- the chip

#define WINDOW 0xFC7E0000UL  // the page of physical memory that shows the chip's memory
#define EC(n) chip[0x800 + (n)]
#define MAIL_CTL chip[0xD82]  // bit 0 taken, bit 1 go
#define MAIL_ANSWER chip[0xD83]
#define MAIL_CMD chip[0xD8B]
#define MAIL_DATA (&chip[0xD8C])
#define AUTOMATIC (EC(0xAB) & 8)

enum { CPU, GPU };
static const uint16_t fan_page[2] = {0x8100, 0x8200};
#define DUTY 0x02   // motor power, %
#define ORDER 0x2B  // wanted speed, in 100 RPM
#define ORDER_MAX 59
#define ORDER_MIN 6  // the slowest speed both fans hold; under about 400 RPM they stall

static volatile uint8_t *chip;

static int rpm(int fan) { return fan == CPU ? EC(0x13) | EC(0x14) << 8 : EC(0x15) | EC(0x16) << 8; }
static int temp(int fan) { return fan == CPU ? EC(0xB1) : EC(0xB4); }
static int temp_board(void) { return EC(0xB3); }

static int dmi_is(const char *what, const char *const want[]) {
    char p[128], v[64] = "";
    snprintf(p, sizeof p, "%s/%s", sys_dmi, what);
    FILE *f = fopen(p, "r");
    if (f) { if (!fgets(v, sizeof v, f)) v[0] = 0; fclose(f); }
    v[strcspn(v, "\n")] = 0;
    for (int i = 0; want[i]; i++) if (!strcmp(v, want[i])) return 1;
    fprintf(stderr, "nitro-fan: %s is \"%s\", this program knows only \"%s\"\n", what, v, want[0]);
    return 0;
}

static int open_chip(void) {
    if (chip) return 0;
    // The addresses belong to this model and firmware. On another laptop they are somebody else's registers.
    if (!dmi_is("product_name", models)) return -1;
    if (!dmi_is("ec_firmware_release", (const char *const[]){FIRMWARE, NULL})) {
        fprintf(stderr, "Update to Acer's BIOS 1.28, or see \"Which laptops\" in the README.\n");
        return -1;
    }
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "nitro-fan: /dev/mem: %s%s\n", strerror(errno),
                geteuid() ? " (run it with sudo)" : errno == EPERM ? " (Secure Boot locks it: switch Secure Boot off in the BIOS)" : "");
        return -1;
    }
    void *m = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, WINDOW);
    int e = errno;
    close(fd);
    if (m == MAP_FAILED) { fprintf(stderr, "nitro-fan: the chip's memory: %s\n", strerror(e)); return -1; }
    chip = m;
    if (chip[0xD80] != 0x5A || chip[0xD81] != 0xA5) {  // the firmware's own mark in front of its mailbox
        fprintf(stderr, "nitro-fan: the fan chip isn't where it should be, nothing done\n");
        munmap(m, 0x1000);
        chip = NULL;
        return -1;
    }
    return 0;
}

// The mailbox and the address bytes are shared, so one user at a time.
static int hold_file(const char *path) {
    int lock = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    while (lock >= 0 && flock(lock, LOCK_EX) && errno == EINTR) {}
    return lock;
}
static int hold(void) { return hold_file(lock_path); }
static void let_go(int lock) { if (lock >= 0) close(lock); }

static int wait_for_chip(void) {  // it answers in about 4 ms; ACPI waits a second
    for (int i = 0; i < 500; i++) {
        if (!(MAIL_CTL & 2)) return 0;
        nap_ms(2);
    }
    return -1;
}

// Like the ACPI method ERCD. `at` is the address for B0 and B1, 0 for none. -1: no answer.
static int command(uint16_t at, uint8_t cmd, uint8_t data, uint8_t data2) {
    int r;
    if (wait_for_chip()) return -1;  // still busy with one that timed out: writing now would mix the two
    if (at) {
        EC(0x5D) = at & 0xFF;
        EC(0x5E) = at >> 8;
    }
    MAIL_CTL |= 1;
    MAIL_CMD = cmd;
    MAIL_DATA[0] = data;
    MAIL_DATA[1] = data2;
    MAIL_CTL |= 2;
    if (wait_for_chip()) return -1;  // still pending, so it stays taken until the next one that gets through
    r = MAIL_ANSWER;
    MAIL_CTL &= ~1;
    return r;
}

static int value(int fan, int what) { return command(fan_page[fan] | what, 0xB0, 0x5F, 0); }
static int set_value(int fan, int what, uint8_t v) { return command(fan_page[fan] | what, 0xB1, 0x5F, v); }

// 0 is off, anything else at least the slowest steady speed.
static int order_of(int percent) {
    if (percent <= 0) return 0;
    int o = (percent * ORDER_MAX + 50) / 100;
    return o < ORDER_MIN ? ORDER_MIN : o > ORDER_MAX ? ORDER_MAX : o;
}

// Motor power that gives about this speed, so that a fan goes there at once. The chip trims it from there, 2 % at a time.
static int duty_of(int order) {
    static const int at[][2] = {{0, 0}, {6, 10}, {10, 14}, {16, 20}, {24, 30}, {41, 57}, {ORDER_MAX, 100}};
    for (int i = 1;; i++)
        if (order <= at[i][0]) return at[i - 1][1] + (order - at[i - 1][0]) * (at[i][1] - at[i - 1][1]) / (at[i][0] - at[i - 1][0]);
}

// Gives the fans an order of our own. 0 when the chip took it.
static int fans_to(const int order[2]) {
    int lock = hold(), r = -1;
    if (value(CPU, ORDER) < 0) { let_go(lock); return -1; }  // don't take from the chip what can't be given an order
    for (int try = 0; try < 5 && r; try++) {
        EC(0xAB) &= ~8;
        r = 0;
        for (int f = CPU; f <= GPU; f++) {  // the order first: with an order of 0 the chip clears the power on its next round
            int is = value(f, ORDER);
            if (is < 0) { let_go(lock); return -1; }  // no answer: the caller tries again
            if (is != order[f] || (order[f] && !rpm(f)) || !order[f]) {
                set_value(f, ORDER, order[f]);
                set_value(f, DUTY, duty_of(order[f]));
            }
        }
        nap_ms(20);
        for (int f = CPU; f <= GPU; f++) if (value(f, ORDER) != order[f]) r = -1;
        if (AUTOMATIC) r = -1;
    }
    let_go(lock);
    return r;
}

static int fans_to_chip(void) {
    int lock = hold(), r = -1;
    for (int try = 0; try < 2 && (r < 0 || !AUTOMATIC); try++) {
        r = command(0, 0x46, 0x84, 0);
        nap_ms(5);
    }
    let_go(lock);
    return r < 0 || !AUTOMATIC ? -1 : 0;
}

// ---------------------------------------------------------------- the settings

enum { AUTO, OFF, FIXED, CURVE };
static const char *const mode_name[] = {"auto", "off", "fixed", "curve"};
#define POINTS 16
struct curve { int n, t[POINTS], p[POINTS]; };
struct conf {
    int mode, fixed[2];
    struct curve curve[2];
    int hysteresis, rescue, keep, slow_cpu, slow_gpu;
    char slow_gpu_command[256];
};
static const struct conf defaults = {
    .mode = CURVE, .fixed = {10, 10},
    .curve = {{4, {60, 70, 80, 90}, {10, 25, 50, 100}}, {4, {60, 70, 80, 90}, {10, 25, 50, 100}}},
    .hysteresis = 5, .rescue = 90,
};

static int number(const char *s, int low, int high, int *to) {
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s) return -1;
    if (*end == '%') end++;
    while (isspace((unsigned char)*end)) end++;
    if (*end || v < low || v > high) return -1;
    *to = v;
    return 0;
}

// "60:10 70:25 90:100": temperature:percent, both rising
static int read_curve(const char *s, struct curve *to) {
    struct curve c = {0};
    for (int used; *s; s += used) {
        while (isspace((unsigned char)*s) || *s == ',') s++;
        if (!*s) break;
        if (c.n == POINTS || sscanf(s, "%d:%d%n", &c.t[c.n], &c.p[c.n], &used) != 2) return -1;
        if (s[used] && !isspace((unsigned char)s[used]) && s[used] != ',') return -1;
        if (c.t[c.n] < 0 || c.t[c.n] > 100 || c.p[c.n] < 0 || c.p[c.n] > 100) return -1;
        if (c.n && (c.t[c.n] <= c.t[c.n - 1] || c.p[c.n] < c.p[c.n - 1])) return -1;
        c.n++;
    }
    if (!c.n) return -1;
    *to = c;
    return 0;
}

static int percent_at(const struct curve *c, double t) {
    if (t <= c->t[0]) return c->p[0];
    for (int i = 1; i < c->n; i++)
        if (t <= c->t[i]) return c->p[i - 1] + (t - c->t[i - 1]) * (c->p[i] - c->p[i - 1]) / (c->t[i] - c->t[i - 1]) + 0.5;
    return c->p[c->n - 1];
}

static int set_key(struct conf *c, const char *k, const char *v) {
    if (!strcmp(k, "mode")) {
        for (int i = 0; i < 4; i++) if (!strcmp(v, mode_name[i])) { c->mode = i; return 0; }
        return -1;
    }
    if (!strcmp(k, "cpu")) return number(v, 0, 100, &c->fixed[CPU]);
    if (!strcmp(k, "gpu")) return number(v, 0, 100, &c->fixed[GPU]);
    if (!strcmp(k, "cpu_curve")) return read_curve(v, &c->curve[CPU]);
    if (!strcmp(k, "gpu_curve")) return read_curve(v, &c->curve[GPU]);
    if (!strcmp(k, "hysteresis")) return number(v, 0, 30, &c->hysteresis);
    if (!strcmp(k, "rescue_at")) return !strcmp(v, "never") ? (c->rescue = 0) : number(v, 50, 99, &c->rescue);
    if (!strcmp(k, "slow_cpu_at")) return !strcmp(v, "never") ? (c->slow_cpu = 0) : number(v, 50, 99, &c->slow_cpu);
    if (!strcmp(k, "slow_gpu_at")) return !strcmp(v, "never") ? (c->slow_gpu = 0) : number(v, 50, 99, &c->slow_gpu);
    if (!strcmp(k, "slow_gpu_command")) {
        if (strlen(v) >= sizeof c->slow_gpu_command) return -1;
        strcpy(c->slow_gpu_command, v);
        return 0;
    }
    if (!strcmp(k, "on_exit")) {
        if (strcmp(v, "auto") && strcmp(v, "keep")) return -1;
        c->keep = *v == 'k';
        return 0;
    }
    return -1;
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    for (char *e = s + strlen(s); e > s && isspace((unsigned char)e[-1]);) *--e = 0;
    return s;
}

// A missing file means the defaults. A mistake in it: said, and -1, so that nobody runs on half of what they wrote.
// Only "mode = auto" counts even then, because the way back to Acer's curve must never be blocked.
static int read_conf(struct conf *to) {
    struct conf c = defaults;
    char *line = NULL;
    size_t size = 0;
    int n = 0, bad = 0;
    FILE *f = fopen(conf_path, "r");
    if (!f && errno != ENOENT) { fprintf(stderr, "nitro-fan: %s: %s\n", conf_path, strerror(errno)); return -1; }
    while (f && getline(&line, &size, f) > 0) {
        n++;
        line[strcspn(line, "\n")] = 0;
        char *k = trim(line);
        if (strncmp(k, "slow_gpu_command", 16)) { k[strcspn(k, "#")] = 0; k = trim(k); }  // a command may contain a #
        char *eq = strchr(k, '=');
        if (!*k) continue;
        if (eq) *eq = 0;
        if (!eq || set_key(&c, trim(k), trim(eq + 1))) { fprintf(stderr, "nitro-fan: %s, line %d: can't use \"%.60s\"\n", conf_path, n, trim(k)); bad = 1; }
    }
    free(line);
    if (f) fclose(f);
    if (bad) {
        if (c.mode == AUTO) to->mode = AUTO;
        return -1;
    }
    *to = c;
    return 0;
}

// Changes keys in the file and leaves the rest of it, comments included, as it is.
static int write_conf(const char *const key[], const char *const val[], int n) {
    char tmp[256], *line = NULL;
    size_t size = 0;
    ssize_t len;
    int done[8] = {0};
    snprintf(tmp, sizeof tmp, "%s.new", conf_path);
    FILE *in = fopen(conf_path, "r"), *out = fopen(tmp, "w");
    if (!out) { fprintf(stderr, "nitro-fan: %s: %s%s\n", tmp, strerror(errno), geteuid() ? " (run it with sudo)" : ""); if (in) fclose(in); return -1; }
    while (in && (len = getline(&line, &size, in)) > 0) {
        char *copy = strdup(line), *k = copy ? trim(copy) : line, *eq = strchr(k, '=');
        int hit = -1;
        if (copy && eq && *k != '#') { *eq = 0; k = trim(k); for (int i = 0; i < n; i++) if (!strcmp(k, key[i])) hit = i; }
        free(copy);
        if (hit < 0) { fputs(line, out); if (line[len - 1] != '\n') fputc('\n', out); }
        else if (!done[hit]++) fprintf(out, "%s = %s\n", key[hit], val[hit]);
    }
    free(line);
    for (int i = 0; i < n; i++) if (!done[i]) fprintf(out, "%s = %s\n", key[i], val[i]);
    if (in) fclose(in);
    int bad = fflush(out) || fsync(fileno(out)) || fchmod(fileno(out), 0644);
    if (fclose(out) || bad || rename(tmp, conf_path)) { perror(conf_path); unlink(tmp); return -1; }
    return 0;
}

// ---------------------------------------------------------------- the controller

static volatile sig_atomic_t leave, reload;
static void on_signal(int s) { if (s == SIGHUP) reload = 1; else leave = 1; }

struct run {
    struct conf c;
    double heat[2];  // averaged over a few seconds: single readings jump by 5 to 10 C
    int percent[2], rescued, hot;
    int cap, top, low;  // the processor's speed limit, kHz
    double gpu_slowed;
};

static void say(const char *what) {
    printf("%s: %s, order %d RPM, turning %d/%d RPM, processor %d C, graphics %d C, board %d C\n", what, AUTOMATIC ? "chip's own curve" : "ours",
           chip[0x92B] * 100, rpm(CPU), rpm(GPU), temp(CPU), temp(GPU), temp_board());
    fflush(stdout);
}

static void decide(struct run *r) {
    // Too hot is judged by the readings themselves, twice in a row; cool again by the averages, which come down slower.
    int limit = r->c.rescue, over = temp(CPU) >= limit || temp(GPU) >= limit || temp_board() >= limit;
    r->hot = over ? r->hot + 1 : 0;
    if (!limit || r->c.mode == AUTO) r->rescued = 0;
    else if (r->hot >= 2 && !r->rescued) { r->rescued = 1; say("too hot, giving the fans to the chip"); }
    else if (r->rescued && !over && r->heat[CPU] < limit - 10 && r->heat[GPU] < limit - 10 && temp_board() < limit - 10) {
        r->rescued = 0;
        say("cool again, taking the fans back");
    }
    for (int f = CPU; f <= GPU; f++) {
        int now = r->percent[f], want;
        if (r->c.mode == OFF) want = 0;
        else if (r->c.mode == FIXED) want = r->c.fixed[f];
        else {
            want = percent_at(&r->c.curve[f], r->heat[f]);
            if (want < now) {  // slower only once it has cooled a few degrees more, so that the speed doesn't hunt
                int later = percent_at(&r->c.curve[f], r->heat[f] + r->c.hysteresis);
                want = later < now ? later : now;
            }
        }
        r->percent[f] = want;
    }
}

static int khz(int cpu, const char *what, int set) {
    char p[160];
    snprintf(p, sizeof p, "%s/cpu%d/cpufreq/%s", sys_cpu, cpu, what);
    FILE *f = fopen(p, set ? "w" : "r");
    int v = -1;
    if (!f) return -1;
    if (set) v = fprintf(f, "%d", set); else if (fscanf(f, "%d", &v) != 1) v = -1;
    fclose(f);
    return v;
}
static void cap_to(struct run *r, int want) {
    r->cap = want;
    for (int c = 0; c < sysconf(_SC_NPROCESSORS_CONF); c++) khz(c, "scaling_max_freq", want);  // one that is switched off is skipped
}

// Optional: less speed instead of more fan. Called once a second.
static void slow_down(struct run *r, double now) {
    if (r->c.slow_cpu && khz(0, "scaling_max_freq", 0) < 0) {
        static int told;
        if (!told++) say("slow_cpu_at can't work here, the processor's speed limit isn't there");
    } else if (r->c.slow_cpu) {
        if (!r->top) {  // a lower limit found at the start is taken as this program's own, from before a restart
            r->top = khz(0, "cpuinfo_max_freq", 0);
            r->low = khz(0, "cpuinfo_min_freq", 0);
            r->cap = khz(0, "scaling_max_freq", 0);
        }
        int over = r->heat[CPU] - r->c.slow_cpu, want = r->cap;
        if (r->heat[CPU] > r->c.slow_cpu) want -= over >= 5 ? 300000 : 100000;
        else if (r->heat[CPU] < r->c.slow_cpu - 4) want += 100000;
        want = want < r->low ? r->low : want > r->top ? r->top : want;
        if (want != r->cap) cap_to(r, want);
    } else if (r->top) {
        cap_to(r, r->top);
        r->top = 0;
    }
    if (r->c.slow_gpu && *r->c.slow_gpu_command && temp(GPU) >= r->c.slow_gpu && now - r->gpu_slowed > 60) {
        r->gpu_slowed = now;
        say("the graphics card is hot, running slow_gpu_command");
        char cmd[300];
        snprintf(cmd, sizeof cmd, "(%s\n) &", r->c.slow_gpu_command);
        if (system(cmd)) {}
    }
}

static void state_json(FILE *f, const char *mode, const int percent[2], int rescued) {
    fprintf(f, "{\"version\":\"%s\",\"mode\":\"%s\",\"rescued\":%s,\"automatic\":%s,"
               "\"cpu\":{\"rpm\":%d,\"percent\":%d,\"temp\":%d},\"gpu\":{\"rpm\":%d,\"percent\":%d,\"temp\":%d},\"board_temp\":%d}\n",
            VERSION, mode, rescued ? "true" : "false", AUTOMATIC ? "true" : "false", rpm(CPU), percent[CPU], temp(CPU),
            rpm(GPU), percent[GPU], temp(GPU), temp_board());
}

static void write_state(const struct run *r) {
    char p[160], tmp[170];
    snprintf(p, sizeof p, "%s/status.json", run_dir);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    state_json(f, mode_name[r->c.mode], r->percent, r->rescued);
    if (!fclose(f) && !chmod(tmp, 0644)) rename(tmp, p);
}

// Called once a second. When a fan slows down, the chip lowers its power while it is still coasting, and at low speeds it doesn't
// always raise it again: the fan sinks far below its order or stands still. So: 3 s under 80 % of the order, and it gets the
// power for that speed again; 5 s at a standstill, and it gets the chip's own power for starting a fan.
static void hold_speed(const int order[2], int slow[2]) {
    static double told = -60;
    for (int f = CPU; f <= GPU; f++) {
        slow[f] = rpm(f) < order[f] * 80 ? slow[f] + 1 : 0;
        if (slow[f] < 3) continue;
        int stands = !rpm(f);
        if (stands && slow[f] < 5) continue;
        slow[f] = 0;
        if (stands && seconds(CLOCK_MONOTONIC) - told > 60) {
            told = seconds(CLOCK_MONOTONIC);
            say(f == CPU ? "the processor's fan stands still, pushing it" : "the graphics card's fan stands still, pushing it");
        }
        int lock = hold(), power = stands ? 30 : duty_of(order[f]);
        if (value(f, ORDER) == order[f] && value(f, DUTY) < power) set_value(f, DUTY, power);
        let_go(lock);
    }
}

static int daemon_run(void) {
    struct run r = {.c = defaults, .gpu_slowed = -60, .hot = 1};  // hot at the start counts at once
    int bad = read_conf(&r.c);
    if (bad) r.c.mode = AUTO;
    struct sigaction sa = {.sa_handler = on_signal};
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    mkdir(run_dir, 0755);
    for (int f = CPU; f <= GPU; f++) r.heat[f] = temp(f);
    say(bad ? "mistakes in the settings, so Acer's curve until they are right" : "start");

    int order[2] = {-1, -1}, slow[2] = {0, 0};
    double next = 0, told = -60;
    while (!leave) {
        double now = seconds(CLOCK_MONOTONIC);
        if (reload) {
            reload = 0;
            if (!read_conf(&r.c)) say(mode_name[r.c.mode]);
            else say(r.c.mode == AUTO ? "auto" : "mistakes in the settings, keeping the ones from before");
            next = 0;
        }
        int second = now >= next, ours;
        if (second) {
            next = now + 1;
            for (int f = CPU; f <= GPU; f++) r.heat[f] = r.heat[f] * 0.8 + temp(f) * 0.2;
            decide(&r);
            slow_down(&r, now);
        }
        ours = r.c.mode != AUTO && !r.rescued;
        if (!ours) {
            if (!AUTOMATIC && fans_to_chip() && now - told > 10) { told = now; say("the chip did not take the fans back, trying again"); }
            order[CPU] = order[GPU] = -1;
        } else {
            int want[2] = {order_of(r.percent[CPU]), order_of(r.percent[GPU])};
            int changed = want[CPU] != order[CPU] || want[GPU] != order[GPU];
            // The chip takes the fans back at every wake-up, so this looks 20 times a second.
            int taken = AUTOMATIC || chip[0x92B] != want[CPU];
            if (second && !changed && !taken) {  // the graphics card's order isn't in the window
                int lock = hold(), is = value(GPU, ORDER);
                let_go(lock);
                taken = is >= 0 && is != want[GPU];
            }
            if (changed || taken) {
                if (!changed && now - told > 10) { told = now; say("the chip took the fans, taking them back"); }
                int failed = fans_to(want);
                if (failed && now - told > 10) { told = now; say("the chip did not take the order, trying again"); }
                order[CPU] = failed ? -1 : want[CPU];
                order[GPU] = failed ? -1 : want[GPU];
            }
            if (second) hold_speed(want, slow);
        }
        if (second) write_state(&r);
        nap_ms(50);
    }
    if (r.top) cap_to(&r, r.top);
    int failed = 0;
    if (!r.c.keep) for (int i = 0; i < 5 && (failed = fans_to_chip()); i++) {}
    say(failed ? "stopped, but the chip did not take the fans back" : r.c.keep ? "stopped, the fans stay as they are" : "stopped, the chip has the fans");
    char p[160];
    snprintf(p, sizeof p, "%s/status.json", run_dir);
    unlink(p);
    return failed ? 1 : 0;
}

// ---------------------------------------------------------------- the commands

// The daemon's pid, from the lock it holds. 0: not running.
static int daemon_pid(void) {
    char p[160], b[16] = "";
    snprintf(p, sizeof p, "%s/pid", run_dir);
    int fd = open(p, O_RDONLY | O_CLOEXEC), pid = 0;
    if (fd < 0) return 0;
    if (flock(fd, LOCK_SH | LOCK_NB) && read(fd, b, sizeof b - 1) > 0) pid = atoi(b);
    close(fd);
    return pid;
}
static int claim(void) {
    char p[160];
    mkdir(run_dir, 0755);
    snprintf(p, sizeof p, "%s/pid", run_dir);
    int fd = open(p, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0) { perror(p); return -1; }
    if (flock(fd, LOCK_EX | LOCK_NB)) { fprintf(stderr, "nitro-fan: it is already running\n"); return -1; }
    if (ftruncate(fd, 0) || dprintf(fd, "%d\n", getpid()) < 0) { perror(p); return -1; }
    return 0;  // stays open, and so locked, for as long as this runs
}

// The settings once, without a daemon: for early boot, and for `set` when the service is off.
// Nobody watches the heat then, so the fans turn at 10 % at least.
// settle: for so many seconds it sees to it that they get there.
static int settle_ms = 1000;
static int apply_once(int settle) {
    struct run r = {.hot = 1};
    if (open_chip()) return 1;
    int bad = read_conf(&r.c);
    if (!bad && r.c.mode != AUTO) {
        for (int f = CPU; f <= GPU; f++) r.heat[f] = temp(f);
        decide(&r);
    }
    if (!bad && r.c.mode != AUTO && !r.rescued) {
        int want[2];
        for (int f = CPU; f <= GPU; f++) { want[f] = order_of(r.percent[f]); if (!want[f]) want[f] = ORDER_MIN; }
        for (int try = 0; try < 3; try++) if (!fans_to(want)) {
            int slow[2] = {0, 0};
            for (int i = 0; i < settle; i++) { nap_ms(settle_ms); hold_speed(want, slow); }
            return 0;
        }
        fprintf(stderr, "nitro-fan: the chip did not take the order\n");
        bad = 1;
    }
    if (fans_to_chip()) { fprintf(stderr, "nitro-fan: the chip did not take the fans back\n"); return 1; }
    return bad ? 1 : 0;
}

static int change_locked(const char *const key[], const char *const val[], int n) {
    struct conf c = defaults;
    int to_auto = n == 1 && !strcmp(val[0], "auto");  // always possible, also with mistakes in the file
    if (read_conf(&c) && !to_auto) { fprintf(stderr, "Nothing changed. `sudo nitro-fan auto` gives the fans back to Acer's curve.\n"); return 1; }
    for (int i = 0; i < n; i++)
        if (strpbrk(val[i], "\r\n#") || set_key(&c, key[i], val[i])) { fprintf(stderr, "nitro-fan: can't use \"%s\"\n", val[i]); return 2; }
    int unwritten = write_conf(key, val, n);
    if (unwritten && !to_auto) return 1;
    int pid = daemon_pid();
    if (pid && !unwritten) { if (kill(pid, SIGHUP)) { perror("nitro-fan"); return 1; } return 0; }
    if (to_auto) {
        if (unwritten && pid) fprintf(stderr, "The service would take the fans again, so stop it first: sudo systemctl stop nitro-fan\n");
        return open_chip() || fans_to_chip() || unwritten ? 1 : 0;
    }
    int r = apply_once(10);
    if (!r && !AUTOMATIC) fprintf(stderr, "The service isn't running: this was set once, to 10 %% at least, and nothing follows a curve or reacts when it gets hot.\nsudo systemctl enable --now nitro-fan\n");
    return r;
}
static int change(const char *const key[], const char *const val[], int n) {
    int lock = hold_file(conf_lock_path);  // from reading the file to replacing it, so that two commands don't undo each other
    int r = change_locked(key, val, n);
    let_go(lock);
    return r;
}

static int status(int json) {
    char p[160], b[1024];
    struct stat st;
    snprintf(p, sizeof p, "%s/status.json", run_dir);
    FILE *f = fopen(p, "r");
    if (f && !fstat(fileno(f), &st) && time(NULL) - st.st_mtime < 5 && fgets(b, sizeof b, f)) {
        fclose(f);
        if (json) { fputs(b, stdout); return 0; }
        char mode[8] = "", rescued[6] = "";
        int cr, cp, ct, gr, gp, gt, bt;
        if (sscanf(b, "{\"version\":\"%*[^\"]\",\"mode\":\"%7[^\"]\",\"rescued\":%5[a-z],\"automatic\":%*[a-z],\"cpu\":{\"rpm\":%d,\"percent\":%d,\"temp\":%d},"
                      "\"gpu\":{\"rpm\":%d,\"percent\":%d,\"temp\":%d},\"board_temp\":%d", mode, rescued, &cr, &cp, &ct, &gr, &gp, &gt, &bt) != 9) return 1;
        int chips = !strcmp(mode, "auto") || *rescued == 't';
        printf("mode       %s%s\n", mode, *rescued == 't' ? " (too hot: the chip has the fans)" : "");
        if (chips) printf("processor  %3d C  %5d RPM\ngraphics   %3d C  %5d RPM\n", ct, cr, gt, gr);
        else printf("processor  %3d C  %5d RPM  set to %d %%\ngraphics   %3d C  %5d RPM  set to %d %%\n", ct, cr, cp, gt, gr, gp);
        printf("board      %3d C\n", bt);
        return 0;
    }
    if (f) fclose(f);
    if (open_chip()) return 1;
    int percent[2];
    int lock = hold();
    for (int i = CPU; i <= GPU; i++) { int o = value(i, ORDER); percent[i] = o < 0 ? 0 : (o * 100 + ORDER_MAX / 2) / ORDER_MAX; }
    let_go(lock);
    if (json) { state_json(stdout, AUTOMATIC ? "auto" : "last order", percent, 0); return 0; }
    printf("mode       %s (the service isn't running)\nprocessor  %3d C  %5d RPM\ngraphics   %3d C  %5d RPM\nboard      %3d C\n",
           AUTOMATIC ? "auto" : "last order", temp(CPU), rpm(CPU), temp(GPU), rpm(GPU), temp_board());
    return 0;
}

static int usage(FILE *to) {
    fputs("nitro-fan " VERSION ", fan control for the Acer Nitro 5 AN515-52\n\n"
          "  nitro-fan                   what the fans are doing (--json for programs)\n"
          "  nitro-fan set 10            both fans at 10 %\n"
          "  nitro-fan set 10 30         processor's fan at 10 %, graphics card's at 30 %\n"
          "  nitro-fan curve             follow the curves in /etc/nitro-fan.conf\n"
          "  nitro-fan curve \"60:10 80:50 90:100\"\n"
          "                              the same, with a new curve for both: temperature:percent\n"
          "  nitro-fan off               both fans still\n"
          "  nitro-fan auto              Acer's own curve\n"
          "  nitro-fan check             test /etc/nitro-fan.conf for mistakes\n"
          "  nitro-fan daemon | apply    for the service and for early boot\n\n"
          "A choice stays, also after a restart. 1 to 9 % become 10 %, the slowest speed the fans hold.\n", to);
    return to == stderr ? 2 : 0;
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "status";
    if (!strcmp(what, "--json")) return status(1);
    if (!strcmp(what, "status")) return status(argc > 2 && !strcmp(argv[2], "--json"));
    if (!strcmp(what, "--help") || !strcmp(what, "-h") || !strcmp(what, "help")) return usage(stdout);
    if (!strcmp(what, "--version")) return puts("nitro-fan " VERSION) < 0;
    if (!strcmp(what, "check") && argc == 2) { struct conf c; return read_conf(&c) ? 1 : puts("no mistakes") < 0; }
    if (!strcmp(what, "apply") && argc == 2) return apply_once(0);
    if (!strcmp(what, "daemon") && argc == 2) return open_chip() ? 3 : claim() ? 1 : daemon_run();  // 3: trying again won't help
    if ((!strcmp(what, "off") || !strcmp(what, "auto")) && argc == 2)
        return change((const char *[]){"mode"}, (const char *[]){what}, 1);
    if (!strcmp(what, "set") && (argc == 3 || argc == 4))
        return change((const char *[]){"mode", "cpu", "gpu"}, (const char *[]){"fixed", argv[2], argv[argc - 1]}, 3);
    if (!strcmp(what, "curve") && argc == 2) return change((const char *[]){"mode"}, (const char *[]){"curve"}, 1);
    if (!strcmp(what, "curve") && (argc == 3 || argc == 4))
        return change((const char *[]){"mode", "cpu_curve", "gpu_curve"}, (const char *[]){"curve", argv[2], argv[argc - 1]}, 3);
    return usage(stderr);
}
