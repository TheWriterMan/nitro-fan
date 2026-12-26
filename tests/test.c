// Runs the whole program against a simulated fan chip. No laptop, no root: make test
#define main nitro_main
#include "../src/nitro-fan.c"
#undef main
#include <pthread.h>
#include <stdarg.h>
#include <sys/wait.h>

static int failed, checks;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

// ---- the chip: mailbox, fan values, and a crude motor. In shared memory, so that a daemon in a child sees it too.
struct sim {
    uint8_t page[0x1000], fan[2][256];
    int deaf, deaf_gpu, stall, sag, writes, stop;
    int bad;       // anything the program must never do: an unknown command or address, "go" without "taken"
    int late;      // the next command after one more is run only after 1.2 s
    int torn;      // its bytes were changed meanwhile
    int retake;    // the chip takes the fans back once, just after they were taken from it
    int was_ours;  // the automatic part was seen off
};
static struct sim *sim;

static void run_command(uint8_t cmd, uint16_t at, uint8_t d1, uint8_t d2) {
    volatile uint8_t *m = sim->page;
    int f = at >> 8 == 0x82, lo = at & 0xFF, ok = at >> 8 == 0x81 || at >> 8 == 0x82;
    if (cmd == 0xB0 && d1 == 0x5F && ok) m[0xD83] = sim->fan[f][lo];
    else if (cmd == 0xB1 && d1 == 0x5F && ok && (lo == 0x02 || lo == 0x2B)) {
        if (!(sim->deaf_gpu && f)) { sim->fan[f][lo] = d2; sim->writes++; }
    } else if (cmd == 0x46 && d1 == 0x84) { m[0x8AB] |= 8; sim->fan[0][0x2B] = sim->fan[1][0x2B] = 41; }
    else { sim->bad++; printf("unknown to the chip: %02x at %04x, %02x %02x\n", cmd, at, d1, d2); }
}

static void *chip_thread(void *x) {
    (void)x;
    volatile uint8_t *m = sim->page;
    double retake_at = 0;
    while (!sim->stop) {
        if ((m[0xD82] & 2) && !sim->deaf) {
            uint8_t cmd = m[0xD8B], d1 = m[0xD8C], d2 = m[0xD8D], lo = m[0x85D], hi = m[0x85E];
            if (!(m[0xD82] & 1)) { sim->bad++; printf("not taken: %02x %02x%02x %02x %02x\n", cmd, hi, lo, d1, d2); }
            if (sim->late && !--sim->late) {
                nap_ms(1200);
                if (cmd != m[0xD8B] || d1 != m[0xD8C] || d2 != m[0xD8D] || lo != m[0x85D] || hi != m[0x85E]) sim->torn++;
            }
            run_command(cmd, hi << 8 | lo, d1, d2);
            m[0xD82] &= ~2;
        }
        if (!(m[0x8AB] & 8)) sim->was_ours = 1;
        if (sim->retake && !(m[0x8AB] & 8)) {
            if (!retake_at) retake_at = seconds(CLOCK_MONOTONIC) + 0.005;
            else if (seconds(CLOCK_MONOTONIC) > retake_at) { sim->retake = 0; m[0x8AB] |= 8; sim->fan[0][0x2B] = sim->fan[1][0x2B] = 41; }
        }
        m[0x92B] = sim->fan[0][0x2B];
        for (int f = 0; f < 2; f++) {
            int o = sim->fan[f][0x2B], r;
            if (!o) sim->fan[f][2] = 0;
            r = o * 100;
            if (sim->stall && sim->fan[f][2] < 30) r = 0;
            if (sim->sag && sim->fan[f][2] < duty_of(o)) r = r * 2 / 3;
            m[0x813 + 2 * f] = r;
            m[0x814 + 2 * f] = r >> 8;
        }
        usleep(200);
    }
    return NULL;
}
#define OURS(cpu, gpu) (!AUTOMATIC && sim->fan[0][0x2B] == (cpu) && sim->fan[1][0x2B] == (gpu))
static void board(int t) { sim->page[0x8B3] = t; }
static void heat(int cpu, int gpu) { sim->page[0x8B1] = cpu; sim->page[0x8B4] = gpu; }
static void write_file(const char *p, const char *s) { FILE *f = fopen(p, "w"); fputs(s, f); fclose(f); }
static char *read_file(const char *p) { static char b[4096]; FILE *f = fopen(p, "r"); size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0; if (f) fclose(f); b[n] = 0; return b; }
static int cli(int n, ...) {
    char *v[8] = {"nitro-fan"};
    va_list a; va_start(a, n);
    for (int i = 0; i < n; i++) v[i + 1] = va_arg(a, char *);
    va_end(a);
    return nitro_main(n + 1, v);
}
#define SOON(x) ({ int ok_ = 0; for (int i_ = 0; i_ < 500 && !(ok_ = (x)); i_++) nap_ms(10); ok_; })

static void parsing(void) {
    struct curve c;
    CHECK(!read_curve("60:10 70:25, 90:100", &c) && c.n == 3 && c.p[2] == 100);
    CHECK(percent_at(&c, 20) == 10 && percent_at(&c, 65) == 18 && percent_at(&c, 80) == 63 && percent_at(&c, 99) == 100);
    CHECK(read_curve("", &c) && read_curve("60", &c) && read_curve("60:10x", &c) && read_curve("60:101", &c));
    CHECK(read_curve("60:20 70:10", &c) && read_curve("60:20 60:30", &c));  // speed must not fall, temperature must rise
    int v;
    CHECK(!number("10%", 0, 100, &v) && v == 10 && number("", 0, 100, &v) && number("ten", 0, 100, &v) && number("101", 0, 100, &v) && number("-1", 0, 100, &v));
    CHECK(order_of(0) == 0 && order_of(1) == 6 && order_of(10) == 6 && order_of(50) == 30 && order_of(100) == 59);
    CHECK(duty_of(0) == 0 && duty_of(6) == 10 && duty_of(59) == 100);
    for (int o = 1; o <= ORDER_MAX; o++) CHECK(duty_of(o) >= duty_of(o - 1) && duty_of(o) <= 100);
}

static void settings(void) {
    struct conf c;
    unlink(conf_path);
    CHECK(!read_conf(&c) && c.mode == CURVE && c.rescue == 90 && !c.keep);
    write_file(conf_path, "# mine\nmode = fixed # why\ncpu=12\n\n  gpu = 20%\nrescue_at = never\non_exit = keep\n");
    CHECK(!read_conf(&c) && c.mode == FIXED && c.fixed[CPU] == 12 && c.fixed[GPU] == 20 && !c.rescue && c.keep);
    write_file(conf_path, "mode = fast\n");
    CHECK(read_conf(&c));
    write_file(conf_path, "mode\n");
    CHECK(read_conf(&c));
    write_file(conf_path, "# mine\nmode = fixed\n#cpu = 99\nrescue_at = never\n");
    CHECK(!write_conf((const char *[]){"mode", "cpu"}, (const char *[]){"off", "15"}, 2));
    write_file(conf_path, "mode = off\nrescue_at = 85");  // no newline at the end
    CHECK(!write_conf((const char *[]){"cpu"}, (const char *[]){"50"}, 1) && !read_conf(&c) && c.rescue == 85 && c.fixed[CPU] == 50);
    char longer[3000];
    snprintf(longer, sizeof longer, "# %01500d mode = nonsense\nslow_gpu_command = a #b\nmode = off\n", 0);
    write_file(conf_path, longer);
    CHECK(!read_conf(&c) && c.mode == OFF && !strcmp(c.slow_gpu_command, "a #b"));
    CHECK(!write_conf((const char *[]){"mode"}, (const char *[]){"auto"}, 1) && !read_conf(&c) && c.mode == AUTO);
    snprintf(longer, sizeof longer, "slow_gpu_command = %0300d\n", 0);
    write_file(conf_path, longer);
    CHECK(read_conf(&c));  // refused, not cut short
    write_file(conf_path, "# mine\nmode = fixed\n#cpu = 99\nrescue_at = never\n");
    CHECK(!write_conf((const char *[]){"mode", "cpu"}, (const char *[]){"off", "15"}, 2));
    CHECK(!strcmp(read_file(conf_path), "# mine\nmode = off\n#cpu = 99\nrescue_at = never\ncpu = 15\n"));
}

// Whatever is in the file: no crash, and either a mistake or settings in their range.
static void garbage(void) {
    static const char *const bits[] = {"mode", "cpu", "gpu", "cpu_curve", "gpu_curve", "rescue_at", "hysteresis", "=", " = ", "\n", "#", " ", "10", "-5", "99999999999999999999",
        "%", "60:10", "80:30 ", ":", ",", "never", "auto", "curve", "fixed", "\t", "\r\n", "\xff\xfe", "slow_gpu_command", "50:10 60:20 70:30 80:40 90:50 91:51 92:52 "};
    int n = sizeof bits / sizeof *bits, good = 0;
    int quiet = open("/dev/null", O_WRONLY), err = dup(2);
    fflush(stderr);
    dup2(quiet, 2);
    srand(1);
    for (int i = 0; i < 20000; i++) {
        char b[2048] = "";
        for (int k = rand() % 40; k--;) strncat(b, bits[rand() % n], sizeof b - strlen(b) - 1);
        write_file(conf_path, b);
        struct conf c;
        if (read_conf(&c)) continue;
        good++;
        int ok = c.mode >= AUTO && c.mode <= CURVE && c.hysteresis >= 0;
        for (int f = CPU; f <= GPU; f++) {
            ok = ok && c.fixed[f] >= 0 && c.fixed[f] <= 100 && c.curve[f].n >= 1 && c.curve[f].n <= POINTS;
            for (int t = 0, last = 0; ok && t <= 120; t++) { int p = percent_at(&c.curve[f], t); ok = p >= last && p <= 100; last = p; }
        }
        if (!ok) { CHECK(!"settings out of range"); break; }
    }
    dup2(err, 2);
    close(err);
    close(quiet);
    CHECK(good > 100);
}

// Changing one setting leaves every other one as it was.
static void rewriting(void) {
    static const char *const lines[] = {"mode = off", "cpu=12", "gpu = 40%", "cpu_curve = 50:0 70:30", "hysteresis = 2  # mine", "rescue_at = never", "on_exit = keep", "# a note", "", "slow_gpu_command = a # b"};
    srand(2);
    for (int i = 0; i < 3000; i++) {
        char b[1024] = "", once[4096];
        for (int k = rand() % 8; k--;) { strcat(b, lines[rand() % 10]); if (k || rand() % 2) strcat(b, "\n"); }
        write_file(conf_path, b);
        struct conf was = {0}, is = {0};
        int ok = !read_conf(&was) && !write_conf((const char *[]){"gpu"}, (const char *[]){"33"}, 1) && !read_conf(&is);
        was.fixed[GPU] = 33;
        ok = ok && was.mode == is.mode && was.fixed[0] == is.fixed[0] && was.fixed[1] == is.fixed[1] && !memcmp(was.curve, is.curve, sizeof is.curve) && was.hysteresis == is.hysteresis
             && was.rescue == is.rescue && was.keep == is.keep && !strcmp(was.slow_gpu_command, is.slow_gpu_command);
        strcpy(once, read_file(conf_path));
        ok = ok && !write_conf((const char *[]){"gpu"}, (const char *[]){"33"}, 1) && !strcmp(once, read_file(conf_path));
        if (!ok) { CHECK(!"a setting changed by itself"); printf("%s\n", b); break; }
    }
}

static void deciding(void) {
    struct run r = {.c = defaults, .heat = {40, 40}};
    heat(40, 40); board(40);
#define LOOK() (decide(&r), r.rescued)
    for (int part = 0; part < 3; part++) {
        heat(part == 0 ? 90 : 40, part == 1 ? 90 : 40); board(part == 2 ? 90 : 40);
        CHECK(!LOOK());  // once can be a wrong reading
        heat(40, 40); board(40);
        CHECK(!LOOK());
        heat(part == 0 ? 90 : 40, part == 1 ? 90 : 40); board(part == 2 ? 90 : 40);
        CHECK(!LOOK() && LOOK());
        heat(85, 40); board(40);
        r.heat[CPU] = 85;
        CHECK(LOOK());
        r.heat[CPU] = 79; r.heat[GPU] = 85;
        CHECK(LOOK());
        r.heat[GPU] = 79; board(85);
        CHECK(LOOK());
        board(79);
        CHECK(!LOOK());
    }
    r.c.rescue = 0;
    heat(99, 99);
    CHECK(!LOOK() && !LOOK() && !LOOK());
    // a fan is never slower than its curve, and slows down only after the extra degrees
    srand(3);
    double t = 60;
    for (int i = 0; i < 50000; i++) {
        t += (rand() % 100 - 50) / 25.0;
        t = t < 30 ? 30 : t > 99 ? 99 : t;
        int before = r.percent[CPU], on = percent_at(&r.c.curve[CPU], t), later = percent_at(&r.c.curve[CPU], t + r.c.hysteresis);
        r.heat[CPU] = t;
        decide(&r);
        int ok = r.percent[CPU] >= on && (r.percent[CPU] >= before || r.percent[CPU] == later);
        if (!ok) { CHECK(!"slower than its curve"); break; }
    }
}

static void once(void) {
    write_file(conf_path, "mode = auto\n");
    heat(40, 40);
    sim->page[0x8AB] |= 8;
    CHECK(!cli(2, "set", "10"));
    CHECK(!AUTOMATIC && sim->fan[0][0x2B] == 6 && sim->fan[1][0x2B] == 6 && sim->fan[0][2] == 10);
    CHECK(!cli(3, "set", "10", "50%") && sim->fan[0][0x2B] == 6 && sim->fan[1][0x2B] == 30);
    CHECK(!cli(1, "off") && OURS(6, 6));  // nobody watches the heat, so never quite off
    CHECK(!cli(2, "set", "0") && OURS(6, 6));
    CHECK(!cli(1, "auto") && AUTOMATIC);
    char before[4096];
    strcpy(before, read_file(conf_path));
    CHECK(cli(2, "set", "fast") && cli(2, "set", "200") && cli(2, "curve", "90:1 60:2") && cli(1, "nonsense"));
    CHECK(!strcmp(before, read_file(conf_path)) && AUTOMATIC);  // a mistake changes nothing
    CHECK(cli(2, "set", "%") && cli(2, "set", " ") && cli(2, "set", "") && cli(2, "curve", "60:10\n70:20") && AUTOMATIC);
    for (int bad = 0; bad < 2; bad++) {  // a broken file never blocks the way back
        CHECK(!cli(1, "off") && !AUTOMATIC);
        write_file(conf_path, "mode = off\ncpu = many\n");
        CHECK(cli(2, "set", "20") && !AUTOMATIC);
        CHECK(!cli(1, "auto") && AUTOMATIC);
        write_file(conf_path, "mode = auto\n");
    }
    heat(40, 40);
    static const char *const still[] = {"mode = off\n", "mode = fixed\ncpu = 0\ngpu = 30\n", "mode = curve\ncpu_curve = 50:0 60:10\ngpu_curve = 50:0 60:10\n"};
    for (int i = 0; i < 3; i++) {
        write_file(conf_path, still[i]);
        CHECK(!cli(1, "apply") && !AUTOMATIC && sim->fan[0][0x2B] == 6 && sim->fan[1][0x2B] >= 6);
    }
    heat(60, 60);
    CHECK(!cli(3, "curve", "50:10 60:40", "50:10 60:80") && OURS(24, 47));  // not swapped
    CHECK(!cli(2, "curve", "50:10 60:40"));
    heat(60, 40);
    CHECK(!cli(1, "apply") && sim->fan[0][0x2B] == 24 && sim->fan[1][0x2B] == 6);
    heat(95, 40);
    CHECK(!cli(1, "apply") && AUTOMATIC);  // too hot: Acer's curve
    heat(40, 40);
    CHECK(!cli(2, "set", "20") && OURS(12, 12));  // the chip trims the power itself: the same choice again leaves that alone
    sim->fan[0][2] = 17;
    CHECK(!cli(2, "set", "20") && OURS(12, 12) && sim->fan[0][2] == 17);
    CHECK(!cli(1, "auto") && AUTOMATIC);
    sim->retake = 1;  // the chip takes them back in the middle of it
    CHECK(!cli(2, "set", "10") && OURS(6, 6) && !sim->retake);
    if (geteuid()) {  // settings that can't be written: nothing changes, but the way back works
        write_file(conf_path, "mode = fixed\n");
        chmod(".", 0555);
        CHECK(cli(2, "set", "20") && OURS(6, 6) && !strcmp(read_file(conf_path), "mode = fixed\n"));
        CHECK(cli(1, "auto") && AUTOMATIC);
        chmod(".", 0755);
        CHECK(access("nitro-fan.conf.new", F_OK));
    }
}

// a chip that doesn't answer, or late
static void silent(void) {
    write_file(conf_path, "mode = fixed\n");
    heat(40, 40);
    sim->page[0x8AB] |= 8;
    sim->deaf = 1;
    CHECK(cli(1, "auto"));  // an error, not a success
    sim->was_ours = 0;
    CHECK(cli(2, "set", "10") && AUTOMATIC && !sim->was_ours);  // nothing is taken from it
    sim->deaf = 0;
    nap_ms(100);
    CHECK(!cli(2, "set", "10") && OURS(6, 6));
    sim->late = 2;  // the second command takes 1.2 s
    CHECK(!cli(2, "set", "30") && OURS(18, 18) && !sim->torn);
    sim->late = 1;
    CHECK(!cli(1, "auto") && AUTOMATIC && !sim->torn);
}

static void service(void) {
    char cpu0[200], path[300];
    snprintf(cpu0, sizeof cpu0, "%s/cpu0/cpufreq", sys_cpu);
    snprintf(path, sizeof path, "mkdir -p %s", cpu0);
    CHECK(!system(path));
#define SPEED(name, v) (snprintf(path, sizeof path, "%s/" name, cpu0), write_file(path, v))
    SPEED("cpuinfo_max_freq", "4000000"); SPEED("cpuinfo_min_freq", "800000"); SPEED("scaling_max_freq", "4000000");

    // two commands at once: both count, and the file stays whole
    write_file(conf_path, "mode = auto\n");
    fflush(stdout);
    for (int k = 0; k < 6; k++) if (!fork()) {
        int bad = 0;
        for (int i = 0; i < 15; i++) bad |= cli(k % 2 ? 1 : 2, k % 2 ? "auto" : "set", "20");
        _exit(bad);
    }
    for (int k = 0, st; k < 6; k++) { wait(&st); CHECK(WIFEXITED(st) && !WEXITSTATUS(st)); }
    struct conf c;
    CHECK(!read_conf(&c) && (c.mode == AUTO ? !!AUTOMATIC : OURS(12, 12)));  // the fans do what the file says

    write_file(conf_path, "mode = fixed\ncpu = 10\ngpu = 10\nslow_cpu_at = 80\n");
    heat(40, 40);
    sim->page[0x8AB] |= 8;
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) { char *v[] = {"nitro-fan", "daemon", NULL}; exit(nitro_main(2, v)); }
    CHECK(SOON(!AUTOMATIC && sim->fan[0][0x2B] == 6 && sim->fan[1][0x2B] == 6));
    CHECK(SOON(daemon_pid() == pid));
    CHECK(cli(1, "daemon"));  // only one

    sim->page[0x8AB] |= 8; sim->fan[0][0x2B] = sim->fan[1][0x2B] = 41;  // a wake-up: the chip takes the fans
    CHECK(SOON(!AUTOMATIC && sim->fan[0][0x2B] == 6 && sim->fan[1][0x2B] == 6));

    CHECK(!cli(2, "set", "20") && SOON(sim->fan[0][0x2B] == 12 && sim->fan[1][0x2B] == 12));
    nap_ms(1200);
    CHECK(strstr(read_file("run/status.json"), "\"mode\":\"fixed\"") && strstr(read_file("run/status.json"), "\"percent\":20"));
    CHECK(!cli(0) && !cli(1, "--json"));

    write_file(conf_path, "mode = nonsense\n");  // a broken file must not change what it does
    kill(pid, SIGHUP);
    nap_ms(300);
    CHECK(sim->fan[0][0x2B] == 12 && !kill(pid, 0));

    write_file(conf_path, "mode = fixed\ncpu = 10\ngpu = 10\nslow_cpu_at = 80\n");
    kill(pid, SIGHUP);
    for (int i = 0; i < 40; i++) { char p[8]; snprintf(p, sizeof p, "%d", 10 + i); CHECK(!cli(2, "set", p)); }  // a dragged slider
    CHECK(SOON(sim->fan[0][0x2B] == order_of(49) && sim->fan[1][0x2B] == order_of(49)));
    sim->deaf = 1;  // the chip stops answering for a while: no crash, and the order arrives afterwards
    cli(2, "set", "10");
    nap_ms(1500);
    CHECK(!kill(pid, 0));
    sim->deaf = 0;
    CHECK(SOON(sim->fan[0][0x2B] == 6 && sim->fan[1][0x2B] == 6) || SOON(sim->fan[0][0x2B] == 6 && sim->fan[1][0x2B] == 6));

    sim->stall = 1;  // 10 % isn't enough to start a fan: it gets a push
    CHECK(SOON(sim->fan[0][2] == 30) || SOON(sim->fan[0][2] == 30));
    sim->stall = 0;

    heat(100, 40);  // too hot: slower processor, then Acer's curve, then back again
    CHECK(SOON(AUTOMATIC) || SOON(AUTOMATIC) || SOON(AUTOMATIC));
    snprintf(path, sizeof path, "%s/scaling_max_freq", cpu0);
    CHECK(SOON(atoi(read_file(path)) < 4000000) || SOON(atoi(read_file(path)) < 4000000));
    heat(30, 40);  // (back again)
    CHECK(SOON(!AUTOMATIC) || SOON(!AUTOMATIC) || SOON(!AUTOMATIC));

    sim->page[0x8B3] = 95;  // the board counts too, and it doesn't take long
    CHECK(SOON(AUTOMATIC));
    sim->page[0x8B3] = 40;
    CHECK(SOON(!AUTOMATIC));

    sim->deaf = 1;  // too hot while the chip doesn't answer: it must still get the fans as soon as it does
    heat(100, 40);
    for (int i = 0; i < 4; i++) (void)SOON(0);
    CHECK(!AUTOMATIC);
    sim->deaf = 0;
    CHECK(SOON(AUTOMATIC));
    heat(30, 40);
    CHECK(SOON(!AUTOMATIC) || SOON(!AUTOMATIC) || SOON(!AUTOMATIC));
    sim->deaf_gpu = 1;  // only the graphics card's order gets lost
    CHECK(!cli(2, "set", "30"));
    nap_ms(500);
    sim->deaf_gpu = 0;
    CHECK(SOON(sim->fan[1][0x2B] == 18));

    kill(pid, SIGTERM);
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && !WEXITSTATUS(st) && AUTOMATIC);  // stopped: Acer's curve again
    CHECK(atoi(read_file((snprintf(path, sizeof path, "%s/scaling_max_freq", cpu0), path))) == 4000000);
    CHECK(!daemon_pid());

    write_file(conf_path, "mode = off\ncpu = many\n");  // started on a broken file: Acer's curve, and ready for the right one
    sim->page[0x8AB] &= ~8;
    fflush(stdout);
    pid = fork();
    if (!pid) { char *v[] = {"nitro-fan", "daemon", NULL}; exit(nitro_main(2, v)); }
    CHECK(SOON(AUTOMATIC) && SOON(daemon_pid() == pid));
    write_file(conf_path, "mode = fixed\ncpu = 40\non_exit = keep\n");
    kill(pid, SIGHUP);
    CHECK(SOON(sim->fan[0][0x2B] == 24));
    kill(pid, SIGTERM);
    waitpid(pid, &st, 0);
    CHECK(!AUTOMATIC && sim->fan[0][0x2B] == 24);
}

static pid_t start(void) {
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) { char *v[] = {"nitro-fan", "daemon", NULL}; exit(nitro_main(2, v)); }
    CHECK(SOON(daemon_pid() == pid));
    return pid;
}
static int end(pid_t pid, int sig) { int st; kill(pid, sig); waitpid(pid, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : -1; }
static void settings_now(pid_t pid, const char *text) { write_file(conf_path, text); kill(pid, SIGHUP); }

static void quiet_and_stop(void) {
    write_file(conf_path, "mode = fixed\ncpu = 20\ngpu = 20\nslow_cpu_at = 60\nslow_gpu_at = 60\nslow_gpu_command = touch ran # note\n");
    heat(40, 40);
    pid_t pid = start();
    CHECK(SOON(OURS(12, 12)));
    nap_ms(300);
    int writes = sim->writes;  // settled: it only looks, and the chip's own trimming stays
    sim->fan[0][2] = 17;
    nap_ms(2500);
    CHECK(sim->writes == writes && sim->fan[0][2] == 17);
    sim->sag = 1;  // a coasting fan loses its power and sinks
    sim->fan[0][2] = sim->fan[1][2] = 8;
    CHECK(SOON(rpm(CPU) == 800 && rpm(GPU) == 800));
    CHECK(SOON(rpm(CPU) == 1200 && rpm(GPU) == 1200));
    CHECK(sim->fan[0][2] == duty_of(12) && sim->fan[1][2] == duty_of(12));
    sim->sag = 0;
    sim->fan[1][0x2B] = 41;  // somebody changes only the graphics card's order
    CHECK(SOON(OURS(12, 12)));
    CHECK(access("ran", F_OK));
    heat(40, 65);  // also without any cpufreq files
    CHECK(SOON(!access("ran", F_OK)));
    unlink("ran");
    nap_ms(2500);
    CHECK(access("ran", F_OK));  // at most once a minute

    sim->deaf = 1;  // stopped while the chip is silent: it must not claim success
    CHECK(end(pid, SIGTERM) == 1);
    sim->deaf = 0;

    nap_ms(100);
    heat(100, 40);  // hot from the start: the fans are never taken
    CHECK(!cli(1, "auto") || AUTOMATIC);
    write_file(conf_path, "mode = fixed\ncpu = 10\n");
    nap_ms(20);
    sim->was_ours = 0;
    pid = start();
    nap_ms(1500);
    CHECK(AUTOMATIC && !sim->was_ours);
    settings_now(pid, "mode = auto\n");
    nap_ms(300);
    settings_now(pid, "mode = fixed\ncpu = 10\n");  // chosen while hot: still not taken for longer than two looks
    CHECK(SOON(AUTOMATIC));
    CHECK(!end(pid, SIGTERM));
}

static int cap(int cpu) { char p[100]; snprintf(p, sizeof p, "cpu/cpu%d/cpufreq/scaling_max_freq", cpu); return atoi(read_file(p)); }
static void processor_limit(void) {
    for (int c = 0; c < 2; c++) {
        char p[100];
        const char *const name[] = {"cpuinfo_max_freq", "cpuinfo_min_freq", "scaling_max_freq"}, *const v[] = {"1000000", "800000", "1000000"};
        snprintf(p, sizeof p, "mkdir -p cpu/cpu%d/cpufreq", c);
        CHECK(!system(p));
        for (int i = 0; i < 3; i++) { snprintf(p, sizeof p, "cpu/cpu%d/cpufreq/%s", c, name[i]); write_file(p, v[i]); }
    }
    const char *with = "mode = fixed\nslow_cpu_at = 70\nrescue_at = never\n";
    int both = sysconf(_SC_NPROCESSORS_CONF) > 1;
    write_file(conf_path, with);
    heat(80, 40);
    pid_t pid = start();
    CHECK(SOON(cap(0) == 800000) || SOON(cap(0) == 800000));
    nap_ms(1200);
    CHECK(cap(0) == 800000 && (!both || cap(1) == 800000));  // the slowest it can, and not below
    end(pid, SIGKILL);
    CHECK(strstr(read_file("run/status.json"), "fixed"));
    struct timespec old[2] = {{.tv_sec = time(NULL) - 10}, {.tv_sec = time(NULL) - 10}};
    utimensat(AT_FDCWD, "run/status.json", old, 0);
    int out = dup(1), to = open("shown", O_CREAT | O_RDWR | O_TRUNC, 0600);
    fflush(stdout); dup2(to, 1);
    CHECK(!cli(0));
    fflush(stdout); dup2(out, 1); close(out); close(to);
    CHECK(strstr(read_file("shown"), "the service isn't running"));  // not the dead one's last words
    pid = start();  // finds the lower limit and takes it over
    settings_now(pid, "mode = fixed\n");
    nap_ms(1500);
    settings_now(pid, with);
    heat(40, 40);
    CHECK(SOON(cap(0) == 1000000) || SOON(cap(0) == 1000000) || SOON(cap(0) == 1000000));
    CHECK(!end(pid, SIGTERM));
}

// Every group has its own chip and folder, and they run side by side.
static void group(void (*const run[])(void)) {
    char dir[] = "/tmp/nitro-fan-test.XXXXXX", rm[64];
    if (!mkdtemp(dir) || chdir(dir)) exit(99);
    sim = mmap(NULL, sizeof *sim, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    uint8_t was[0x1000];
    for (int i = 0; i < 0x1000; i++) was[i] = sim->page[i] = i * 7 + 1;
    chip = sim->page;
    sim->page[0xD82] = 0;
    sim->page[0x8AB] = 0xAD;
    heat(40, 40); board(40);
    pthread_t t;
    pthread_create(&t, NULL, chip_thread, NULL);
    for (int i = 0; run[i]; i++) run[i]();
    nap_ms(50);
    sim->stop = 1;
    pthread_join(t, NULL);
    CHECK(!sim->bad && !sim->torn);
    CHECK(!(sim->page[0xD82] & 1));  // the mailbox is left free
    int stray = 0;  // nothing else in the chip's memory was touched
    for (int i = 0; i < 0x1000; i++) {
        int ours = i == 0x85D || i == 0x85E || i == 0x8AB || i == 0x8B1 || i == 0x8B3 || i == 0x8B4 || (i >= 0x813 && i <= 0x816) || i == 0x92B || (i >= 0xD82 && i <= 0xD8D);
        if (!ours && sim->page[i] != was[i]) { stray++; printf("stray write at %03x\n", i); }
    }
    CHECK(!stray);
    snprintf(rm, sizeof rm, "rm -r %s", dir);
    if (system(rm)) {}
    printf("%d checks, %d failed\n", checks, failed);
    fflush(stdout);
    _exit(failed ? 1 : 0);
}

int main(void) {
    char dir[] = "/tmp/nitro-fan-test.XXXXXX";
    if (!mkdtemp(dir) || chdir(dir)) return 1;
    conf_path = "nitro-fan.conf"; run_dir = "run"; lock_path = "lock"; conf_lock_path = "conf-lock"; settle_ms = 1; sys_cpu = "cpu"; sys_dmi = "dmi";
    mkdir("dmi", 0755);
    write_file("dmi/product_name", "Nitro AN515-58\n");
    write_file("dmi/ec_firmware_release", "1.26\n");
    CHECK(open_chip());  // another model
    write_file("dmi/product_name", "Nitro AN515-53\n");
    write_file("dmi/ec_firmware_release", "1.20\n");
    CHECK(open_chip());  // another firmware

    write_file("dmi/product_name", "Nitro AN515-58\n");
    CHECK(cli(1, "daemon") == 3);  // tells systemd not to try again
    char rm[64];
    snprintf(rm, sizeof rm, "rm -r %s", dir);
    if (system(rm)) {}

    void (*const groups[][8])(void) = {{parsing, settings, garbage, rewriting, deciding}, {once}, {silent}, {service}, {quiet_and_stop}, {processor_limit}};
    int n = sizeof groups / sizeof *groups;
    fflush(stdout);
    for (int i = 0; i < n; i++) if (!fork()) group(groups[i]);
    for (int st; wait(&st) > 0;) failed += !WIFEXITED(st) || WEXITSTATUS(st);
    puts(failed ? "FAILED" : "chip: all good");
    return failed != 0;
}
