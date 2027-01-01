/* glassine-powerd: GlassineOS's sleep policy and front light. Spec: README.md beside
 * this file (scenarios, rules, the hardware file).
 *
 * Suspend on KEY_POWER, on the cover closing (SW_LID = 1) or after idle_sleep_min
 * without any input. Then: front light off, WiFi and Bluetooth off (policy), the
 * sleep picture (glassine-epdd-desktop's banner, or the hardware file's sleep_hook),
 * then `mem` > /sys/power/state, which returns after ANY wakeup.
 *
 * Sleep is sticky: only the user ends it. After each wakeup the power key, the
 * cover or a plugged-in charger wake up for real (light + WiFi back, banner
 * replaced); anything else (a WLAN packet pattern, the fuel gauge) goes straight
 * back to sleep. The key and the cover are known by the hardware file's interrupt
 * names (wake_irq, /proc/interrupts), else by their input events. A refused suspend (EBUSY: a wakeup source held for a moment) is retried with a
 * growing pause and logs the active wakeup sources; so are suspends that return at
 * once, again and again.
 * wifi_off_after_min > 0 keeps WiFi through short sleeps: an RTC alarm wakes us
 * after that long, WiFi goes off, and back to sleep.
 * Hibernation (GlassineOS/boot glassine-hibernate): SIGUSR2 (the Power popup's
 * Hibernate) draws the pill as "Hibernating", turns the light and radios off and
 * runs `glassine-hibernate now`, which powers the device off and returns when the
 * session is resumed (or the kernel refused: then the page simply comes back).
 * hibernate_after_min > 0: a sleep on battery that lasts that long ends in a
 * hibernate (an RTC alarm wakes us for it); a refused hibernate keeps sleeping.
 * With a charger online no suspend is tried, unless the hardware file says
 * sleep_on_charger=1 (a kernel that suspends then): the key, the cover and SIGUSR1
 * sleep, and a plug or unplug does not end it by itself. Never an idle sleep with a
 * charger online. No idle sleep either while an ALSA playback stream runs (music;
 * PipeWire closes the device ~5 s after the last sound) or while
 * /run/glassine-no-sleep exists (a root job that must finish).
 * Once a shutdown has started, no suspend at all, whatever asks (power key, cover,
 * idle, the Power popup): GlassineOS/shell's shutdown screen made
 * /run/glassine-shutdown-screen.lock, or GlassineOS/boot's shutdown record
 * /run/glassine/shutdown exists (shell spec 009 FR-013). $GLASSINE_RUN replaces /run
 * there (tests).
 *
 * Config /etc/glassine/power.conf (key=value, re-read when it changes; written by
 * glassine-settings and glassine-shell as the desktop user, group video):
 *   power_key=suspend|ignore   cover=suspend|ignore
 *   idle_sleep_min=N (0 = never)   wifi_off_after_min=N (0 = at once, -1 = never)
 *   hibernate_after_min=N (0 = never; the default 4320: three days)
 *   light_br=0..28  light_ct=0..24  (front light, restored at start and on wake;
 *       no light_br: the light is left as it is at start)
 *   light_managed=0|1  (1: brightness and warmth follow the sun, see managed_tick)
 *   light_b_min/light_b_max, light_w_min/light_w_max = 0..100 %  (night/day limits)
 *   light_b_off, light_w_off = -50..50  (the user's shift of the schedule)
 *   a managed brightness never goes below LIGHT_FLOOR (5 %): in the dark the
 *   screen must stay readable, whatever the schedule and the offset say
 * /run/glassine-light (written here, read by glassine-settings and glassine-shell):
 * the zone, today's sunrise/sunset (local hours) and the scheduled
 * brightness/warmth (%).
 * Each sleep logs its length, the battery's capacity and voltage, and the RPM
 * low-power counts and time (sleep_stats). Sensor streams (sensor_pause) are paused
 * for the sleep.
 *
 * Hardware: found in sysfs (power supplies, one backlight, rfkill switches, input
 * capabilities); what can't be found comes from the hardware file
 * /usr/share/glassine/powerd-hardware.conf, shipped by the device's package
 * ($GLASSINE_POWERD_HW replaces the path). $GLASSINE_ROOT replaces / for every
 * system path (tests).
 *
 * SIGUSR1 = sleep now (the shell's Power popup, via glassine-power-root sleep).
 * SIGUSR2 = hibernate now (the Power popup, via glassine-power-root hibernate).
 *
 * usage: glassine-powerd [-n]   (-n: log, do not suspend or switch radios)
 *        glassine-powerd -p     (print the configuration and the light it sets, then exit)
 *        glassine-powerd -s     (may it suspend now as far as a shutdown goes: exit 0, else
 *                                the reason and exit 1)
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <math.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <glob.h>

#define HWFILE "/usr/share/glassine/powerd-hardware.conf"
#define SLEEP_PILL "/run/glassine-sleep-pill.pam"      /* glassine-epdd-desktop PILL_PATH */
#define SLEEP_PILL_BIN "/usr/bin/glassine-sleep-pill"
#define CTL "/run/glassine-epdd-desktop.ctl"
static const char *CONF = "/etc/glassine/power.conf";
/* what the host test's build replaces (-D, see check in the APKBUILD) */
#ifndef HIBERNATE
#define HIBERNATE "/usr/sbin/glassine-hibernate"
#endif
#ifndef RTC_ALARM
#define RTC_ALARM "/sys/class/rtc/rtc0/wakealarm"
#endif
#ifndef RFKILL
#define RFKILL "/sys/class/rfkill"
#endif
#ifndef INTERRUPTS
#define INTERRUPTS "/proc/interrupts"
#endif
#ifndef POWER_STATE
#define POWER_STATE "/sys/power/state"
#endif
#ifndef WAKEUP_COUNT
#define WAKEUP_COUNT "/sys/power/wakeup_count"
#endif
#ifndef MINUTE
#define MINUTE 60
#endif
#define POWER_SUPPLY "/sys/class/power_supply"
#define BACKLIGHT "/sys/class/backlight"
#define INPUT_CLASS "/sys/class/input"
#define LIGHT_RUN "/run/glassine-light"
#define ZONEINFO "/usr/share/zoneinfo/"
#define GRACE_MS 1500
#define MAXDEV 64                       /* (a PC has twenty and more: sound jacks, a cover's parts) */
#define MAXWAKE 8
/* a suspend that came back sooner than this did nothing; after so many in a row, pause */
#define QUICK_MS 2000
#define QUICK_MAX 10

static struct {
    int power_key, cover;           /* 1 = suspend */
    int idle_min, wifi_after;
    int br, ct;
    int br_set;                     /* power.conf has light_br */
    int hib_after;                  /* minutes asleep before a hibernate, 0 = never */
} cf = { 1, 1, 10, 0, 0, 12, 0, 4320 };
/* managed light: limits and offsets in %, the schedule's current value, and what is on */
static struct { int on, bmin, bmax, wmin, wmax, boff, woff, b, w, br, ct; } lm = { 0, 20, 80, 10, 90, 0, 0, -1, -1, -1, -1 };
#define LIGHT_FLOOR 5                   /* % (glassine-settings and glassine-shell keep the same) */
static time_t conf_mtime = -1;
static void managed_tick(void);
static int dry, print_only;

/* a system path: under $GLASSINE_ROOT, and /run under $GLASSINE_RUN (tests). Anything
 * else is returned as it is. The result stays valid for the next few calls. */
static const char *rp(const char *path)
{
    static char b[8][512];
    static unsigned k;
    const char *root = getenv("GLASSINE_ROOT"), *run = getenv("GLASSINE_RUN");
    static const char *sys[] = { "/sys/", "/proc/", "/dev/", "/run/", "/etc/", "/usr/", "/var/lib/" };
    if (run && *run && !strncmp(path, "/run/", 5)) {
        char *o = b[k++ % 8];
        snprintf(o, sizeof b[0], "%s%s", run, path + 4);
        return o;
    }
    for (unsigned i = 0; root && *root && i < sizeof sys / sizeof *sys; i++)
        if (!strncmp(path, sys[i], strlen(sys[i]))) {
            char *o = b[k++ % 8];
            snprintf(o, sizeof b[0], "%s%s", root, path);
            return o;
        }
    return path;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void stamp(void)
{
    time_t t = time(NULL);
    char b[32];
    strftime(b, sizeof b, "%m-%d %H:%M:%S", localtime(&t));
    fprintf(stderr, "%s glassine-powerd: ", b);
}

static int wr(const char *path, const char *s)
{
    int fd = open(rp(path), O_WRONLY);
    if (fd < 0) return -1;
    int ok = write(fd, s, strlen(s)) == (ssize_t)strlen(s);
    close(fd);
    return ok ? 0 : -1;
}

static long rd_long(const char *path, long def)
{
    char b[32] = "";
    int fd = open(rp(path), O_RDONLY);
    if (fd < 0) return def;
    ssize_t k = read(fd, b, sizeof b - 1);
    close(fd);
    return k > 0 ? strtol(b, NULL, 10) : def;
}

/* the first line of a small file, "" without it */
static void rd_word(const char *path, char *out, size_t n)
{
    FILE *f = fopen(rp(path), "r");
    *out = 0;
    if (!f) return;
    if (fgets(out, n, f)) out[strcspn(out, "\r\n")] = 0;
    else *out = 0;
    fclose(f);
}

/* ---- the hardware file: what sysfs can't say. A key that isn't there leaves its
 * part to discovery, or switched off (README.md) */
static struct {
    char power_input[64], cover_input[64];
    char wake[MAXWAKE][64];             /* wake_irq */
    int nwake;
    char charger[256], battery[64];
    char warm[64], cool[64];            /* two banks; both or neither */
    char cur_warm[128], cur_cool[128];  /* globs */
    int current;
    char sensor[64];
    char stats_dir[128], stats[64];
    long stats_hz;
    char usb_drv[128], usb_dev[64];
    char rtc[128];
    char hook[160];
    int hook_s;
    int on_charger;                     /* suspend with a charger online too */
    int portable;                       /* without a battery: no sleep but the menu's (R17) */
} hw = { .rtc = RTC_ALARM, .hook_s = 5 };

static void load_hw(void)
{
    const char *path = getenv("GLASSINE_POWERD_HW");
    FILE *f = fopen(path && *path ? path : rp(HWFILE), "r");
    char line[320];
    while (f && fgets(line, sizeof line, f)) {
        char *k = line + strspn(line, " \t"), *v = strchr(k, '='), *e;
        if (*k == '#' || !v) continue;
        for (e = v; e > k && (e[-1] == ' ' || e[-1] == '\t'); e--) {}
        *e = 0;
        v++;
        v += strspn(v, " \t");
        for (e = v + strlen(v); e > v && strchr(" \t\r\n", e[-1]); e--) {}
        *e = 0;
        if (!*v) continue;
#define KEY(name, field) else if (!strcmp(k, name)) snprintf(hw.field, sizeof hw.field, "%.*s", (int)sizeof hw.field - 1, v)
        if (0) {}
        KEY("power_input", power_input);
        KEY("cover_input", cover_input);
        KEY("charger", charger);
        KEY("battery", battery);
        KEY("light_warm", warm);
        KEY("light_cool", cool);
        KEY("light_current_warm", cur_warm);
        KEY("light_current_cool", cur_cool);
        KEY("sensor_pause", sensor);
        KEY("sleep_stats_dir", stats_dir);
        KEY("sleep_stats", stats);
        KEY("usb_rebind_driver", usb_drv);
        KEY("usb_rebind_device", usb_dev);
        KEY("rtc_alarm", rtc);
        KEY("sleep_hook", hook);
#undef KEY
        else if (!strcmp(k, "light_current")) hw.current = atoi(v);
        else if (!strcmp(k, "sleep_on_charger")) hw.on_charger = atoi(v) == 1;
        else if (!strcmp(k, "sleep_needs_battery")) hw.portable = atoi(v) == 1;
        else if (!strcmp(k, "sleep_stats_hz")) hw.stats_hz = atol(v);
        else if (!strcmp(k, "sleep_hook_timeout")) hw.hook_s = atoi(v) < 1 ? 1 : atoi(v) > 30 ? 30 : atoi(v);
        else if (!strcmp(k, "wake_irq")) {
            /* comma-separated: an interrupt's name may hold spaces */
            hw.nwake = 0;
            for (char *t = strtok(v, ","); t && hw.nwake < MAXWAKE; t = strtok(NULL, ",")) {
                t += strspn(t, " \t");
                for (e = t + strlen(t); e > t && (e[-1] == ' ' || e[-1] == '\t'); e--) {}
                *e = 0;
                if (*t) snprintf(hw.wake[hw.nwake++], sizeof hw.wake[0], "%.63s", t);
            }
        } else { stamp(); fprintf(stderr, "hardware file: unknown key %s\n", k); }
    }
    if (f) fclose(f);
    if (!hw.warm[0] || !hw.cool[0]) hw.warm[0] = hw.cool[0] = 0;
    if (!hw.usb_drv[0] || !hw.usb_dev[0]) hw.usb_drv[0] = hw.usb_dev[0] = 0;
}

/* ---- the light */
enum { LAMP_NONE, LAMP_BANKS, LAMP_ONE };
static char lamp_name[64];

/* two banks where the hardware file names them; else one ordinary backlight, chosen
 * as GlassineOS/shell chooses it: firmware before platform before raw, then by name */
static int lamp_find(void)
{
    if (hw.warm[0]) return LAMP_BANKS;
    DIR *d = opendir(rp(BACKLIGHT "/"));
    struct dirent *e;
    int best = 0;
    lamp_name[0] = 0;
    while (d && (e = readdir(d))) {
        char p[400], t[32];
        if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof lamp_name) continue;
        snprintf(p, sizeof p, BACKLIGHT "/%s/max_brightness", e->d_name);
        if (rd_long(p, 0) < 1) continue;
        snprintf(p, sizeof p, BACKLIGHT "/%s/type", e->d_name);
        rd_word(p, t, sizeof t);
        int rank = !strcmp(t, "firmware") ? 3 : !strcmp(t, "platform") ? 2 : 1;
        if (rank < best || (rank == best && strcmp(e->d_name, lamp_name) > 0)) continue;
        best = rank;
        strcpy(lamp_name, e->d_name);
    }
    if (d) closedir(d);
    return best ? LAMP_ONE : LAMP_NONE;
}

static const char *lamp_file(const char *name, const char *file)
{
    static char p[2][256];
    static unsigned k;
    char *o = p[k++ % 2];
    snprintf(o, sizeof p[0], BACKLIGHT "/%s/%s", name, file);
    return o;
}

/* one backlight's own step for a saved brightness, as GlassineOS/shell maps it: along a
 * square curve, unless its scale is even already ("non-linear") */
static long own_step(int br, long max)
{
    char t[32];
    if (br <= 0) return 0;
    if (br >= 28) return max;
    rd_word(lamp_file(lamp_name, "scale"), t, sizeof t);
    double v = br / 28.0;
    long r = lround(max * (strcmp(t, "non-linear") ? v * v : v));
    return r < 1 ? 1 : r;
}

static void epdd(const char *cmd)
{
    int fd = open(rp(CTL), O_WRONLY | O_NONBLOCK);
    if (fd < 0) return;
    if (write(fd, cmd, strlen(cmd)) < 0) { /* epdd not running: nothing to draw */ }
    close(fd);
}

static int clamp100(int v) { return v < 0 ? 0 : v > 100 ? 100 : v; }
/* the managed brightness (%): the schedule + the offset, never below the floor */
static int managed_b(void) { int b = clamp100(lm.b + lm.boff); return b < LIGHT_FLOOR ? LIGHT_FLOOR : b; }

/* the banks' full-scale current, where the driver sets it only at probe (light_current*) */
static void fl_current(void)
{
    if (!hw.current || !hw.cur_warm[0]) return;
    const char *pat[] = { hw.cur_warm, hw.cur_cool };
    char v[16];
    int done = 1;
    snprintf(v, sizeof v, "%d\n", hw.current);
    for (int i = 0; i < 2; i++) {
        glob_t g;
        if (!pat[i][0]) continue;
        if (!glob(rp(pat[i]), 0, NULL, &g)) {
            int fd = open(g.gl_pathv[0], O_WRONLY);
            if (fd < 0 || write(fd, v, strlen(v)) != (ssize_t)strlen(v)) done = 0;
            if (fd >= 0) close(fd);
            globfree(&g);
        } else done = 0;
    }
    static int warned;
    if (!done && !warned) { warned = 1; stamp(); fprintf(stderr, "light: cannot set the backlight current\n"); }
}

/* br 0..28 -> 0..255 (as the shell and the settings write the banks) on a square curve, split between the banks by ct 0..24 */
static void light_codes(int br, int ct, int *warm, int *cool)
{
    ct = ct < 0 ? 0 : ct > 24 ? 24 : ct;
    int total = br <= 0 ? 0 : br >= 28 ? 255 : 1 + 254 * br * br / (28 * 28);
    *warm = total * ct / 24;
    *cool = total - *warm;              /* the rest: a dim light split both ways isn't 0 + 0 */
}

/* one backlight, no warmth and no schedule: off for the sleep, then the saved
 * brightness, or without one what it was at before */
static long lamp_was = -1;
static void light_one(int on)
{
    char p[256];                        /* (own_step uses lamp_file's buffers too) */
    snprintf(p, sizeof p, "%s", lamp_file(lamp_name, "brightness"));
    long max = rd_long(lamp_file(lamp_name, "max_brightness"), 0), v = 0;
    if (on) {
        if (cf.br_set) v = own_step(cf.br, max);
        else if (lamp_was >= 0) v = lamp_was;
        else return;                    /* nothing saved, nothing switched off: leave it */
        lamp_was = -1;
    } else if (!print_only) {
        lamp_was = rd_long(p, -1);
    }
    if (print_only) { printf("light %ld\n", v); return; }
    char b[24];
    snprintf(b, sizeof b, "%ld\n", v);
    wr(p, b);
}

static void light(int on)
{
    char b[16];
    int lamp = lamp_find();
    if (lamp == LAMP_ONE) light_one(on);
    if (lamp != LAMP_BANKS) return;
    if (lm.on && lm.b >= 0) {           /* managed: the schedule + the user's offset */
        cf.br = (int)lround(managed_b() * 28 / 100.0);
        cf.ct = (int)lround(clamp100(lm.w + lm.woff) * 24 / 100.0);
    } else if (on && !cf.br_set) {      /* no light in the config: leave it as it is */
        return;
    }
    lm.br = on ? cf.br : -1; lm.ct = on ? cf.ct : -1;
    int warm, cool;
    light_codes(on ? cf.br : 0, cf.ct, &warm, &cool);
    if (print_only) { printf("light %d %d\n", warm, cool); return; }
    fl_current();
    snprintf(b, sizeof b, "%d\n", warm); wr(lamp_file(hw.warm, "brightness"), b);
    snprintf(b, sizeof b, "%d\n", cool); wr(lamp_file(hw.cool, "brightness"), b);
}

static void load_conf(int force)
{
    struct stat st;
    if (stat(rp(CONF), &st) < 0) { if (force) light(1); return; }
    if (!force && st.st_mtime == conf_mtime) return;
    conf_mtime = st.st_mtime;
    FILE *f = fopen(rp(CONF), "r");
    if (!f) return;
    char line[128], k[64], v[64];
    cf.br_set = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, " %63[a-z_] = %63s", k, v) != 2) continue;
        if (!strcmp(k, "power_key")) cf.power_key = strcmp(v, "ignore") != 0;
        else if (!strcmp(k, "cover")) cf.cover = strcmp(v, "ignore") != 0;
        else if (!strcmp(k, "idle_sleep_min")) cf.idle_min = atoi(v);
        else if (!strcmp(k, "wifi_off_after_min")) cf.wifi_after = atoi(v);
        else if (!strcmp(k, "hibernate_after_min")) cf.hib_after = atoi(v) > 0 ? atoi(v) : 0;
        else if (!strcmp(k, "light_br")) { cf.br = atoi(v); cf.br_set = 1; }
        else if (!strcmp(k, "light_ct")) cf.ct = atoi(v);
        else if (!strcmp(k, "light_managed")) lm.on = atoi(v) != 0;
        else if (!strcmp(k, "light_b_min")) lm.bmin = clamp100(atoi(v));
        else if (!strcmp(k, "light_b_max")) lm.bmax = clamp100(atoi(v));
        else if (!strcmp(k, "light_w_min")) lm.wmin = clamp100(atoi(v));
        else if (!strcmp(k, "light_w_max")) lm.wmax = clamp100(atoi(v));
        else if (!strcmp(k, "light_b_off")) lm.boff = atoi(v) < -50 ? -50 : atoi(v) > 50 ? 50 : atoi(v);
        else if (!strcmp(k, "light_w_off")) lm.woff = atoi(v) < -50 ? -50 : atoi(v) > 50 ? 50 : atoi(v);
    }
    fclose(f);
    stamp(); fprintf(stderr, "config: power_key=%d cover=%d idle_sleep_min=%d wifi_off_after_min=%d hibernate_after_min=%d light=%d/%d",
                     cf.power_key, cf.cover, cf.idle_min, cf.wifi_after, cf.hib_after, cf.br, cf.ct);
    if (lm.on) fprintf(stderr, " managed b %d-%d%+d w %d-%d%+d", lm.bmin, lm.bmax, lm.boff, lm.wmin, lm.wmax, lm.woff);
    fprintf(stderr, "\n");
}

/* the desktop user (group video) may set the light and write the config */
static void setup_perms(void)
{
    struct group *g = getgrnam("video");
    gid_t gid = g ? g->gr_gid : 27;
    const char *p[2];
    int np = 0, lamp = lamp_find();
    if (lamp == LAMP_BANKS) {
        p[np++] = rp(lamp_file(hw.warm, "brightness"));
        p[np++] = rp(lamp_file(hw.cool, "brightness"));
    } else if (lamp == LAMP_ONE) {
        p[np++] = rp(lamp_file(lamp_name, "brightness"));
    }
    for (int i = 0; i < np; i++) { if (chown(p[i], 0, gid) == 0) chmod(p[i], 0664); }
    mkdir(rp("/etc/glassine"), 0755);
    int fd = open(rp(CONF), O_WRONLY | O_CREAT | O_EXCL, 0664);
    if (fd >= 0) close(fd);
    if (chown(rp(CONF), 0, gid) == 0) chmod(rp(CONF), 0664);
}

/* the power supplies that are the machine's own (a peripheral's scope is "Device") and
 * of the asked kind: the battery, or anything that charges it. The first by name */
static int supply_find(int battery, int (*ok)(const char *), char *out, size_t n)
{
    DIR *d = opendir(rp(POWER_SUPPLY "/"));
    struct dirent *e;
    int found = 0;
    while (d && (e = readdir(d))) {
        char p[400], t[32];
        if (e->d_name[0] == '.' || strlen(e->d_name) >= n) continue;
        snprintf(p, sizeof p, POWER_SUPPLY "/%s/type", e->d_name);
        rd_word(p, t, sizeof t);
        if (!*t || (strcmp(t, "Battery") == 0) != battery) continue;
        snprintf(p, sizeof p, POWER_SUPPLY "/%s/scope", e->d_name);
        rd_word(p, t, sizeof t);
        if (!strcmp(t, "Device") || (ok && !ok(e->d_name))) continue;
        if (!found || strcmp(e->d_name, out) < 0) strcpy(out, e->d_name);
        found = 1;
    }
    if (d) closedir(d);
    return found;
}

/* may the key, the cover and idle put this machine to sleep: a desktop PC's don't */
static int sleeps_itself(void)
{
    char name[128];
    return !hw.portable || supply_find(1, NULL, name, sizeof name);
}

static int supply_online(const char *name)
{
    char p[400];
    snprintf(p, sizeof p, POWER_SUPPLY "/%s/online", name);
    return rd_long(p, 0) == 1;
}

static int usb_online(void)
{
    char name[128];
    if (!hw.charger[0]) return supply_find(0, supply_online, name, sizeof name);
    for (const char *p = hw.charger; *p; ) {
        p += strspn(p, ", \t");
        size_t k = strcspn(p, ", \t");
        snprintf(name, sizeof name, "%.*s", (int)k, p);
        if (k && supply_online(name)) return 1;
        p += k;
    }
    return 0;
}

/* sum over CPUs of the named interrupts' counts; returns how many of the names are there */
static int irq_counts(unsigned long *c)
{
    int found = 0, seen[MAXWAKE] = { 0 };
    memset(c, 0, MAXWAKE * sizeof *c);
    if (!hw.nwake) return 0;
    FILE *f = fopen(rp(INTERRUPTS), "r");
    if (!f) return 0;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        size_t len = strlen(line);
        for (int i = 0; i < hw.nwake; i++) {
            size_t k = strlen(hw.wake[i]);  /* the line ends in " <name>" (a name may hold spaces) */
            if (len <= k || line[len - k - 1] != ' ' || strcmp(line + len - k, hw.wake[i])) continue;
            char *p = strchr(line, ':');
            if (!p) break;
            p++;
            if (!seen[i]) { seen[i] = 1; found++; }
            for (;;) {
                char *e;
                unsigned long v = strtoul(p, &e, 10);
                if (e == p) break;
                c[i] += v;
                p = e;
            }
        }
    }
    fclose(f);
    return found;
}

/* WiFi via NetworkManager's radio switch (root may, no polkit here) */
static int wifi_on(void)
{
    FILE *p = popen("nmcli radio wifi 2>/dev/null", "r");
    char b[32] = "";
    if (p) { if (!fgets(b, sizeof b, p)) b[0] = 0; pclose(p); }
    return !strncmp(b, "enabled", 7);
}
/* NetworkManager keeps the radio switch across reboots: a reboot while asleep
 * (WiFi off by us) came back with WiFi off. The marker says the off was ours;
 * at start it is turned back on once NetworkManager answers. */
#define WIFI_MARK "/var/lib/glassine/wifi-off-by-sleep"
static int wifi_set(int on)
{
    stamp(); fprintf(stderr, "wifi %s\n", on ? "on" : "off");
    if (dry) return 0;
    if (!on) { mkdir(rp("/var/lib/glassine"), 0755); close(open(rp(WIFI_MARK), O_WRONLY | O_CREAT, 0644)); }
    if (system(on ? "nmcli radio wifi on" : "nmcli radio wifi off") != 0) {
        stamp(); fprintf(stderr, "nmcli failed\n");
        return -1;
    }
    if (on) unlink(rp(WIFI_MARK));
    return 0;
}

/* Bluetooth via its rfkill switch (type bluetooth), looked up every time: a
 * hibernation binds the driver again, and the kernel gives each new switch a new
 * number. The kernel's state: 0 off (soft-blocked), 1 on, 2 hard-blocked; -1 no switch */
static int bt_switch(char *path, size_t n)
{
    DIR *d = opendir(rp(RFKILL));
    struct dirent *e;
    char p[512], name[32];
    int st = -1;
    while (d && st < 0 && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, RFKILL "/%s/type", e->d_name);
        FILE *f = fopen(rp(p), "r");
        if (!f) continue;
        if (fgets(name, sizeof name, f) && !strncmp(name, "bluetooth", 9)) {
            snprintf(path, n, RFKILL "/%s/state", e->d_name);
            st = (int)rd_long(path, -1);
        }
        fclose(f);
    }
    if (d) closedir(d);
    return st;
}
/* A requested state is kept until the switch has it. After a hibernation (settle)
 * the switch is new, may still be missing, and the kernel sets its default (on)
 * shortly after it appears: there the state must hold for BT_HOLD_MS. */
#define BT_HOLD_MS 1000
#define BT_GIVE_UP_MS 120000
static struct { int want, settle, logged; int64_t until, since; } bt = { .want = -1 };
static void bt_tick(void)
{
    char path[512];
    if (bt.want < 0) return;
    int st = bt_switch(path, sizeof path);
    int64_t now = now_ms();
    if (st < 0) bt.settle = 1;
    if (st >= 0 && st != 2 && st != bt.want) {
        if (!bt.logged) { stamp(); fprintf(stderr, "bluetooth %s\n", bt.want ? "on" : "off"); }
        bt.logged = 1;
        bt.since = 0;
        wr(path, bt.want ? "1" : "0");
        st = bt_switch(path, sizeof path);
    }
    if (st == bt.want || st == 2) {
        if (!bt.since) bt.since = now;
        if (!bt.settle || st == 2 || now - bt.since >= BT_HOLD_MS) { bt.want = -1; return; }
    } else {
        bt.since = 0;
    }
    if (now >= bt.until) {
        stamp(); fprintf(stderr, "bluetooth %s: %s\n", bt.want ? "on" : "off", st < 0 ? "no switch" : "the switch doesn't take it");
        bt.want = -1;
    }
}
static void bt_set(int on, int settle)
{
    if (dry) return;
    bt.want = on; bt.settle = settle; bt.logged = 0; bt.since = 0;
    bt.until = now_ms() + BT_GIVE_UP_MS;
    bt_tick();
}
/* the user's state: a request still open counts, not what the switch has meanwhile */
static int bt_user(void)
{
    char path[512];
    int st = bt.want >= 0 ? bt.want : bt_switch(path, sizeof path);
    return st == 2 ? -1 : st;
}

/* the battery: the hardware file's, else the machine's first by name; -1 without one */
static long battery_value(const char *file)
{
    char name[128], p[400];
    if (hw.battery[0]) snprintf(name, sizeof name, "%s", hw.battery);
    else if (!supply_find(1, NULL, name, sizeof name)) return -1;
    snprintf(p, sizeof p, POWER_SUPPLY "/%s/%s", name, file);
    return rd_long(p, -1);
}
static long capacity(void) { return battery_value("capacity"); }
/* battery voltage in mV: finer than the whole-percent capacity (a few mV per %) */
static long batt_mv(void) { long uv = battery_value("voltage_now"); return uv > 0 ? uv / 1000 : -1; }

/* low-power statistics (sleep_stats_dir/NAME, sleep_stats_hz; e.g. debugfs): count and
 * accumulated time of each; -1 if unreadable. They prove whether a sleep reached the
 * deep state; a reboot resets them. */
#define MAXSTAT 4
struct sstat { char name[32]; long long n, ticks; };
static void sleep_stats(struct sstat *st)
{
    const char *s = hw.stats_dir[0] && hw.stats_hz > 0 ? hw.stats : "";
    for (int i = 0; i < MAXSTAT; i++) {
        st[i] = (struct sstat){ "", -1, -1 };
        s += strspn(s, ", \t");
        size_t k = strcspn(s, ", \t");
        if (!k) continue;
        snprintf(st[i].name, sizeof st[i].name, "%.*s", (int)k, s);
        s += k;
        char p[192], l[96];
        snprintf(p, sizeof p, "%s/%s", hw.stats_dir, st[i].name);
        FILE *f = fopen(rp(p), "r");
        if (!f) continue;
        while (fgets(l, sizeof l, f)) {
            if (!strncmp(l, "Count:", 6)) st[i].n = strtoll(l + 6, NULL, 10);
            else if (!strncmp(l, "Accumulated Duration:", 21)) st[i].ticks = strtoll(l + 21, NULL, 10);
        }
        fclose(f);
    }
}
static void log_sleep_stats(const struct sstat *a, const struct sstat *b, time_t dt)
{
    for (int i = 0; i < MAXSTAT; i++) {
        if (a[i].n < 0 || b[i].n < 0 || a[i].ticks < 0 || b[i].ticks < 0) continue;
        long s = (long)((b[i].ticks - a[i].ticks) / hw.stats_hz);
        fprintf(stderr, ", %s +%lld (%ldh%02ldm", a[i].name, b[i].n - a[i].n, s / 3600, s / 60 % 60);
        if (dt > 0) fprintf(stderr, " = %ld %%", s * 100 / (long)dt);
        fprintf(stderr, ")");
    }
}

/* dwc3 comes back from suspend dead ("HS-PHY not in L2", "failed to
 * enable ep0out"): detach the gadget before suspending, afterwards rebind the
 * qcom glue (re-inits the PHY; a UDC re-attach or dwc3 core rebind doesn't
 * help) and attach it again. Only where the hardware file names the glue
 * (usb_rebind_driver, usb_rebind_device).
 * The rebind once hung the whole SoC: a race in
 * the glue unbind, where dwc3_qcom_remove re-allowed runtime PM after
 * switching the block off and a runtime-suspend worker read the dead
 * registers; fixed in the kernel. Still, on battery nothing needs USB,
 * so the rebind waits until a cable is plugged in (usb_pending; the main loop
 * checks it): fewer rebinds, fewer chances. */
static char gadget_udc[200];            /* the first gadget's UDC file */
static char udc[64];
static int usb_pending;                 /* woke on battery: rebind at the next plug-in */
static void usb_detach(void)
{
    if (dry || !hw.usb_drv[0]) return;
    if (usb_pending) return;            /* still detached since the last sleep; keep udc */
    udc[0] = 0;
    glob_t g;
    gadget_udc[0] = 0;
    if (!glob(rp("/sys/kernel/config/usb_gadget/*/UDC"), 0, NULL, &g)) {
        snprintf(gadget_udc, sizeof gadget_udc, "%s", g.gl_pathv[0]);
        globfree(&g);
    }
    if (!gadget_udc[0]) return;
    int fd = open(gadget_udc, O_RDONLY);
    if (fd < 0) return;
    ssize_t k = read(fd, udc, sizeof udc - 1);
    close(fd);
    udc[k > 0 ? k : 0] = 0;
    char *nl = strchr(udc, '\n');
    if (nl) *nl = 0;
    if (udc[0]) wr(gadget_udc, "\n");
}
static void usb_reattach(void)
{
    if (dry || !hw.usb_drv[0]) return;
    usb_pending = 0;
    char drv[160];
    snprintf(drv, sizeof drv, "%s/unbind", hw.usb_drv);
    wr(drv, hw.usb_dev);
    usleep(500000);
    snprintf(drv, sizeof drv, "%s/bind", hw.usb_drv);
    wr(drv, hw.usb_dev);
    if (!udc[0] || !gadget_udc[0]) return;
    char p[128];
    snprintf(p, sizeof p, "/sys/class/udc/%s", udc);
    for (int i = 0; i < 50 && access(rp(p), F_OK); i++) usleep(100000);
    int r = wr(gadget_udc, udc);
    stamp(); fprintf(stderr, "usb: glue rebound, gadget %s %s\n", udc, r < 0 ? "NOT re-attached" : "re-attached");
}

/* the kernel's active wakeup sources (debugfs; read-only software state), for
 * the log when a suspend is refused */
static void log_wakelocks(void)
{
    FILE *f = fopen(rp("/sys/kernel/debug/wakeup_sources"), "r");
    if (!f) return;
    char line[256], name[64], list[512] = "";
    unsigned long active_count, event_count, wakeup_count, expire_count, active_since;
    if (!fgets(line, sizeof line, f)) { fclose(f); return; }      /* header */
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%63s %lu %lu %lu %lu %lu", name, &active_count, &event_count, &wakeup_count,
                   &expire_count, &active_since) != 6 || !active_since) continue;
        if (strlen(list) + strlen(name) + 2 < sizeof list) { strcat(list, " "); strcat(list, name); }
    }
    fclose(f);
    stamp(); fprintf(stderr, "active wakeup sources:%s\n", list[0] ? list : " (none)");
}

/* an ALSA playback stream is running (music) */
static int audio_playing(void)
{
    DIR *d = opendir(rp("/proc/asound"));
    struct dirent *c, *p;
    int r = 0;
    while (d && !r && (c = readdir(d))) {
        if (strncmp(c->d_name, "card", 4)) continue;
        char path[300];
        snprintf(path, sizeof path, "/proc/asound/%s", c->d_name);
        DIR *cd = opendir(rp(path));
        while (cd && !r && (p = readdir(cd))) {
            size_t n = strlen(p->d_name);
            if (strncmp(p->d_name, "pcm", 3) || n < 4 || p->d_name[n - 1] != 'p') continue;
            char st[400], line[128];
            snprintf(st, sizeof st, "%s/%s/sub0/status", path, p->d_name);
            FILE *f = fopen(rp(st), "r");
            if (!f) continue;
            while (fgets(line, sizeof line, f)) if (strstr(line, "RUNNING")) r = 1;
            fclose(f);
        }
        if (cd) closedir(cd);
    }
    if (d) closedir(d);
    return r;
}

static void on_alarm(int sig) { (void)sig; }

/* The kernel's handshake against a suspend racing busy work: reading
 * wakeup_count blocks while a wakeup source is active (glassine-epdd-desktop holds one
 * while panel frames are queued or on the wire, kernel drivers their own),
 * writing it back arms the check, and "mem" then fails (EBUSY) if anything
 * fired since. Bounded: a source still active after WC_WAIT_S counts as a
 * refusal, so the caller logs it and retries; after a few it goes without
 * (handshake = 0), so one stuck source cannot keep the device awake. */
#define WC_WAIT_S 5
static int suspend_once(int handshake)
{
    if (dry) { sleep(3); return 0; }
    if (handshake) {
        int wc = open(rp(WAKEUP_COUNT), O_RDWR);
        if (wc >= 0) {
            struct sigaction sa = { .sa_handler = on_alarm }, was;  /* no SA_RESTART: read gets EINTR */
            sigaction(SIGALRM, &sa, &was);
            alarm(WC_WAIT_S);
            char b[32];
            ssize_t n = read(wc, b, sizeof b - 1);
            int err = errno;
            alarm(0);
            sigaction(SIGALRM, &was, NULL);
            if (n <= 0) {
                close(wc);
                stamp(); fprintf(stderr, "wakeup sources still active after %d s\n", WC_WAIT_S);
                return -(n < 0 && err != EINTR ? err : EBUSY);
            }
            /* back into the same open file: lseek, not a reopen (sysfs) */
            lseek(wc, 0, SEEK_SET);
            int ok = write(wc, b, n) == n;
            err = errno;
            close(wc);
            if (!ok) return -(err ? err : EBUSY);   /* EINVAL: an event since the read */
        }
    }
    int fd = open(rp(POWER_STATE), O_WRONLY);
    int ok = fd >= 0 && write(fd, "mem", 3) == 3;
    int err = errno;
    if (fd >= 0) close(fd);
    return ok ? 0 : -err;
}

/* a sensor hub's IIO streams (names starting with sensor_pause: the rotation's
 * accelerometer) off for the sleep: every sample is a report that wakes the SoC, and the
 * sticky sleep would re-suspend several times a second. Bit i of the result:
 * iio:device<i> was streaming (turned on again by sensors_resume). */
static unsigned sensors_pause(void)
{
    unsigned on = 0;
    for (int i = 0; hw.sensor[0] && i < 32; i++) {
        char p[96], b[32] = "";
        snprintf(p, sizeof p, "/sys/bus/iio/devices/iio:device%d/name", i);
        FILE *f = fopen(rp(p), "r");
        if (!f) continue;
        if (!fgets(b, sizeof b, f)) b[0] = 0;
        fclose(f);
        if (strncmp(b, hw.sensor, strlen(hw.sensor))) continue;
        snprintf(p, sizeof p, "/sys/bus/iio/devices/iio:device%d/buffer/enable", i);
        if (rd_long(p, 0) == 1 && !wr(p, "0")) on |= 1u << i;
    }
    if (on) { stamp(); fprintf(stderr, "sensor streams paused (0x%x)\n", on); }
    return on;
}

static void sensors_resume(unsigned on)
{
    for (int i = 0; i < 32; i++) {
        char p[96];
        if (!(on & 1u << i)) continue;
        snprintf(p, sizeof p, "/sys/bus/iio/devices/iio:device%d/buffer/enable", i);
        wr(p, "1");
    }
}

/* the pill's frames on the panel before the system freezes: reading
 * wakeup_count blocks while glassine-epdd-desktop still holds its wakeup source
 * (bounded by WC_WAIT_S); a hibernate's freeze would be refused while it does */
static void wait_wakeups(void)
{
    if (dry) return;
    int wc = open(rp(WAKEUP_COUNT), O_RDONLY);
    if (wc < 0) { usleep(1200000); return; }
    struct sigaction sa = { .sa_handler = on_alarm }, was;
    sigaction(SIGALRM, &sa, &was);
    alarm(WC_WAIT_S);
    char b[32];
    if (read(wc, b, sizeof b) <= 0) { stamp(); fprintf(stderr, "hibernate: wakeup sources still active after %d s\n", WC_WAIT_S); }
    alarm(0);
    sigaction(SIGALRM, &was, NULL);
    close(wc);
}

/* glassine-hibernate now: 0 = the session came back from a hibernate */
static int hibernate_now(void)
{
    if (dry) { stamp(); fprintf(stderr, "hibernate (dry run)\n"); sleep(3); return 0; }
    if (access(rp(HIBERNATE), X_OK)) { stamp(); fprintf(stderr, "hibernate: no %s\n", HIBERNATE); return -1; }
    wait_wakeups();
    sync();
    bt_tick();                          /* a switch that appeared since the sleep began */
    stamp(); fprintf(stderr, "hibernating\n");
    char cmd[600];
    snprintf(cmd, sizeof cmd, "%s now", rp(HIBERNATE));
    int rc = system(cmd);
    rc = rc == -1 ? -1 : WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
    stamp();
    if (rc == 0) fprintf(stderr, "resumed from hibernation\n");
    else fprintf(stderr, "hibernate refused or failed (glassine-hibernate exit %d)\n", rc);
    return rc == 0 ? 0 : -1;
}

/* the RTC alarm for the next of the sleep's deadlines (0 = none): relative, the
 * PMIC RTC is read-only and far from system time. 0 = armed (or none needed) */
static int arm_alarm(time_t a, time_t b)
{
    time_t at = a && b ? (a < b ? a : b) : a ? a : b;
    wr(hw.rtc, "0");
    if (!at) return 0;
    char buf[32];
    long in = (long)(at - time(NULL));
    snprintf(buf, sizeof buf, "+%ld", in > 1 ? in : 1);
    return wr(hw.rtc, buf);
}

/* the input devices; what each may say: the power key, the cover */
struct dev { int fd, power, cover; };
static struct dev inputs[MAXDEV];
static int ninputs;

/* may this event device send KEY_POWER / SW_LID: by the hardware file's name, else by
 * the capabilities sysfs shows (hex words of the kernel's long, the highest first) */
static int has_bit(const char *event, const char *cap, unsigned bit)
{
    char p[400], words[1024], *w[64];
    int n = 0;
    snprintf(p, sizeof p, INPUT_CLASS "/%s/device/capabilities/%s", event, cap);
    rd_word(p, words, sizeof words);
    for (char *t = strtok(words, " "); t && n < 64; t = strtok(NULL, " ")) w[n++] = t;
    unsigned bits = 8 * sizeof(long), i = bit / bits;
    return i < (unsigned)n && (strtoul(w[n - 1 - i], NULL, 16) >> (bit % bits) & 1);
}

static void scan_inputs(void)
{
    ninputs = 0;
    DIR *dir = opendir(rp("/dev/input/"));
    struct dirent *e;
    while (dir && (e = readdir(dir)) && ninputs < MAXDEV) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char path[300], sys[400], name[128];
        snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        int fd = open(rp(path), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        snprintf(sys, sizeof sys, INPUT_CLASS "/%s/device/name", e->d_name);
        rd_word(sys, name, sizeof name);
        int power = hw.power_input[0] ? !strcmp(name, hw.power_input) : has_bit(e->d_name, "key", KEY_POWER);
        int cover = hw.cover_input[0] ? !strcmp(name, hw.cover_input) : has_bit(e->d_name, "sw", SW_LID);
        static int logged;
        if ((power || cover) && logged < 2) { logged++; stamp(); fprintf(stderr, "watching %s \"%s\"\n", path, name); }
        inputs[ninputs++] = (struct dev){ fd, power, cover };
    }
    if (dir) closedir(dir);
}

/* ACPI's power button says KEY_WAKEUP after every resume, whatever woke the machine, and
 * after an attempt that was given up */
static const char WAKE_KEY[] = "a wake-up key";

/* read away what the inputs have queued; during a sleep this says what woke us: a power
 * key press or the cover opening, else WAKE_KEY: somebody, or an alarm */
static const char *drain_inputs(void)
{
    const char *woke = NULL;
    struct input_event ev[32];
    ssize_t k;
    for (int i = 0; i < ninputs; i++)
        while ((k = read(inputs[i].fd, ev, sizeof ev)) > 0)
            for (int j = 0; j < (int)(k / sizeof *ev); j++) {
                if (inputs[i].power && ev[j].type == EV_KEY && ev[j].code == KEY_POWER && ev[j].value == 1) woke = "power key";
                if (!woke && inputs[i].power && ev[j].type == EV_KEY && ev[j].code == KEY_WAKEUP && ev[j].value == 1) woke = WAKE_KEY;
                if (inputs[i].cover && ev[j].type == EV_SW && ev[j].code == SW_LID && ev[j].value == 0) woke = "cover";
            }
    return woke;
}

/* an event may follow the resume by a driver's debounce time */
static const char *input_wake(void)
{
    const char *woke = drain_inputs(), *late;
    if (woke && woke != WAKE_KEY) return woke;
    struct pollfd pf[MAXDEV];
    int n = 0;
    for (int i = 0; i < ninputs; i++) if (inputs[i].power || inputs[i].cover) pf[n++] = (struct pollfd){ inputs[i].fd, POLLIN, 0 };
    if (n) poll(pf, n, 300);
    late = drain_inputs();
    return late ? late : woke;
}

/* is there any way to know the user's wakeup? Without one a sleep would never end */
static int can_wake(void)
{
    if (hw.nwake) return 1;
    for (int i = 0; i < ninputs; i++) if (inputs[i].power || inputs[i].cover) return 1;
    return 0;
}

/* the hardware file's sleep_hook, "sleep", "hibernate" or "wake": at most
 * sleep_hook_timeout seconds, then it and its process group are killed */
static void run_hook(const char *phase)
{
    if (!hw.hook[0]) return;
    const char *h = rp(hw.hook);
    if (access(h, X_OK)) { stamp(); fprintf(stderr, "sleep hook: no %s\n", hw.hook); return; }
    pid_t pid = fork();
    if (pid < 0) { stamp(); fprintf(stderr, "sleep hook: %s\n", strerror(errno)); return; }
    if (!pid) {
        setpgid(0, 0);
        execl(h, h, phase, (char *)NULL);
        _exit(127);
    }
    setpgid(pid, pid);
    int64_t until = now_ms() + (int64_t)hw.hook_s * 1000;
    int st = 0;
    pid_t r;
    while (!(r = waitpid(pid, &st, WNOHANG)) && now_ms() < until) usleep(20000);
    if (!r) {
        kill(-pid, SIGKILL);
        stamp(); fprintf(stderr, "sleep hook %s: still running after %d s, killed\n", phase, hw.hook_s);
        /* (one stuck in the kernel is reaped later, never waited for) */
        for (int i = 0; i < 25 && !waitpid(pid, &st, WNOHANG); i++) usleep(20000);
    } else if (r == pid && !(WIFEXITED(st) && !WEXITSTATUS(st))) {
        stamp(); fprintf(stderr, "sleep hook %s: failed\n", phase);
    }
}

static int64_t boot_ms(void)            /* counts the time suspended too */
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* one user-level sleep: lasts until a user wakeup (or USB, or failure);
 * hib: hibernate at once (the Power popup) instead of a suspend */
static void do_sleep(const char *why, int hib)
{
    if (!hib && !hw.on_charger && usb_online()) {
        stamp(); fprintf(stderr, "%s: USB connected, suspend impossible, ignored\n", why);
        return;
    }
    if (!hib && !can_wake()) {
        stamp(); fprintf(stderr, "%s: no power key or cover to wake by, not sleeping\n", why);
        return;
    }
    stamp(); fprintf(stderr, "%s (%s)\n", hib ? "hibernate" : "sleep", why);
    int handshake = !dry;
    int wifi_was = wifi_on(), wifi_is = wifi_was, bt_was = bt_user();
    int hibernated = hib;               /* Bluetooth's switch may be a new one */
    /* the sleep pill: the shell's theme, the screen's turn and the time;
     * glassine-epdd-desktop draws it over the page, else its plain bar */
    unlink(rp(SLEEP_PILL));
    if (access(rp(SLEEP_PILL_BIN), X_OK) == 0) {
        char cmd[1200];
        snprintf(cmd, sizeof cmd, "timeout 3 %s%s %s >/dev/null 2>&1", rp(SLEEP_PILL_BIN),
                 hib ? " -m hibernate" : "", rp(SLEEP_PILL));
        if (system(cmd) != 0) { stamp(); fprintf(stderr, "sleep pill: renderer failed, the bar instead\n"); }
    }
    epdd("sleep\n");
    run_hook(hib ? "hibernate" : "sleep");
    light(0);
    if (bt_was == 1) bt_set(0, 0);
    if (wifi_is && (cf.wifi_after == 0 || hib) && !dry) { wifi_set(0); wifi_is = 0; }
    /* the banner GC16 must be on the panel before the system freezes, else its
     * queued frames go out at resume and the banner only flashes on wake.
     * glassine-epdd-desktop holds a wakeup source while frames are queued, and
     * the wakeup_count handshake in suspend_once waits for it. Without
     * CONFIG_PM_WAKELOCKS a fixed 1.2 s */
    if (!handshake || access(rp("/sys/power/wake_lock"), F_OK)) usleep(1200000);
    sync();

    time_t t0 = time(NULL), alarm_at = 0, hib_at = 0;
    long p0 = capacity(), v0 = batt_mv();
    struct sstat stat0[MAXSTAT], stat1[MAXSTAT];
    sleep_stats(stat0);
    usb_detach();
    unsigned sensors = dry ? 0 : sensors_pause();
    if (wifi_is && cf.wifi_after > 0) alarm_at = t0 + cf.wifi_after * MINUTE;
    /* on battery only: with USB the kernel refuses the suspend anyway */
    if (!hib && cf.hib_after > 0 && access(rp(HIBERNATE), X_OK) == 0) hib_at = t0 + (time_t)cf.hib_after * MINUTE;
    if ((alarm_at || hib_at) && arm_alarm(alarm_at, hib_at) < 0) {
        stamp(); fprintf(stderr, "no RTC alarm:%s%s\n", alarm_at ? " wifi off now" : "", hib_at ? " no hibernate" : "");
        if (alarm_at) { wifi_set(0); wifi_is = 0; alarm_at = 0; }
        hib_at = 0;
    }
    int wakes = 0, busy = 0, quick = 0;
    if (hib) hibernate_now();           /* back (resumed or refused): the page again */
    /* against the counts from before the first suspend: a key press between two
     * attempts (during a pause after EBUSY) counts too */
    unsigned long c0[MAXWAKE], c1[MAXWAKE];
    /* without the named interrupts, the input events say who woke us */
    int by_input = !irq_counts(c0);
    if (by_input) drain_inputs();
    for (; !hib;) {
        bt_tick();
        int64_t before = boot_ms();
        int r = suspend_once(handshake && busy < 4);
        int at_once = r >= 0 && boot_ms() - before < QUICK_MS;
        irq_counts(c1);
        int user = -1;
        for (int i = 0; i < hw.nwake; i++) if (c1[i] != c0[i]) { user = i; break; }
        const char *woke = user >= 0 ? hw.wake[user] : by_input ? input_wake() : NULL;
        /* our own alarm, or no suspend at all: the wake-up key says nothing then */
        if (woke == WAKE_KEY && (r < 0 || (alarm_at && time(NULL) >= alarm_at - 2) || (hib_at && time(NULL) >= hib_at - 2)))
            woke = NULL;
        if (woke) { stamp(); fprintf(stderr, "woken by %s\n", woke); break; }
        /* where a sleep may begin with a charger online, one being online says nothing */
        if (!hw.on_charger && usb_online()) { stamp(); fprintf(stderr, "woken, USB connected\n"); break; }
        if (alarm_at && time(NULL) >= alarm_at - 2) {
            stamp(); fprintf(stderr, "slept %d min: ", cf.wifi_after);
            wifi_set(0); wifi_is = 0; alarm_at = 0;
            arm_alarm(0, hib_at);
        }
        if (hib_at && time(NULL) >= hib_at - 2 && usb_online()) {
            /* only a sleep on battery ends in a hibernate: ask again later */
            hib_at = time(NULL) + (time_t)cf.hib_after * MINUTE;
            arm_alarm(alarm_at, hib_at);
        } else if (hib_at && time(NULL) >= hib_at - 2) {
            stamp(); fprintf(stderr, "slept %d min: hibernate\n", cf.hib_after);
            hib_at = 0;
            arm_alarm(alarm_at, 0);
            hibernated = 1;
            if (hibernate_now() == 0) break;    /* resumed: a user wakeup (the power key) */
            /* refused: keep sleeping, Bluetooth (attached again, so on) off again first */
            if (bt_was >= 0) bt_set(0, 1);
            for (int i = 0; i < 12 && bt.want >= 0; i++) { usleep(250000); bt_tick(); }
            continue;
        }
        if (r < 0) {
            quick = 0;
            /* 1, 2, ... 10 s between attempts; the wakelock list at the 1st, 10th, ... */
            if (busy++ % 10 == 0) { stamp(); fprintf(stderr, "suspend refused (%d): %s\n", busy, strerror(-r)); log_wakelocks(); }
            sleep(busy < 10 ? busy : 10);
            continue;
        }
        if (busy) { stamp(); fprintf(stderr, "suspended after %d refused attempts\n", busy); busy = 0; }
        wakes++;
        /* a moment for whatever woke us (a packet, a gauge interrupt) to be
         * handled; a repeated suspend right away tends to abort (EBUSY) */
        usleep(500000);
        /* a suspend that keeps returning at once: 1, 2, ... 10 s between attempts */
        quick = at_once ? quick + 1 : 0;
        if (quick >= QUICK_MAX) {
            if (quick == QUICK_MAX) { stamp(); fprintf(stderr, "suspend returned at once %d times, pausing\n", quick); log_wakelocks(); }
            sleep(quick - QUICK_MAX < 10 ? quick - QUICK_MAX + 1 : 10);
        }
    }
    if (alarm_at || hib_at) wr(hw.rtc, "0");
    time_t dt = time(NULL) - t0;
    long v1 = batt_mv();                /* before the USB/WiFi/light work loads the battery */
    sleep_stats(stat1);
    if (usb_online()) usb_reattach();
    else if (!dry && !usb_pending && hw.usb_drv[0]) {
        usb_pending = 1;
        stamp(); fprintf(stderr, "usb: on battery, glue rebind deferred until plug-in\n");
    }
    long p1 = capacity();
    stamp(); fprintf(stderr, "awake after %ldh%02ldm, %d spurious wakeups", (long)dt / 3600, (long)dt / 60 % 60, wakes);
    if (p0 >= 0 && p1 >= 0)
        fprintf(stderr, ", battery %ld%% -> %ld%%", p0, p1);
    if (v0 > 0 && v1 > 0) fprintf(stderr, ", %ld -> %ld mV", v0, v1);
    log_sleep_stats(stat0, stat1, dt);
    fprintf(stderr, "\n");
    load_conf(0);
    managed_tick();
    light(1);
    run_hook("wake");
    if (wifi_was && !wifi_is) wifi_set(1);
    /* a new switch starts on: the one that was off before is turned off again */
    if (bt_was == 1 || (bt_was == 0 && hibernated)) bt_set(bt_was, hibernated);
    sensors_resume(sensors);
    epdd("wake\n");
}

/* Managed light: brighter and cooler by day, dimmer and warmer at night (the
 * settings' "Managed brightness & warmth"). Day = sunrise to sunset
 * at the time zone's location (zone1970.tab), with a 90-minute fade centred on
 * each: f = 0 at night, 1 by day; brightness = bmin + (bmax - bmin) * f,
 * warmth = wmax - (wmax - wmin) * f, then the user's offsets on top. */
static double zlat = NAN, zlon = NAN;
static char zname[96];

static int tab_coord(const char *s, int deg_digits, double *out)
{
    int n = 0;
    while (s[1 + n] >= '0' && s[1 + n] <= '9') n++;
    if ((s[0] != '+' && s[0] != '-') || n < deg_digits + 2) return -1;
    char d[8] = "", m[3] = "", sec[3] = "";
    memcpy(d, s + 1, deg_digits); memcpy(m, s + 1 + deg_digits, 2);
    if (n >= deg_digits + 4) memcpy(sec, s + 3 + deg_digits, 2);
    *out = (atoi(d) + atoi(m) / 60.0 + atoi(sec) / 3600.0) * (s[0] == '-' ? -1 : 1);
    return 0;
}

/* the zone name (/etc/localtime -> .../zoneinfo/REGION/CITY) and its coordinates */
static void zone_locate(void)
{
    char z[160] = "", l[256];
    ssize_t k = readlink("/etc/localtime", l, sizeof l - 1);
    const char *p;
    if (k > 0) { l[k] = 0; if ((p = strstr(l, "zoneinfo/"))) snprintf(z, sizeof z, "%s", p + 9); }
    if (!*z) { FILE *f = fopen("/etc/timezone", "r"); if (f) { if (fscanf(f, "%159s", z) != 1) *z = 0; fclose(f); } }
    if (!strcmp(z, zname)) return;
    snprintf(zname, sizeof zname, "%s", z);
    zlat = zlon = NAN;
    const char *tabs[] = { ZONEINFO "zone1970.tab", ZONEINFO "zone.tab" };
    for (int i = 0; i < 2 && isnan(zlat) && *z; i++) {
        FILE *f = fopen(tabs[i], "r");
        char line[512], cc[64], co[32], name[128];
        while (f && fgets(line, sizeof line, f)) {
            if (*line == '#' || sscanf(line, "%63s %31s %127s", cc, co, name) != 3 || strcmp(name, z)) continue;
            char *lon = co + 1;
            while (*lon && *lon != '+' && *lon != '-') lon++;
            double la, lo;
            char lat[16];
            snprintf(lat, sizeof lat, "%.*s", (int)(lon - co), co);
            if (!tab_coord(lat, 2, &la) && !tab_coord(lon, 3, &lo)) { zlat = la; zlon = lo; }
            break;
        }
        if (f) fclose(f);
    }
    stamp(); fprintf(stderr, "light: zone %s at %.2f %.2f\n", *z ? z : "?", zlat, zlon);
}

/* NOAA's sunrise/sunset (zenith 90.833 deg), local hours; no location: 7..19 */
static void sun_times(const struct tm *lt, double *rise, double *set)
{
    if (isnan(zlat)) { *rise = 7; *set = 19; return; }
    double g = 2 * M_PI / 365 * lt->tm_yday;
    double eqt = 229.18 * (0.000075 + 0.001868 * cos(g) - 0.032077 * sin(g) - 0.014615 * cos(2 * g) - 0.040849 * sin(2 * g));
    double dec = 0.006918 - 0.399912 * cos(g) + 0.070257 * sin(g) - 0.006758 * cos(2 * g) + 0.000907 * sin(2 * g)
                 - 0.002697 * cos(3 * g) + 0.00148 * sin(3 * g);
    double la = zlat * M_PI / 180;
    double c = cos(90.833 * M_PI / 180) / (cos(la) * cos(dec)) - tan(la) * tan(dec);
    double off = lt->tm_gmtoff / 3600.0;
    if (c > 1) { *rise = *set = 12; return; }           /* polar night */
    if (c < -1) { *rise = 0; *set = 24; return; }       /* polar day */
    double ha = acos(c) * 180 / M_PI;
    *rise = (720 - 4 * (zlon + ha) - eqt) / 60 + off;
    *set = (720 - 4 * (zlon - ha) - eqt) / 60 + off;
}

static double fclamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

/* every loop (10 s) while awake: the schedule now; the light follows it when managed */
static void managed_tick(void)
{
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    static int yday = -1;
    static double rise, set;
    static time_t zchk;
    if (now - zchk > 60) { zchk = now; zone_locate(); yday = -1; }
    if (lt.tm_yday != yday) { yday = lt.tm_yday; sun_times(&lt, &rise, &set); }
    double x = lt.tm_hour + lt.tm_min / 60.0 + lt.tm_sec / 3600.0;
    double f = fclamp01((x - (rise - 0.75)) / 1.5) * fclamp01((set + 0.75 - x) / 1.5);
    lm.b = (int)lround(lm.bmin + (lm.bmax - lm.bmin) * f);
    lm.w = (int)lround(lm.wmax - (lm.wmax - lm.wmin) * f);
    char buf[256];
    snprintf(buf, sizeof buf, "zone=%s\nlocated=%d\nsunrise=%.3f\nsunset=%.3f\nb=%d\nw=%d\n",
             *zname ? zname : "?", !isnan(zlat), rise, set, lm.b, lm.w);
    static char last[256];
    /* managed light is for two banks only (the settings offer it there) */
    if (lamp_find() != LAMP_BANKS) return;
    if (strcmp(buf, last)) {
        snprintf(last, sizeof last, "%s", buf);
        int fd = print_only ? -1 : open(rp(LIGHT_RUN ".tmp"), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (print_only) { fputs(buf, stdout); fd = -1; }
        if (fd >= 0) {
            int ok = write(fd, buf, strlen(buf)) == (ssize_t)strlen(buf);
            close(fd);
            if (ok) rename(rp(LIGHT_RUN ".tmp"), rp(LIGHT_RUN));
        }
    }
    if (!lm.on) return;
    int br = (int)lround(managed_b() * 28 / 100.0), ct = (int)lround(clamp100(lm.w + lm.woff) * 24 / 100.0);
    if (br != lm.br || ct != lm.ct) light(1);
}

/* a shutdown has started: the mark that says so, NULL: none (FR-013 of the shell's spec 009) */
static const char *shutting_down(void)
{
    static char p[2][256];
    snprintf(p[0], sizeof p[0], "%s", rp("/run/glassine-shutdown-screen.lock"));
    snprintf(p[1], sizeof p[1], "%s", rp("/run/glassine/shutdown"));
    for (int i = 0; i < 2; i++) if (access(p[i], F_OK) == 0) return p[i];
    return NULL;
}

/* SIGUSR1: sleep now, SIGUSR2: hibernate now (the shell's Power popup:
 * glassine-power-root sleep / hibernate) */
static volatile sig_atomic_t sleep_req, hib_req;
static void on_usr1(int s) { (void)s; sleep_req = 1; }
static void on_usr2(int s) { (void)s; hib_req = 1; }

int main(int argc, char **argv)
{
    dry = argc > 1 && !strcmp(argv[1], "-n");
    print_only = argc > 1 && !strcmp(argv[1], "-p");
    if (getenv("GLASSINE_POWER_CONF")) CONF = getenv("GLASSINE_POWER_CONF");
    if (argc > 1 && !strcmp(argv[1], "-s")) {
        const char *sd = shutting_down();
        if (sd) printf("a shutdown has started (%s)\n", sd);
        return sd != NULL;
    }
    load_hw();
    if (print_only) {                   /* the test's view: no files written, nothing switched */
        load_conf(1);
        managed_tick();
        light(1);
        return 0;
    }
    struct sigaction usr1 = { .sa_handler = on_usr1 };     /* poll returns EINTR */
    sigaction(SIGUSR1, &usr1, NULL);
    struct sigaction usr2 = { .sa_handler = on_usr2 };
    sigaction(SIGUSR2, &usr2, NULL);
    setup_perms();
    load_conf(1);
    managed_tick();
    light(1);
    scan_inputs();
    int64_t awake_since = now_ms(), last_input = now_ms(), last_rescan = now_ms();
    int idle_blocked = 0;               /* "not sleeping because ..." logged for this idle period */
    int wifi_restore = access(rp(WIFI_MARK), F_OK) == 0, wifi_tries = 0;
    for (;;) {
        if (wifi_restore && !dry && wifi_tries++ < 12) {      /* ~2 min for NetworkManager to come up */
            if (wifi_set(1) == 0) wifi_restore = 0;
        }
        struct pollfd pf[MAXDEV];
        for (int i = 0; i < ninputs; i++) pf[i] = (struct pollfd){ inputs[i].fd, POLLIN, 0 };
        /* 250 ms while a Bluetooth switch is awaited; 2 s while a USB rebind waits for the cable, so the host sees the gadget soon */
        if (poll(pf, ninputs, bt.want >= 0 ? 250 : usb_pending ? 2000 : 10000) < 0 && errno != EINTR) return 1;
        bt_tick();
        if (usb_pending && usb_online()) { stamp(); fprintf(stderr, "usb: plugged in\n"); usb_reattach(); }
        if (hw.hook[0]) while (waitpid(-1, NULL, WNOHANG) > 0) {}
        for (int i = 0; i < ninputs; i++)   /* a device went away (a pen proxy restart): rescan now */
            if (pf[i].revents & (POLLERR | POLLHUP | POLLNVAL)) last_rescan = 0;
        load_conf(0);
        managed_tick();
        const char *go = NULL;
        for (int i = 0; i < ninputs; i++) {
            struct input_event ev[32];
            ssize_t k;
            while ((k = read(inputs[i].fd, ev, sizeof ev)) > 0)
                for (int j = 0; j < (int)(k / sizeof *ev); j++) {
                    last_input = now_ms();
                    idle_blocked = 0;
                    if ((!inputs[i].power && !inputs[i].cover) || (ev[j].type != EV_KEY && ev[j].type != EV_SW)) continue;
                    stamp(); fprintf(stderr, "%s %s %d value %d\n",
                                     !inputs[i].cover || (inputs[i].power && ev[j].type == EV_KEY) ? "power" : "hall",
                                     ev[j].type == EV_SW ? "switch" : "key", ev[j].code, ev[j].value);
                    int power = inputs[i].power && ev[j].type == EV_KEY && ev[j].code == KEY_POWER && ev[j].value == 1;
                    int closed = inputs[i].cover && ev[j].type == EV_SW && ev[j].code == SW_LID && ev[j].value == 1;
                    if (now_ms() - awake_since > GRACE_MS && ((power && cf.power_key) || (closed && cf.cover)))
                        go = sleeps_itself() ? power ? "power key" : "cover" : NULL;
                }
        }
        if (!go && cf.idle_min > 0 && sleeps_itself() && now_ms() - last_input > (int64_t)cf.idle_min * MINUTE * 1000) {
            /* /run/glassine-no-sleep: a root job that must finish (glassine-setup-apply holds it) */
            const char *no = usb_online() ? "USB connected" : audio_playing() ? "audio playing" :
                             access(rp("/run/glassine-no-sleep"), F_OK) == 0 ? "/run/glassine-no-sleep" : NULL;
            if (!no) go = "idle";
            else if (!idle_blocked) { idle_blocked = 1; stamp(); fprintf(stderr, "idle, no sleep: %s\n", no); }
        }
        int hib = 0;
        if (!go && hib_req) { go = "menu"; hib = 1; }
        if (!go && sleep_req) go = "menu";
        sleep_req = hib_req = 0;
        const char *sd = go ? shutting_down() : NULL;
        if (sd) { stamp(); fprintf(stderr, "no %s (%s): a shutdown has started (%s)\n", hib ? "hibernate" : "sleep", go, sd); go = NULL; }
        if (go) {
            do_sleep(go, hib);
            sleep_req = hib_req = 0;
            drain_inputs();
            awake_since = last_input = now_ms();
        }
        /* (un)plugged input devices (pen proxy restarts, keyboards) */
        if (now_ms() - last_rescan > 60000) {
            for (int i = 0; i < ninputs; i++) close(inputs[i].fd);
            scan_inputs();
            last_rescan = now_ms();
        }
    }
}
