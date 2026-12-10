/* Sleeps on kernel uevents; when the receiver's audio formats change, has Android read them again.
 * Also restarts audioserver and the audio HAL together after audioserver aborts (the stock HAL's writer can block across an
 * HDMI disconnect) or when the HAL has died on its own: the HAL is oneshot, so nothing else brings it back and sound stays dead. */
#define LOG_TAG "TesseractAudio"
#include <android/log.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/system_properties.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define AUD_CAP "/sys/class/amhdmitx/amhdmitx0/aud_cap"
#define HEAL_MAX 3
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

static int read_caps(char *b, size_t cap)
{
    FILE *f = fopen(AUD_CAP, "r");
    if (!f) return 0;
    size_t n = fread(b, 1, cap - 1, f);
    fclose(f);
    b[n] = 0;
    return (int)n;
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int is_audioserver(int pid)
{
    char p[40], c[64] = "";
    snprintf(p, sizeof(p), "/proc/%d/cmdline", pid);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    size_t n = fread(c, 1, sizeof(c) - 1, f);
    fclose(f);
    c[n] = 0;
    return !strcmp(c, "/system/bin/audioserver");
}

/* the pid is rescanned only when the last one is gone, so a check is one small read */
static int audioserver_pid(int last)
{
    if (last > 0 && is_audioserver(last)) return last;
    DIR *d = opendir("/proc");
    if (!d) return 0;
    int found = 0;
    struct dirent *e;
    while (!found && (e = readdir(d)))
        if (e->d_name[0] >= '1' && e->d_name[0] <= '9' && is_audioserver(atoi(e->d_name))) found = atoi(e->d_name);
    closedir(d);
    return found;
}

static void run(const char *cmd, const char *arg)
{
    pid_t p = fork();
    if (p == 0) { execl(cmd, cmd, arg, (char *)NULL); _exit(127); }
    if (p > 0) waitpid(p, NULL, 0);
}

static int hal_dead(void)
{
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("init.svc.vendor.audio-hal-2-0", v);
    return !strcmp(v, "stopped");
}

/* both at once: restarting audioserver alone makes Fire OS reopen the device in the running HAL, which crashes it */
static void restart_audio(void)
{
    run("/system/bin/stop", "audioserver");
    run("/system/bin/stop", "vendor.audio-hal-2-0");
    sleep(1);
    run("/system/bin/start", "vendor.audio-hal-2-0");
    run("/system/bin/start", "audioserver");
}

static int refresh(const char *dex)
{
    pid_t p = fork();
    if (p < 0) return -1;
    if (!p) {
        setenv("CLASSPATH", dex, 1);
        execl("/system/bin/app_process", "app_process", "/system/bin", "HdmiRefresh", (char *)NULL);
        _exit(127);
    }
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int hdmi_event(const char *m, ssize_t n)
{
    for (const char *p = m; p < m + n; p += strlen(p) + 1)
        if (!strcmp(p, "SWITCH_NAME=hdmi") || !strcmp(p, "SWITCH_NAME=hdmi_audio") || strstr(p, "amhdmitx"))
            return 1;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    pid_t d = fork();
    if (d) return d < 0;
    setsid();
    int nul = open("/dev/null", O_RDWR);
    if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
    struct sockaddr_un one = { .sun_family = AF_UNIX, .sun_path = "\0tvp_audio_watch" };
    int g = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (g < 0 || bind(g, (struct sockaddr *)&one, sizeof(sa_family_t) + 17) < 0) return 0;
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    int s = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    if (s < 0 || bind(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) return 1;
    static char last[4096], now[4096], again[4096], msg[8192];
    int due = 1, tries = 0, heal = 0, as_pid = audioserver_pid(0);
    char sw[PROP_VALUE_MAX] = "";
    __system_property_get("persist.vendor.tvp.audio", sw);
    int noheal = strstr(sw, "noheal") != NULL;
    double crash_t = 0, dead_t = 0, hdmi_t = now_s(), due_t = hdmi_t, heals[HEAL_MAX] = { 0 };
    for (;;) {
        struct pollfd pf = { s, POLLIN, 0 };
        int r = poll(&pf, 1, noheal ? (due ? (tries ? 30000 : 3000) : -1) : 2000);
        if (r > 0) {
            ssize_t n = recv(s, msg, sizeof(msg) - 1, 0);
            if (n > 0) { msg[n] = 0; if (hdmi_event(msg, n)) { due = 1; tries = 0; hdmi_t = due_t = now_s(); } }
            continue;
        }
        if (!noheal) {
            int p = audioserver_pid(as_pid);
            double t = now_s();
            if (p && p != as_pid) {
                if (as_pid) { heal = 1; crash_t = t; }
                as_pid = p;
            }
            if (!hal_dead()) dead_t = 0;
            else if (!dead_t) dead_t = t;
            else if (t - dead_t >= 4 && !heal) { heal = 1; crash_t = t - 6; hdmi_t = t - 6; }
            /* wait for HDMI to settle (6 s quiet, 30 s at most), then restart once; at most 3 per 10 minutes */
            if (heal && t - crash_t >= 6 && (t - hdmi_t >= 6 || t - crash_t >= 30)) {
                int recent = 0;
                for (int i = 0; i < HEAL_MAX; i++) if (heals[i] && t - heals[i] < 600) recent++;
                if (recent < HEAL_MAX) {
                    for (int i = 0; i < HEAL_MAX; i++) if (!heals[i] || t - heals[i] >= 600) { heals[i] = t; break; }
                    LOGI("%s; restarting audioserver and the audio HAL to bring the sound back",
                         dead_t ? "audio HAL died" : "audioserver aborted");
                    restart_audio();
                    dead_t = 0;
                    sleep(2);
                    as_pid = audioserver_pid(0);
                    due = 1; tries = 0; due_t = hdmi_t = now_s();
                }
                heal = 0;
            }
            if (!due || heal || t - due_t < (tries ? 30 : 3)) continue;
        }
        if (!due) continue;
        if (!read_caps(now, sizeof(now)) || !strstr(now, "PCM")) { due = 0; continue; }
        sleep(1);
        read_caps(again, sizeof(again));
        if (strcmp(now, again)) continue;
        if (!strcmp(now, last)) { due = 0; continue; }
        due_t = now_s();
        int rc = refresh(argv[1]);
        LOGI("hdmi formats changed; Android refresh -> %d", rc);
        if (rc == 0 || rc == 2 || ++tries > 20) { memcpy(last, now, sizeof(last)); due = 0; tries = 0; }
    }
}
