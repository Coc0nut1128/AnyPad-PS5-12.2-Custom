/* AnyPad PS5 -- Bluetooth game controllers on the PlayStation 5.
 *
 * Pads from other consoles and brands connect to the console's own
 * Bluetooth chip, beside the DualSense, and appear to games as DualSense
 * controllers of the main user.
 *
 *   hci_usb.c   the Bluetooth chip, shared with the system's driver
 *   host.c      pairing, reconnection, L2CAP, SDP and HID (Classic)
 *   le.c        the same over Bluetooth LE
 *   profiles.c  each controller's reports
 *   ps5_vpad.c  the virtual DualSense each pad drives
 *   web.c       the menu: a page on port 8095
 *   (no console hotkey: a plain payload cannot read the DualSense; the menu opens from the media row)
 *
 * ALPHA: see PRUEBAS.md for what has been tried on a console.
 *
 * Stability comes first. It only touches what it created: its own Bluetooth
 * links, its own virtual pads, its own files under /data/anypad. When
 * something it depends on fails, it says so (log, notification, the menu)
 * and stays out of the way instead of retrying forever.
 *
 * The menu is started first, before anything that can fail, so that it is
 * there to explain a failure. It is a web page: from a phone or a PC at the
 * address the start-up notification gives, or on the console itself by
 * holding a button combination on the DualSense (L2 + R2 + OPTIONS for 1.5
 * seconds unless /data/anypad/config.ini says otherwise).
 *
 * Stopping: the menu's button, or create /data/anypad/stop. It disconnects
 * its pads, removes its virtual pads, puts back the controller setting it
 * changed, and exits. It does the same by itself when the console starts
 * going to rest mode (read from SceSystemStateMgrInfo), so nothing of it is left half-way across a sleep.
 * Pairing: the menu's button, or create /data/anypad/pair.
 */
#include <dlfcn.h>
#include "sce_dynamic.h"
#include <stddef.h>

// 定义全局函数指针实体
int (*p_scePadInit)(void) = NULL;
int (*p_sceUserServiceInitialize)(void *) = NULL;
int (*p_sceUserServiceGetForegroundUser)(int *) = NULL;
int (*p_sceUserServiceGetInitialUser)(int *) = NULL;
int (*p_scePadSetProcessPrivilege)(unsigned int) = NULL;
int (*p_scePadVirtualDeviceAddDevice)(void *, int) = NULL;
int (*p_scePadVirtualDeviceInsertData)(int, const void *) = NULL;
int (*p_scePadVirtualDeviceDeleteDevice)(int) = NULL;
int (*p_scePadOpen)(int, int, int, void *) = NULL;
int (*p_scePadClose)(int) = NULL;
int (*p_scePadReadState)(int, void *) = NULL;
int (*p_scePadGetHandle)(int, int, int) = NULL;
int (*p_sceAppInstUtilInitialize)(void) = NULL;
int (*p_sceAppInstUtilTerminate)(void) = NULL;
int (*p_sceAppInstUtilAppInstallTitleDir)(const char*, const char*, void*) = NULL;
int (*p_sceAppInstUtilAppUnInstall)(const char*) = NULL;
int (*p_sceUserServiceGetLoginUserIdList)(int list[4]) = NULL;
int (*p_sceSystemServiceLaunchWebBrowser)(const char*, void*) = NULL;
int (*p_scePadVirtualDeviceGetRemoteSetting)(int, void *) = NULL;

__attribute__((constructor)) 
static void preload_sce_libraries(void) {
    void *hPad = dlopen("libScePad.sprx", RTLD_LAZY | RTLD_GLOBAL);
    void *hUser = dlopen("libSceUserService.sprx", RTLD_LAZY | RTLD_GLOBAL);
    void *hSys = dlopen("libSceSystemService.sprx", RTLD_LAZY | RTLD_GLOBAL);
    void *hApp = dlopen("libSceAppInstUtil.sprx", RTLD_LAZY | RTLD_GLOBAL);
    

    if (hPad) {
        p_scePadInit = dlsym(hPad, "scePadInit");
        p_scePadSetProcessPrivilege = dlsym(hPad, "scePadSetProcessPrivilege");
        p_scePadVirtualDeviceAddDevice = dlsym(hPad, "scePadVirtualDeviceAddDevice");
        p_scePadVirtualDeviceInsertData = dlsym(hPad, "scePadVirtualDeviceInsertData");
        p_scePadVirtualDeviceDeleteDevice = dlsym(hPad, "scePadVirtualDeviceDeleteDevice");
        p_scePadOpen = dlsym(hPad, "scePadOpen");
        p_scePadClose = dlsym(hPad, "scePadClose");
        p_scePadReadState = dlsym(hPad, "scePadReadState");
        p_scePadGetHandle = dlsym(hPad, "scePadGetHandle");
        p_scePadVirtualDeviceGetRemoteSetting = dlsym(hPad, "scePadVirtualDeviceGetRemoteSetting");
    }
    if (hUser) {
        p_sceUserServiceInitialize = dlsym(hUser, "sceUserServiceInitialize");
        p_sceUserServiceGetForegroundUser = dlsym(hUser, "sceUserServiceGetForegroundUser");
        p_sceUserServiceGetInitialUser = dlsym(hUser, "sceUserServiceGetInitialUser");
        p_sceUserServiceGetLoginUserIdList = dlsym(hUser, "sceUserServiceGetLoginUserIdList");
    }
    if (hSys) {
        p_sceSystemServiceLaunchWebBrowser = dlsym(hSys, "sceSystemServiceLaunchWebBrowser");
    }
    if (hApp) {
        p_sceAppInstUtilInitialize = dlsym(hApp, "sceAppInstUtilInitialize");
        p_sceAppInstUtilTerminate = dlsym(hApp, "sceAppInstUtilTerminate");
        p_sceAppInstUtilAppInstallTitleDir = dlsym(hApp, "sceAppInstUtilAppInstallTitleDir");
        p_sceAppInstUtilAppUnInstall = dlsym(hApp, "sceAppInstUtilAppUnInstall");
    }
}

#include "hci_usb.h"
#include "host.h"
#include "lock.h"
#include "log.h"
#include "netinfo.h"
#include "ps5_power.h"
#include "ps5_ui.h"
#include "ps5_apps.h"
#include "ps5_sysinfo.h"
#include "ps5_vpad.h"
#include "util.h"
#include "version.h"
#include "vib.h"
#include "web.h"


#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define STATE_DIR    "/data/anypad"
#define LOG_PATH     STATE_DIR "/anypad.log"
#define DB_PATH      STATE_DIR "/pads.db"
#define LOCK_PATH    STATE_DIR "/anypad.lock"
#define CONFIG_PATH  STATE_DIR "/config.ini"
#define PAIR_FLAG    STATE_DIR "/pair"
#define STOP_FLAG    STATE_DIR "/stop"
#define NO_ICON_FLAG STATE_DIR "/no_icon"          /* do not put AnyPad in the media row */
#define RM_ICON_FLAG STATE_DIR "/remove_icon"      /* take it out, once */
#define PAIR_SECONDS 60

#define OPEN_TRIES      5       /* opening Bluetooth: 5 tries, 3 s apart */
#define RAISED_TRIES    2       /* ... the first two with raised credentials */

/* Findable in the binary: strings AnyPad-PS5-*.elf | grep anypad-version */
static const char g_version_tag[] __attribute__((used)) = "anypad-version " ANYPAD_VERSION;

static volatile sig_atomic_t g_stop;
static volatile int g_web_stop;         /* the menu's stop button */
static volatile int g_retry;            /* the menu's retry button */
static volatile int g_bt_state = WEB_BT_TRYING;
static char g_bt_reason[200];

host_t *g_host;                  /* NULL until Bluetooth is up */
static web_t *g_web;
static int g_vpad_ok;                   /* virtual pads are possible */
static int g_bt_attempt;                /* Bluetooth tries made in this round */
static long g_bt_next;                  /* when the next one is due */
static int g_bt_plain_creds;            /* the chip answered only without raised credentials */

/* Microseconds on the monotonic clock, for measuring the loop. */
static long now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000000L + t.tv_nsec / 1000;
}

/* Where the loop's time goes. A controller's frames are only read in
 * host_poll(), so a loop that cannot come round often enough is missing input;
 * this says which part is spending the time. */
static struct {
    long host, pad, web, vib;
    long worst;
    unsigned loops;
    long t0;
} g_prof;

static void prof_tick(long us)
{
    if (!g_prof.t0) g_prof.t0 = us;
    if (us - g_prof.t0 < 5000000) return;
    {
        int h0, h1;
        unsigned other = host_take_other_acl(&h0, &h1);

        log_line("loop: %u round(s) in %ld ms (worst gap %ld ms) - host %ld, pads "
                 "%ld, web %ld, vib %ld ms; console links %u pkt (%#x, %#x)",
                 g_prof.loops, (us - g_prof.t0) / 1000, g_prof.worst / 1000,
                 g_prof.host / 1000, g_prof.pad / 1000, g_prof.web / 1000,
                 g_prof.vib / 1000, other, h0, h1);
    }
    memset(&g_prof, 0, sizeof g_prof);
    g_prof.t0 = us;
}

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* ---- virtual pads follow the controllers ---------------------------------- */

static int g_vpad_created[HOST_MAX_PADS] = {0};
static long g_connect_at[HOST_MAX_PADS];
static int g_first_input_logged[HOST_MAX_PADS];


/* When the virtual pad is created decides when the console asks "which user is
 * this controller for?".
 *
 *   connect - as soon as the link is up. Right for a controller that is simply
 *             switched back on: it is usable at once.
 *   input   - on its first input report. Right for a controller in pairing
 *             mode: it stays unusable, still flashing, until the pad itself
 *             finishes, and that is also when it starts sending.
 *   auto    - `input` always. A virtual pad that exists while its controller is
 *             still unusable freezes the console: an unassigned virtual device
 *             opens the account dialog, and nothing can be operated until it is
 *             assigned, which the controller is in no state to do. Waiting for
 *             the pad's own first report is what keeps that from happening.
 *
 * /data/anypad/vpad_when holds connect, input or auto (the default). */
static int vpad_when(int pairing_adv, char *why, size_t size)
{
    static const char path[] = "/data/anypad/vpad_when";
    char line[16] = "";
    FILE *f = fopen(path, "r");

    if (f) {
        if (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = '\0';
        }
        fclose(f);
    }
    if (strcmp(line, "connect") == 0) {
        snprintf(why, size, "vpad_when=connect");
        return 1;
    }
    if (strcmp(line, "input") == 0) {
        snprintf(why, size, "vpad_when=input");
        return 0;
    }
    snprintf(why, size, "vpad_when=auto (%s)",
             pairing_adv ? "the pad was advertising for pairing" : "a reconnection");
    return 0;
}

static void create_vpad(int slot)
{
    if (slot < 0 || slot >= HOST_MAX_PADS || g_vpad_created[slot]) return;
    g_vpad_created[slot] = 1;
    if (vpad_add(slot))
        notify("AnyPad PS5: %s ready to play / 准备就绪", "Controller");
}

static void on_connect(void *ud, int slot, const pad_info *info)
{
    char why[64];
    int now;

    (void)ud;
    if (slot < 0 || slot >= HOST_MAX_PADS) return;
    g_connect_at[slot] = now_ms();
    g_first_input_logged[slot] = 0;
    now = vpad_when(info->pairing_adv, why, sizeof why);
    log_line("slot %d: %s connected (%s)%s", slot, info->profile, why,
             now ? ", creating its virtual pad now"
                 : ", waiting for its first input report");
    if (now) create_vpad(slot);
}

static void on_state(void *ud, int slot, const pad_state *st)
{
    static unsigned long reports[HOST_MAX_PADS];
    static long last_log;
    long now = now_ms();

    (void)ud;
    if (slot >= 0 && slot < HOST_MAX_PADS) reports[slot]++;
    if (last_log == 0) last_log = now;
    if (now - last_log >= 5000) {
        int i;

        for (i = 0; i < HOST_MAX_PADS; i++) {
            if (!reports[i]) continue;
            log_line("slot %d: %lu input reports in %ld ms", i, reports[i],
                     now - last_log);
            reports[i] = 0;
        }
        last_log = now;
    }
    if (slot >= 0 && slot < HOST_MAX_PADS && !g_first_input_logged[slot]) {
        g_first_input_logged[slot] = 1;
        log_line("slot %d: first input report %ld ms after the link came up",
                 slot, now_ms() - g_connect_at[slot]);
    }
    create_vpad(slot);
    vpad_update(slot, st);
}

/* The menu's PS button: the same as holding PS on that pad. */
#define PS_HOLD_MS 700
static int web_press_ps(int slot)
{
    return g_vpad_ok && vpad_press_ps(slot, PS_HOLD_MS);
}

static void on_disconnect(void *ud, int slot)
{
    (void)ud;
    g_vpad_created[slot] = 0;
    vpad_remove(slot);
    notify("AnyPad PS5: controller %d disconnected / 手柄 %d 已断开", slot + 1, slot + 1);
}

/* ---- Bluetooth, one try at a time ------------------------------------------ */

/* The host calls this whenever it waits for the chip, so the menu answers
 * even while a Bluetooth try is in progress (it used to freeze for ~5 s each
 * time, and the browser's pile-up of connections got "busy"). */
static void on_idle(void *ud)
{
    (void)ud;
    web_poll(g_web);
}

static void bt_begin(void)
{
    g_bt_attempt = 0;
    g_bt_next = 0;
    g_bt_reason[0] = '\0';
    g_bt_state = WEB_BT_TRYING;
    if (g_vpad_ok) vpad_creds_raise();
}

/* One try. The controller may answer only to a process that does not carry
 * raised credentials (not known), so the first
 * tries are made as they are and the rest with the original ones. Which
 * worked is logged. Virtual pads raise them again when they need to. */
static void bt_try(long now)
{
    host_events ev = { on_connect, on_state, on_disconnect, NULL, on_idle };
    hci_t hci;
    int attempt = ++g_bt_attempt;

    if (attempt == RAISED_TRIES + 1 && g_vpad_ok) {
        log_line("Bluetooth silent with raised credentials; trying with the original ones");
        if (vpad_creds_restore()) g_bt_plain_creds = 1;
    }
    if (hci_usb_open(&hci)) {
        g_host = host_open(hci, DB_PATH, &ev);
        if (g_host) {
            g_bt_state = WEB_BT_OK;
            log_line("Bluetooth ready after %d tr%s%s", attempt, attempt == 1 ? "y" : "ies",
                     g_bt_plain_creds ? ", answering only with the original credentials" : "");
            notify("AnyPad PS5: Bluetooth ready / 蓝牙就绪 (%d paired / 已配对)", host_paired_count(g_host));
            
            // === 新增：开机自动开启 5 分钟扫描 ===
            host_pair(g_host, 300);
            // =================================
            
            return;
        }
        hci.ops->close(hci.ctx);
    }
    log_line("Bluetooth not ready (try %d of %d)", attempt, OPEN_TRIES);
    if (attempt >= OPEN_TRIES) {
        g_bt_state = WEB_BT_FAILED;
        snprintf(g_bt_reason, sizeof g_bt_reason,
                 "El chip Bluetooth no responde (%d intentos, con y sin credenciales elevadas). "
                 "Detalle en el log, lineas 'diag'.", attempt);
        log_line("Bluetooth unavailable: %s", g_bt_reason);
        notify("AnyPad PS5: Bluetooth not responding / 蓝牙无响应.\nOpen menu for details / 打开菜单查看详情");
        return;
    }
    g_bt_next = now + 3000;
}

static void bt_lost(const char *why)
{
    log_line("Bluetooth lost: %s", why);
    host_close(g_host);                 /* drops every pad and its virtual pad */
    g_host = NULL;
    g_bt_state = WEB_BT_FAILED;
    snprintf(g_bt_reason, sizeof g_bt_reason, "Se perdio el Bluetooth (%s). Pulsa Reintentar.", why);
    notify("AnyPad PS5: cannot create virtual pad / 无法创建虚拟手柄.\nCheck menu or log / 请查看菜单或日志");
}

/* ---- flags ---------------------------------------------------------------- */

static void check_flags(long now)
{
    static long last_second;

    if (now / 1000 == last_second) return;
    last_second = now / 1000;
    if (access(STOP_FLAG, F_OK) == 0) {
        unlink(STOP_FLAG);
        g_stop = 1;
    }
    if (g_host && access(PAIR_FLAG, F_OK) == 0) {
        unlink(PAIR_FLAG);
        host_pair_user(g_host, PAIR_SECONDS);
        notify("AnyPad PS5: pairing for %d s / 配对中 %d 秒.\nPut controller in pairing mode / 请手柄进入配对模式", PAIR_SECONDS, PAIR_SECONDS);
    }
}

int main(void)
{
    web_cfg wc;
    char ip[16], url[64];
    const char *why = "stop requested";
    long last_power = 0;

    mkdir(STATE_DIR, 0755);
    log_open(LOG_PATH);

    log_line("AnyPad PS5 %s", ANYPAD_VERSION);
    (void)g_version_tag;

    if (!lock_take(LOCK_PATH)) {
        log_line("another instance is running");
        notify("AnyPad PS5: already running / 已经在运行");
        log_close();
        return 1;
    }
    unlink(STOP_FLAG);
    syscall(SYS_thr_set_name, -1, "anypad");
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);

    memset(&wc, 0, sizeof wc);
    wc.host = &g_host;
    wc.stop = &g_web_stop;
    wc.retry = &g_retry;
    wc.bt_state = &g_bt_state;
    wc.bt_reason = g_bt_reason;
    wc.log_path = LOG_PATH;
    wc.version = ANYPAD_VERSION;
    wc.press_ps = web_press_ps;
    
    g_web = web_start(&wc, WEB_PORT);

    local_ip(ip);
    snprintf(url, sizeof url, "http://%s:%d/", ip, WEB_PORT);
    if (g_web)
        notify("AnyPad PS5 %s\nMenu / 菜单: %s\n(Or Media > AnyPad / 或在媒体中打开)\nKeep DualSense on main user / 保持主手柄在主账户", ANYPAD_VERSION, url);
    else
       notify("AnyPad PS5 %s\nFailed to open web menu / 无法打开网页菜单 (port %d busy? / 端口 %d 被占用?)", ANYPAD_VERSION, WEB_PORT, WEB_PORT);

    sysinfo_log();
    vib_init();
  
    if (access(RM_ICON_FLAG, F_OK) == 0) {
        apps_remove_launcher();
        unlink(RM_ICON_FLAG);
    } else if (access(NO_ICON_FLAG, F_OK) != 0) {
        apps_install_launcher();
    }
    g_vpad_ok = vpad_init();
  
    if (!g_vpad_ok) {
        g_bt_state = WEB_BT_FAILED;
        snprintf(g_bt_reason, sizeof g_bt_reason,
                 "No se pueden crear mandos virtuales en este sistema (ver el log). No se ha tocado el Bluetooth.");
        notify("AnyPad PS5: cannot create virtual pad / 无法创建虚拟手柄.\nCheck menu or log / 请查看菜单或日志");
    } else {
        bt_begin();
    }

    while (!g_stop && !g_web_stop) {
        static long last_loop;
        long now;
        long dem;

        /* The loop has to come round every few milliseconds: a controller's frames
         * are read here and nowhere else, so a stall shows up as missing input. */
        if (last_loop && now_ms() - last_loop > 100)
            log_line("main loop was held up for %ld ms", now_ms() - last_loop);
        last_loop = now_ms();
        {
            static long prev;
            long t = now_us();

            if (prev && t - prev > g_prof.worst) g_prof.worst = t - prev;
            prev = t;
            g_prof.loops++;
            dem = t;
        }

        if (g_host) host_poll(g_host, 4);
        else usleep(4000);
        g_prof.host += now_us() - dem;
        now = now_ms();
        dem = now_us();
        web_poll(g_web);
        g_prof.web += now_us() - dem;
        dem = now_us();
        if (g_vpad_ok) vpad_poll(now);
        g_prof.pad += now_us() - dem;
        dem = now_us();
        vib_poll(now);
        g_prof.vib += now_us() - dem;
        prof_tick(now_us());

        if (now - last_power >= 200) {
            int ps = power_state();
            last_power = now;
            if (ps == POWER_GOING_TO_REST || ps == POWER_IN_REST) {
                why = "rest mode";
                notify("AnyPad PS5: stopped for rest mode / 因待机而停止.\nRun again after wake / 唤醒后请重新运行");
                break;
            }
        }

        if (g_bt_state == WEB_BT_TRYING && now >= g_bt_next) bt_try(now);
        if (g_host && host_transport_lost(g_host)) bt_lost("sin respuesta del chip");
        if (g_retry) {
            g_retry = 0;
            if (g_vpad_ok && g_bt_state == WEB_BT_FAILED) {
                log_line("retrying Bluetooth at the user's request");
                bt_begin();
            } else {
                log_line("retry ignored (virtual pads not available, or not failed)");
            }
        }

        check_flags(now);
    }
    if (g_web_stop) why = "stop from the menu";
    else if (g_stop && strcmp(why, "stop requested") == 0) why = "stop requested (flag or signal)";

    log_line("stopping: %s", why);
    web_stop(g_web);
    host_close(g_host);
    g_host = NULL;
    if (g_vpad_ok) {
        vpad_creds_restore();
    }
    lock_release();
    log_line("stopped");
    log_close();
    notify("AnyPad PS5: stopped / 已停止");
    return 0;
}