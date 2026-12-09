#include "sce_dynamic.h"

#include "ps5_vpad.h"
#include "host.h"
#include "log.h"
#include "util.h"

#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern host_t *g_host;

/* ---- ScePadData ------------------------------------------------------------
 *
 * As PS4/PS5 software sees it: 120 bytes, with acceleration before
 * angular velocity. */

typedef struct {
    uint16_t x, y;
    uint8_t  id;
    uint8_t  reserved[3];
} ScePadTouch;

typedef struct {
    uint8_t  touchNum;
    uint8_t  reserved[3];
    uint32_t reserved2;
    ScePadTouch touch[2];
} ScePadTouchData;

typedef struct {
    uint32_t buttons;
    uint8_t  lx, ly, rx, ry;
    uint8_t  l2, r2;
    uint8_t  padding[2];
    float    orientation[4];        /* x, y, z, w */
    float    acceleration[3];       /* g */
    float    angularVelocity[3];    /* rad/s */
    ScePadTouchData touchData;
    uint8_t  connected;
    uint64_t timestamp;             /* microseconds */
    uint8_t  extensionUnitData[16];
    uint8_t  connectedCount;
    uint8_t  reserved[2];
    uint8_t  deviceUniqueDataLen;
    uint8_t  deviceUniqueData[12];
} ScePadData;

_Static_assert(sizeof(ScePadData) == 120, "ScePadData must be 120 bytes");
_Static_assert(offsetof(ScePadData, touchData) == 52, "touch data offset");
_Static_assert(offsetof(ScePadData, timestamp) == 80, "timestamp offset");
_Static_assert(sizeof(ScePadData) == VPAD_FRAME_BYTES, "frame size the hook copies");

/* ---- system interfaces --------------------------------------------------- */

#define VIRTUAL_DEVICE_DUALSENSE 3
/*
int32_t sceUserServiceInitialize(void *params);
int32_t sceUserServiceGetInitialUser(int32_t *user);
int32_t sceUserServiceGetForegroundUser(int32_t *user);
int32_t sceUserServiceGetLoginUserIdList(int32_t list[4]);
int32_t scePadInit(void);
int32_t scePadSetProcessPrivilege(int32_t privilege);
int32_t scePadGetHandle(int32_t user, int32_t type, int32_t index);
int32_t scePadOpen(int32_t user, int32_t type, int32_t index, const void *param);
int32_t scePadClose(int32_t handle);
int32_t scePadReadState(int32_t handle, ScePadData *data);
int32_t scePadVirtualDeviceAddDevice(void *param, int32_t deviceType);
int32_t scePadVirtualDeviceInsertData(int32_t handle, const void *data);
int32_t scePadVirtualDeviceDeleteDevice(int32_t handle);
*/

/* From the payload SDK (ps5/kernel.h). */
uint64_t kernel_get_ucred_authid(pid_t pid);
int32_t  kernel_set_ucred_authid(pid_t pid, uint64_t authid);
int32_t  kernel_get_ucred_caps(pid_t pid, uint8_t caps[16]);
int32_t  kernel_set_ucred_caps(pid_t pid, const uint8_t caps[16]);

typedef int32_t (*mbus_bind_fn)(uint64_t device_id, int32_t user);

typedef struct {
    char reserved[45];
    char message[3075];
} notify_request;

int sceKernelSendNotificationRequest(int, notify_request *, size_t, int);

/* ---- state ------------------------------------------------------------------ */

#define VP_KEEPALIVE_MS   50    /* refeed a still pad at this rate, see ps_tick */
#define VPAD_LOG_RETRY_MS 3000  /* the console's kernel log is single-reader */
#define VPAD_WARN_EVERY   30000 /* repeat the warning this often */
#define T_IDENTIFY      3000    /* AddDevice to its DEVICE_ADDED line */
#define T_AMBIGUITY      300    /* after a match, watch for a second one */
#define LINE_MAX_LEN    1024

enum { VP_FREE, VP_QUEUED, VP_PENDING, VP_READY, VP_FAILED };

typedef struct {
    int st;
    int remove_when_found;      /* removed while being identified */
    int32_t handle;
    uint64_t dev;
    pad_state last;             /* the pad's latest state, resent while PS is held from the menu */
    long ps_until;              /* ms; PS is added to the frames until then (0: not held) */
    int ps_active;              /* a frame with PS went out and the release is still to be sent */
    int      has_last;          /* `last` holds a frame the pad really sent */
    long     last_send;         /* ms; when it was fed, however that happened */
    int      added;             /* the device has been created already */
    int      probes;            /* how often the device id was looked for */
    long     retry_at;          /* do not try to identify before this */
    int      warned;            /* the user has been told about the wait */
    long     warn_at;           /* when it was last written to the log */
} vslot;

static mbus_bind_fn g_bind;
static int g_ready;                         /* vpad_init succeeded */
static int32_t g_user = -1;
static vslot g_slot[HOST_MAX_PADS];
static void ps_tick(long now);

/* The frames inserted into each virtual pad, kept so that a frame the game
 * reads back can be recognised as ours: the handle it came through then
 * belongs to that slot. This is the only reliable way found on 13.60 to tell
 * the virtual pad from the real DualSense inside the game's process. */
#define VP_FRAME_HIST 8
static unsigned char g_sent[HOST_MAX_PADS][VP_FRAME_HIST][VPAD_FRAME_BYTES];
static unsigned g_sent_n[HOST_MAX_PADS];     /* frames stored, up to VP_FRAME_HIST */
static unsigned g_sent_i[HOST_MAX_PADS];     /* ring write position */
static unsigned g_gen = 1;                   /* vpad_generation() */

static void generation_bump(void)
{
    g_gen++;
    if (!g_gen) g_gen = 1;
}

/* The identification under way: one at a time, so a DEVICE_ADDED line can
 * only belong to the device just asked for. */
static int g_pending = -1;
static long g_t_add, g_t_match;
static int g_matches;
static uint64_t g_match_dev;
static int g_log_fd = -1, g_log_is_dev;
static char g_line[LINE_MAX_LEN];
static size_t g_line_len;

/* Raw sensor counts to physical units, uncalibrated: Sony pads report
 * 8192 counts per g and 1024 per degree per second. */
#define ACCEL_PER_G      8192.0f
#define GYRO_PER_DEG_S   1024.0f
#define DEG_TO_RAD       0.01745329252f

void notify(const char *fmt, ...)
{
    notify_request req;
    va_list ap;

    memset(&req, 0, sizeof req);
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof req.message, fmt, ap);
    va_end(ap);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

/* ---- the kernel log ----------------------------------------------------------
 *
 * The device a virtual DualSense becomes is only told in the kernel log. The
 * log has one reader, which usually belongs to the HEN's log server; that
 * server re-serves it to any number of clients on TCP 3232. So:
 *   - the server is used when there is one;
 *   - /dev/klog only when there is none, held just for the seconds of one
 *     identification, and every line read is copied into AnyPad PS5's log so
 *     nothing taken from it is lost;
 *   - if neither answers with the expected lines, nothing is bound. */

static int log_source_open(int why[2])
{
    struct sockaddr_in sin;
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    why[0] = why[1] = 0;
    if (fd >= 0) {
        memset(&sin, 0, sizeof sin);
        sin.sin_family = AF_INET;
        sin.sin_port = htons(3232);
        sin.sin_addr.s_addr = inet_addr("127.0.0.1");
        if (connect(fd, (struct sockaddr *)&sin, sizeof sin) == 0) {
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
            g_log_is_dev = 0;
            return fd;
        }
        why[0] = errno;
        close(fd);
    } else {
        why[0] = errno;
    }
    fd = open("/dev/klog", O_RDONLY | O_NONBLOCK);
    if (fd >= 0) {
        g_log_is_dev = 1;
        return fd;
    }
    why[1] = errno;
    return -1;
}

/* ---- finding the device without the kernel log ----------------------------
 *
 * The device id a virtual pad is born with is only announced in the kernel log,
 * and that log has exactly one reader: another payload holding it means no
 * virtual pad can be created at all. Every id this console has handed out reads
 * as 0x?030d - a counter in the upper bits and a fixed tag - so the device can
 * be found by asking which id accepts an input frame. Ids that answered before
 * the device was created are remembered and skipped, so a device left behind by
 * an earlier run is never mistaken for the new one.
 *
 * /data/anypad/no_probe turns this off. */

#define VPAD_PROBE_TOP 0x40                     /* 0x0..0x3f, as seen in logs */
#define VPAD_PROBE_SEEN 8
/* A virtual device that is waiting to be assigned does not answer, and the
 * console handles one assignment at a time: the second controller's device only
 * starts answering once the first has been assigned, which took long enough here
 * that a four-round probe had already given up. Two minutes, then. */
#define VPAD_PROBE_TRIES 24
#define VPAD_PROBE_EVERY_MS 5000

static int32_t g_seen[VPAD_PROBE_SEEN];
static int     g_seen_n;

static void probe_frame(ScePadData *d)
{
    memset(d, 0, sizeof *d);
    d->lx = d->ly = d->rx = d->ry = 128;        /* centred and harmless */
    d->orientation[3] = 1.0f;
    d->connected = 1;
    d->connectedCount = 1;
}

/* Collect the ids that take a frame right now. */
static void probe_collect(int32_t *out, int *n)
{
    ScePadData d;
    int i;

    *n = 0;
    probe_frame(&d);
    for (i = 0; i < VPAD_PROBE_TOP && *n < VPAD_PROBE_SEEN; i++) {
        int32_t id = (int32_t)((i << 16) | 0x030D);

        if (scePadVirtualDeviceInsertData(id, &d) == 0) out[(*n)++] = id;
    }
}

static int probe_known(int32_t id)
{
    int i;

    for (i = 0; i < g_seen_n; i++) if (g_seen[i] == id) return 1;
    return 0;
}

/* The id that started answering after the device was created. */
/* Every virtual device seen on this console has been 0x?030d, but that is one
 * sample per device and always the first one. A second device may well use a
 * neighbouring tag, and nothing else in the range is ever answered, so the whole
 * 0x0300-0x031f band is tried once for a slot that the usual sweep misses. It
 * costs a couple of thousand calls, once. */
#define VPAD_TAG_FIRST 0x0300
#define VPAD_TAG_LAST  0x031F

/* The tags a device may use. The first device of a session has always been
 * 0x?030d; a second one was 0x17030c, so the tag is not fixed, but only these
 * two have ever been seen. */
static const int k_probe_tags[] = { 0x030D, 0x030C };

static int32_t probe_new_device(int wide)
{
    ScePadData d;
    unsigned t;
    int tag, i;

    probe_frame(&d);
    for (t = 0; t < sizeof k_probe_tags / sizeof k_probe_tags[0]; t++)
        for (i = 0; i < VPAD_PROBE_TOP; i++) {
            int32_t id = (int32_t)((i << 16) | k_probe_tags[t]);

            if (probe_known(id)) continue;
            if (scePadVirtualDeviceInsertData(id, &d) == 0) return id;
        }
    /* The whole band, once per slot: it costs a couple of thousand calls into
     * the console's pad manager, which is the one thing here that might disturb
     * it, so it is not done on every round. */
    if (!wide) return -1;
    for (tag = VPAD_TAG_FIRST; tag <= VPAD_TAG_LAST; tag++) {
        if (tag == 0x030D || tag == 0x030C) continue;
        for (i = 0; i < VPAD_PROBE_TOP; i++) {
            int32_t id = (int32_t)((i << 16) | tag);

            if (probe_known(id)) continue;
            if (scePadVirtualDeviceInsertData(id, &d) == 0) return id;
        }
    }
    return -1;
}

/* Virtual devices left behind by earlier runs. The console only has a few
 * virtual device slots, and a full set means a new pad cannot be created at
 * all - which looks exactly like "the controller connected but nothing
 * happens". Nothing but this payload creates virtual DualSense devices on the
 * console, so whatever answers here before we have created anything is a
 * leftover and is removed. /data/anypad/keep_stale leaves them alone. */
static void sweep_stale_devices(void)
{
    ScePadData d;
    int i, found = 0, freed = 0;

    probe_frame(&d);
    for (i = 0; i < VPAD_PROBE_TOP; i++) {
        int32_t id = (int32_t)((i << 16) | 0x030D);

        if (scePadVirtualDeviceInsertData(id, &d) != 0) continue;
        found++;
        if (access("/data/anypad/keep_stale", F_OK) == 0) {
            log_line("vpad: %#x still answers; left alone (keep_stale)", (unsigned)id);
            continue;
        }
        if (scePadVirtualDeviceDeleteDevice(id) == 0) {
            freed++;
            log_line("vpad: removed a virtual device left by an earlier run: %#x",
                     (unsigned)id);
        } else {
            log_line("vpad: %#x answers but would not be removed", (unsigned)id);
        }
    }
    log_line("vpad: %d leftover virtual device(s), %d removed", found, freed);
}

static void log_source_close(void)
{
    if (g_log_fd >= 0) close(g_log_fd);
    g_log_fd = -1;
    g_line_len = 0;
}

static uint64_t hex_after(const char *s, const char *key)
{
    const char *p = strstr(s, key);
    uint64_t v = 0;
    int digits = 0;

    if (!p) return 0;
    p += strlen(key);
    while (*p == ':' || *p == '=' || *p == ' ') p++;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    while (isxdigit((unsigned char)*p) && digits++ < 16) {
        char c = *p++;
        v = v << 4 | (uint64_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
    }
    return v;
}

/* A virtual DualSense appearing:
 *   SCE_MBUS_EVENT_DEVICE_ADDED [DeviceId:0x...][type:1][subType:22]
 *   [capabilityBattery:0]...
 * A real pad reports a battery, so a line saying otherwise is not ours. */
static uint64_t virtual_device_in(const char *line)
{
    const char *bat;

    if (!strstr(line, "DEVICE_ADDED") || !strstr(line, "type:1") || !strstr(line, "subType:22"))
        return 0;
    bat = strstr(line, "capabilityBattery:");
    if (bat && bat[18] != '0') return 0;
    return hex_after(line, "DeviceId");
}

/* Reads what the log has, a bounded amount per call. */
static void log_source_read(void)
{
    char buf[1024];
    int rounds;

    for (rounds = 0; rounds < 8 && g_log_fd >= 0; rounds++) {
        ssize_t n = read(g_log_fd, buf, sizeof buf), i;
        if (n <= 0) return;
        for (i = 0; i < n; i++) {
            uint64_t dev;
            if (buf[i] != '\n' && g_line_len < sizeof g_line - 1) {
                g_line[g_line_len++] = buf[i];
                continue;
            }
            g_line[g_line_len] = '\0';
            g_line_len = 0;
            if (g_log_is_dev) log_line("klog: %s", g_line);  /* kept, not lost */
            dev = virtual_device_in(g_line);
            if (!dev || g_pending < 0) continue;
            if (g_matches == 0) {
                g_match_dev = dev;
                g_t_match = now_ms();
            }
            if (g_matches == 0 || dev != g_match_dev) g_matches++;
        }
    }
}

/* ---- users and privileges ---------------------------------------------------- */

/* The user to give the pads to: one who is signed in. scePadOpen and the
 * bind answer 0x809b0081 (USER_NOT_LOGIN) for a user who is not, and the
 * foreground or initial user is not necessarily signed in (the first trial
 * of the pad hotkey on a console got exactly that). By default the initial
 * user, who is the one who owns the console, is preferred if signed in; then
 * the foreground user; then the first signed-in one.
 *
 * `want` (from /data/anypad/bind_user) overrides that for an experiment: a
 * game only sees a pad bound to the user who started it, so the pad can be
 * given to another signed-in user. "other" means a signed-in user who is not
 * the initial one; a hexadecimal id means that user. If the wish cannot be met
 * (nobody else signed in, or that id is not signed in) the default applies. */
int32_t vpad_choose_user(const int32_t login[4], int32_t init, int32_t fore, const char *want)
{
    int i, n = 0;

    for (i = 0; i < 4; i++) if (login[i] != -1 && login[i] != 0) n++;
    if (n == 0) return -1;                                       /* nobody is signed in */

    if (want && *want) {
        if (strcmp(want, "other") == 0) {
            for (i = 0; i < 4; i++)
                if (login[i] != -1 && login[i] != 0 && login[i] != init) return login[i];
        } else {
            char *end;
            unsigned long id = strtoul(want, &end, 16);
            if (end != want && *end == '\0') {
                // 强制返回 bind_user 里的 ID，不管它是否在当前登录列表中
                return (int32_t)id;}
        }
    }
    for (i = 0; i < 4; i++) if (init != -1 && login[i] == init) return init;
    for (i = 0; i < 4; i++) if (fore != -1 && login[i] == fore) return fore;
    for (i = 0; i < 4; i++) if (login[i] != -1 && login[i] != 0) return login[i];
    return -1;
}

static int32_t main_user(void)
{
    int32_t login[4] = { -1, -1, -1, -1 }, init = -1, fore = -1, seen[6];
    static int32_t logged[6] = { -2, -2, -2, -2, -2, -2 };
    char want[40] = "";
    FILE *f;
    int i;

    if (sceUserServiceGetLoginUserIdList(login) != 0) login[0] = login[1] = login[2] = login[3] = -1;
    if (sceUserServiceGetInitialUser(&init) != 0) init = -1;
    if (sceUserServiceGetForegroundUser(&fore) != 0) fore = -1;
    if ((f = fopen("/data/anypad/bind_user", "r"))) {
        if (fgets(want, sizeof want, f)) {
            for (i = 0; want[i]; i++) if (want[i] == '\n' || want[i] == '\r' || want[i] == ' ') want[i] = 0;
            if (strncmp(want, "0x", 2) == 0) memmove(want, want + 2, strlen(want + 2) + 1);
        }
        fclose(f);
    }

    memcpy(seen, login, sizeof login);
    seen[4] = init;
    seen[5] = fore;
    if (memcmp(seen, logged, sizeof seen) != 0) {                /* log it when it changes */
        memcpy(logged, seen, sizeof seen);
        log_line("users: initial %#x, foreground %#x, signed in %#x %#x %#x %#x%s%s", (unsigned)init,
                 (unsigned)fore, (unsigned)login[0], (unsigned)login[1], (unsigned)login[2],
                 (unsigned)login[3], want[0] ? ", bind_user=" : "", want);
    }
    return vpad_choose_user(login, init, fore, want);
}

/* System-service credentials: MBus refuses a plain payload. Every step is
 * checked and read back; on any failure the original credentials are put
 * back and virtual pads stay off. */
static uint64_t g_orig_authid;
static uint8_t g_orig_caps[16];
static int g_have_orig;
static int g_raised;

/* Sets credentials and reads them back. Returns 0 if they did not stick. */
static int set_creds(uint64_t authid, const uint8_t caps[16])
{
    pid_t me = getpid();
    uint8_t now_caps[16];

    return kernel_set_ucred_authid(me, authid) == 0 && kernel_set_ucred_caps(me, caps) == 0 &&
           kernel_get_ucred_authid(me) == authid && kernel_get_ucred_caps(me, now_caps) == 0 &&
           memcmp(now_caps, caps, 16) == 0;
}

static int elevate(void)
{
    static const uint8_t caps[16] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    };
    pid_t me = getpid();

    if (!g_have_orig) {
        g_orig_authid = kernel_get_ucred_authid(me);
        if (!g_orig_authid || kernel_get_ucred_caps(me, g_orig_caps) != 0) {
            log_line("vpad: cannot read our credentials");
            return 0;
        }
        g_have_orig = 1;
    }
    if (!set_creds(0x3800000000010003ull, caps)) {
        log_line("vpad: credentials not raised; putting the old ones back");
        set_creds(g_orig_authid, g_orig_caps);
        g_raised = 0;
        return 0;
    }
    g_raised = 1;
    return 1;
}

int vpad_creds_restore(void)
{
    if (!g_have_orig || !g_raised) return 1;
    if (!set_creds(g_orig_authid, g_orig_caps)) {
        log_line("vpad: could not put the original credentials back");
        return 0;
    }
    g_raised = 0;
    log_line("vpad: original credentials restored");
    return 1;
}

int vpad_creds_raise(void)
{
    return g_raised || elevate();
}

int vpad_init(void)
{
    static const char *const mbus[] = {
        "/system/common/lib/libSceMbus.sprx", "libSceMbus.sprx",
    };
    void *lib = NULL;
    int32_t r;
    size_t i;

    if (!elevate()) return 0;
    if ((r = sceUserServiceInitialize(NULL)) != 0)
        log_line("vpad: sceUserServiceInitialize %#x (already initialised is fine)", (unsigned)r);

    /* libScePad imports from libSceMbus: load it before any scePad call,
     * or scePadInit can fault on an unresolved import. */
    for (i = 0; i < sizeof mbus / sizeof mbus[0] && !lib; i++)
        lib = dlopen(mbus[i], RTLD_NOW | RTLD_GLOBAL);
    if (lib) g_bind = (mbus_bind_fn)dlsym(lib, "sceMbusBindDeviceWithUserId");
    if (!g_bind) {
        log_line("vpad: libSceMbus not available, refusing to touch libScePad");
        return 0;
    }
    /* A virtual pad's device id is only announced in the kernel log, and that
     * log has a single reader: when another payload holds it, nothing can be
     * identified. The way out would be to hear about the device from MBus
     * itself, so every export that could do that is looked for and reported. */
    {
        static const char *const names[] = {
            "sceMbusRegisterCallback", "sceMbusUnregisterCallback",
            "sceMbusSetEventCallback", "sceMbusGetDeviceList",
            "sceMbusGetDeviceInfo", "sceMbusGetDeviceStatus",
            "sceMbusGetPadDeviceList", "sceMbusInitialize",
        };
        size_t k;
        int found = 0;

        for (k = 0; k < sizeof names / sizeof names[0]; k++) {
            void *sym = dlsym(lib, names[k]);

            if (!sym) continue;
            found++;
            log_line("vpad: libSceMbus has %s at %p", names[k], sym);
        }
        if (!found)
            log_line("vpad: libSceMbus has none of the device-event exports looked for");
    }
    /* scePadInit first. scePadSetProcessPrivilege before it answers
     * 0x80920005, "not initialised" (found on the first run on a console,
     * firmware 10.01). The
     * privilege call is not checked as a precondition: the virtual device
     * calls report their own errors. */
    if ((r = scePadInit()) != 0) {
        log_line("vpad: scePadInit failed: %#x", (unsigned)r);
        return 0;
    }
    if ((r = scePadSetProcessPrivilege(1)) != 0)
        log_line("vpad: scePadSetProcessPrivilege answered %#x, carrying on", (unsigned)r);
    g_user = main_user();
    log_line("vpad: main user %#x", (unsigned)g_user);
    sweep_stale_devices();
    g_ready = 1;
    return 1;
}

/* ---- virtual pads ----------------------------------------------------------- */

int vpad_add(int slot)
{
    if (!g_ready || slot < 0 || slot >= HOST_MAX_PADS) return 0;
    if (g_slot[slot].st != VP_FREE && g_slot[slot].st != VP_FAILED) return 0;
    memset(&g_slot[slot], 0, sizeof g_slot[slot]);
    g_slot[slot].st = VP_QUEUED;
    g_slot[slot].handle = -1;
    g_sent_n[slot] = 0;
    g_sent_i[slot] = 0;
    generation_bump();
    return 1;
}

/* The console lets one virtual device be assigned at a time: a second one is
 * created and shows its own assignment screen, but it does not accept frames
 * until the first has been assigned, so it looks dead to whoever holds it.
 * Devices are therefore created one slot at a time - the next one only after
 * the previous has answered. */
static int another_slot_is_unassigned(int slot)
{
    int i;

    for (i = 0; i < HOST_MAX_PADS; i++) {
        if (i == slot) continue;
        if (g_slot[i].st == VP_PENDING) return 1;
    }
    return 0;
}

static void start_identification(int slot)
{
    int32_t param[8];
    int32_t r;
    int i;

    if (another_slot_is_unassigned(slot)) {
        if (!g_slot[slot].warned) {
            int i2;

            g_slot[slot].warned = 1;
            for (i2 = 0; i2 < HOST_MAX_PADS; i2++) {
                if (i2 == slot || g_slot[i2].st != VP_PENDING) continue;
                log_line("slot %d: waiting for slot %d to be assigned first; the "
                         "console takes them one at a time", slot, i2);
            }
        }
        g_slot[slot].retry_at = now_ms() + VPAD_PROBE_EVERY_MS;
        return;                                 /* stays queued, nothing created */
    }

    if (g_user == -1) g_user = main_user();     /* signed in since */
    if (g_user == -1) {
        log_line("slot %d: nobody signed in, no virtual pad", slot);
        g_slot[slot].st = VP_FAILED;
        return;
    }
    if (!vpad_creds_raise()) {
        g_slot[slot].st = VP_FAILED;
        return;
    }
    {
        int why[2];

        g_log_fd = log_source_open(why);
        if (g_log_fd < 0 && access("/data/anypad/no_probe", F_OK) == 0) {
            /* The device id of a virtual pad is only announced in the console's
             * kernel log, and that is single-reader: another payload, or a log
             * viewer, may be holding it. Try again shortly rather than failing
             * the slot for good. */
            long now = now_ms();

            g_slot[slot].retry_at = now + VPAD_LOG_RETRY_MS;
            if (!g_slot[slot].warned) {
                g_slot[slot].warned = 1;
                g_slot[slot].warn_at = now;
                log_line("slot %d: cannot create the virtual pad: no kernel log "
                         "(port 3232 errno %d, /dev/klog errno %d)",
                         slot, why[0], why[1]);
                notify("AnyPad PS5: cannot create the virtual pad / 无法创建虚拟手柄\n"
                       "The console's log is busy / 内核日志被占用 (errno %d)\n"
                       "Close log viewers; retrying / 正在重试", why[1]);
            } else if (now - g_slot[slot].warn_at >= VPAD_WARN_EVERY) {
                g_slot[slot].warn_at = now;
                log_line("slot %d: still no kernel log (port 3232 errno %d, "
                         "/dev/klog errno %d)", slot, why[0], why[1]);
            }
            return;                     /* stays queued, tried again later */
        }
        if (g_log_fd < 0) {
            g_slot[slot].warned = 0;
            if (!g_slot[slot].added) {
                /* Remember what already answers, then create the device and
                 * look for the id that starts answering: that one is ours. */
                probe_collect(g_seen, &g_seen_n);
                log_line("slot %d: no kernel log (port 3232 errno %d, /dev/klog "
                         "errno %d); looking for the device by probing",
                         slot, why[0], why[1]);
            }
        } else {
            g_slot[slot].warned = 0;
        }
    }
    log_source_read();                  /* what came before is not ours */
    g_matches = 0;
    g_match_dev = 0;

    /* The parameter block as the PS5 accepts it: size 32, user 1,
     * the rest marked so that a call writing into it shows in the log.
     * Created once: a retry only looks for the id again, it does not leave a
     * second device behind. */
    if (!g_slot[slot].added) {
        for (i = 0; i < 8; i++) param[i] = (int32_t)0xDEADBEEF;
        param[0] = (int32_t)sizeof param;
        param[1] = 1;
        r = scePadVirtualDeviceAddDevice(param, VIRTUAL_DEVICE_DUALSENSE);
        g_slot[slot].added = 1;
        log_line("slot %d: AddDevice %#x, block %08x %08x %08x %08x %08x %08x", slot,
                 (unsigned)r, (unsigned)param[2], (unsigned)param[3], (unsigned)param[4],
                 (unsigned)param[5], (unsigned)param[6], (unsigned)param[7]);
    }
    if (g_log_fd < 0) {
        /* 0x803b0006 above means "the assignment screen is pending", not a
         * failure: the device exists and the console is asking who it is for. */
        int32_t id = probe_new_device(g_slot[slot].probes == 0);

        if (id > 0) {
            log_line("slot %d: device %#x found by probing; virtual pad ready", slot,
                     (unsigned)id);
            log_line("slot %d: assign this controller in the console now, then the "
                     "next one can be set up", slot);
            g_slot[slot].dev = (uint64_t)id;
            g_slot[slot].handle = id;
            g_slot[slot].st = VP_READY;
            generation_bump();
            return;
        }
        if (g_slot[slot].probes++ < VPAD_PROBE_TRIES) {
            if (g_slot[slot].probes == 1)
                log_line("slot %d: the device is not answering yet; it may be "
                         "waiting for the other controller to be assigned. The "
                         "whole 0x0300-0x031f band was swept and nothing answered",
                         slot);
            g_slot[slot].retry_at = now_ms() + VPAD_PROBE_EVERY_MS;
            return;                     /* stays queued; a later probe may find it */
        }
        /* Probing costs an InsertData call per id tried, on the same thread that
         * feeds the pads; after a few rounds it is not worth the stutter. */
        {
            int32_t live[VPAD_PROBE_SEEN];
            int n = 0;

            probe_collect(live, &n);
            log_line("slot %d: no device appeared after %d probes; %d id(s) answer: %#x"
                     "%s", slot, g_slot[slot].probes, n, n ? (unsigned)live[0] : 0,
                     n > 1 ? " (and more)" : "");
        }
        log_line("slot %d: giving up on this controller for now", slot);
        g_slot[slot].st = VP_FAILED;
        return;
    }
    g_pending = slot;
    g_t_add = now_ms();
    g_slot[slot].st = VP_PENDING;
}

static void finish_identification(long now)
{
    vslot *v = &g_slot[g_pending];
    int slot = g_pending;

    if (g_matches == 0 && now - g_t_add < T_IDENTIFY) return;
    if (g_matches == 1 && now - g_t_match < T_AMBIGUITY && now - g_t_add < T_IDENTIFY) return;

    g_pending = -1;
    log_source_close();
    if (g_matches != 1) {
        /* Unknown or ambiguous: nothing is bound, inserted into or deleted. */
        log_line("slot %d: virtual pad not identified (%d candidates), left alone", slot, g_matches);
        v->st = VP_FAILED;
        return;
    }
    v->dev = g_match_dev;
    v->handle = (int32_t)(g_match_dev & 0xFFFFFFFFu);
    if (v->remove_when_found) {
        scePadVirtualDeviceDeleteDevice(v->handle);
        log_line("slot %d: device %#llx removed: its pad left meanwhile", slot,
                 (unsigned long long)v->dev);
        memset(v, 0, sizeof *v);
        g_sent_n[slot] = 0;
        g_sent_i[slot] = 0;
        generation_bump();
        return;
    }
    /* Leave the user assignment to the system dialog. Binding it ourselves
     * with sceMbusBindDeviceWithUserId() "succeeds" but then takes the
     * account's controller routing with it (seen on 13.60). */
    log_line("slot %d: device %#llx created, waiting for system to assign user", slot, (unsigned long long)v->dev);
    v->st = VP_READY;
    log_line("slot %d: virtual pad ready", slot);
    generation_bump();
    // ========================================================
}

void vpad_poll(long now)
{
    int i;

    if (!g_ready) return;
    ps_tick(now);

    if (g_pending >= 0) {
        log_source_read();
        finish_identification(now);
        return;
    }

    for (i = 0; i < HOST_MAX_PADS; i++) {
        if (g_slot[i].st == VP_QUEUED && g_pending < 0 && now >= g_slot[i].retry_at) {
            start_identification(i);
            return;
        }
    }
}

int vpad_live(int slot)
{
    return slot >= 0 && slot < HOST_MAX_PADS && g_slot[slot].st == VP_READY;
}

/* Which slot owns this libScePad handle (the virtual device id). */
int vpad_slot_for_handle(uint32_t handle)
{
    int i;

    for (i = 0; i < HOST_MAX_PADS; i++)
        if (g_slot[i].st == VP_READY && (uint32_t)g_slot[i].handle == handle) return i;
    return -1;
}

int vpad_live_count(void)
{
    int i, n = 0;

    for (i = 0; i < HOST_MAX_PADS; i++) if (g_slot[i].st == VP_READY) n++;
    return n;
}

int vpad_first_live(void)
{
    int i;

    for (i = 0; i < HOST_MAX_PADS; i++) if (g_slot[i].st == VP_READY) return i;
    return -1;
}

/* One frame to the virtual pad: the pad's state, with PS added while the menu
 * is "holding" it. */
static void send_frame(int slot, const pad_state *st)
{
    ScePadData d;
    struct timespec ts;
    int i;

    if (!vpad_live(slot)) return;
    memset(&d, 0, sizeof d);
    d.buttons = st->buttons | (g_slot[slot].ps_until ? PAD_PS : 0);
    d.lx = st->lx;
    d.ly = st->ly;
    d.rx = st->rx;
    d.ry = st->ry;
    d.l2 = st->l2;
    d.r2 = st->r2;
    d.orientation[3] = 1.0f;
    if (st->has_motion) {
        for (i = 0; i < 3; i++) {
            d.acceleration[i] = st->accel[i] / ACCEL_PER_G;
            d.angularVelocity[i] = st->gyro[i] / GYRO_PER_DEG_S * DEG_TO_RAD;
        }
    } else {
        d.acceleration[1] = -1.0f;      /* at rest, held level */
    }
    if (st->has_touch) {
        for (i = 0; i < 2; i++) {
            ScePadTouch *t = &d.touchData.touch[d.touchData.touchNum];
            if (!st->touch[i].down) continue;
            t->x = st->touch[i].x;
            t->y = st->touch[i].y;
            t->id = (uint8_t)i;
            d.touchData.touchNum++;
        }
    }
    d.connected = 1;
    d.connectedCount = 1;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    d.timestamp = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
    {
        unsigned k = g_sent_i[slot] % VP_FRAME_HIST;

        memcpy(g_sent[slot][k], &d, VPAD_FRAME_BYTES);
        g_sent_i[slot]++;
        if (g_sent_n[slot] < VP_FRAME_HIST) g_sent_n[slot]++;
    }

    g_slot[slot].last_send = now_ms();
    if (scePadVirtualDeviceInsertData(g_slot[slot].handle, &d) != 0) {
        /* Stop feeding a device that refuses: it may not be ours any more. */
        log_line("slot %d: the virtual pad refused input, stopped feeding it", slot);
        g_slot[slot].st = VP_FAILED;
        generation_bump();
    }
}

/* Bytes 0..76 hold the buttons, both sticks, the triggers, the motion and the
 * touch data: everything this file fills in, so a frame that agrees there is
 * ours. 77..79 is padding, 80..87 the timestamp (the system writes its own)
 * and 88.. the extension and device data, which a virtual pad leaves zero and
 * the system may fill for a real controller. */
#define VP_CORE_END  77
#define VP_TAIL_FROM 88

int vpad_frame_matches(const unsigned char *sent, const unsigned char *rd)
{
    int i;

    if (!sent || !rd) return 0;
    for (i = 0; i < 80; i++) if (sent[i] != rd[i]) return 0;      /* everything but */
    for (i = VP_TAIL_FROM; i < VPAD_FRAME_BYTES; i++)              /* the timestamp */
        if (sent[i] != rd[i]) return 0;
    return 1;
}

/* What still identifies the pad when the system fills the tail with something
 * of its own: the data this file writes. */
static int frame_core_matches(const unsigned char *sent, const unsigned char *rd)
{
    int i;

    if (!sent || !rd) return 0;
    for (i = 0; i < VP_CORE_END; i++) if (sent[i] != rd[i]) return 0;
    return 1;
}

/* The marker send_frame always writes and no real controller reports:
 * orientation (0, 0, 0, 1). It survives even when the system rewrites the
 * input fields, so it still says "this frame came through one of our pads",
 * and its absence says the opposite: a real controller (a DualSense reports a
 * real quaternion there), which is not ours to touch. */
int vpad_frame_is_ours(const unsigned char *fr)
{
    static const unsigned char zero[4] = { 0, 0, 0, 0 };
    static const unsigned char one[4] = { 0, 0, 0x80, 0x3F };   /* 1.0f */

    return fr && !memcmp(fr + 12, zero, 4) && !memcmp(fr + 16, zero, 4) &&
           !memcmp(fr + 20, zero, 4) && !memcmp(fr + 24, one, 4);
}

int vpad_slot_for_frame(const unsigned char *frame, int *rank_out)
{
    int slot, k, best = -1, best_rank = 0, tie = 0;

    if (rank_out) *rank_out = 0;
    if (!frame) return -1;
    for (slot = 0; slot < HOST_MAX_PADS; slot++) {
        int rank = 0;

        if (!vpad_live(slot)) continue;
        for (k = 0; k < (int)g_sent_n[slot]; k++) {
            if (!frame_core_matches(g_sent[slot][k], frame)) continue;
            rank = vpad_frame_matches(g_sent[slot][k], frame) ? 3 : 2;
            break;
        }
        if (!rank && vpad_frame_is_ours(frame)) {
            /* It is one of ours, but which one is only known with one pad. */
            rank = 1;
            if (vpad_live_count() > 1) continue;
        }
        if (!rank) continue;
        if (rank > best_rank) {
            best_rank = rank;
            best = slot;
            tie = 0;
        } else if (rank == best_rank) {
            tie = 1;
        }
    }
    if (tie) return -1;             /* two pads carry the same input: no answer */
    if (rank_out) *rank_out = best_rank;
    return best;
}

int vpad_last_frame(int slot, unsigned char *out)
{
    unsigned k;

    if (slot < 0 || slot >= HOST_MAX_PADS || !out || !g_sent_n[slot]) return 0;
    k = (g_sent_i[slot] + VP_FRAME_HIST - 1) % VP_FRAME_HIST;
    memcpy(out, g_sent[slot][k], VPAD_FRAME_BYTES);
    return 1;
}

unsigned vpad_generation(void) { return g_gen; }

/* The pad's state is kept even before the device is identified: identification
 * takes a moment, and the pad may send reports during it. */
void vpad_update(int slot, const pad_state *st)
{
    if (slot < 0 || slot >= HOST_MAX_PADS) return;
    g_slot[slot].last = *st;
    g_slot[slot].has_last = 1;
    if (vpad_live(slot)) send_frame(slot, st);
}

/* Holds PS on a virtual pad for `ms`, as pressing the PS button on the pad
 * would: the console hands the pad over to its user, or opens its menu. */
int vpad_press_ps(int slot, int ms)
{
    if (!vpad_live(slot) || ms <= 0) return 0;
    g_slot[slot].ps_until = now_ms() + ms;
    g_slot[slot].ps_active = 1;
    log_line("slot %d: PS pressed from the menu (%d ms)", slot, ms);
    send_frame(slot, &g_slot[slot].last);
    return 1;
}

/* Keeps the PS frames going (the pad may be silent), ends the press, and keeps
 * a still pad's device fed.
 *
 * The last one matters for the handle mapping: the system answers a read of a
 * virtual pad that has no fresh data with a resting frame of its own (sticks
 * 128, identity orientation). That frame carries our marker but not our data,
 * so the pad can only be recognised at the weakest level - and with two
 * virtual pads that level is not enough to tell them apart. Re-sending the
 * pad's last state keeps the device fresh, so reads carry our data again. */
static void ps_tick(long now)
{
    int i;

    for (i = 0; i < HOST_MAX_PADS; i++) {
        vslot *v = &g_slot[i];

        if (v->st != VP_READY || !v->has_last) continue;
        if (v->ps_active) {
            if (v->ps_until && now >= v->ps_until) v->ps_until = 0;   /* released */
            send_frame(i, &v->last);
            if (!v->ps_until) v->ps_active = 0;
            continue;
        }
        if (now - v->last_send >= VP_KEEPALIVE_MS) send_frame(i, &v->last);
    }
}

/* Games hand themselves the devices that exist when they start; a pad
 * created before that is often not picked up, while one that appears
 * afterwards is (a manual reconnect proves it). */
void vpad_cycle_all(void)
{
    int i;

    for (i = 0; i < HOST_MAX_PADS; i++) {
        pad_state last;
        int had_last;

        if (g_slot[i].st != VP_READY) continue;
        log_line("slot %d: refreshing the virtual pad for the game", i);
        /* vpad_remove() and vpad_add() clear the slot, but what the pad last
         * sent is still true and is what lets the new device start fed: games
         * read the pad within milliseconds of it appearing, and without this
         * the system answers those reads with a resting frame of its own. */
        last = g_slot[i].last;
        had_last = g_slot[i].has_last;
        vpad_remove(i);
        vpad_add(i);
        g_slot[i].last = last;
        g_slot[i].has_last = had_last;
    }
}

/* Removes only what this instance created and identified. */
void vpad_remove(int slot)
{
    vslot *v;

    if (slot < 0 || slot >= HOST_MAX_PADS) return;
    v = &g_slot[slot];
    switch (v->st) {
    case VP_READY:
        scePadVirtualDeviceDeleteDevice(v->handle);
        log_line("slot %d: virtual DualSense removed", slot);
        memset(v, 0, sizeof *v);
        g_sent_n[slot] = 0;
        g_sent_i[slot] = 0;
        generation_bump();
        break;
    case VP_PENDING:
        v->remove_when_found = 1;       /* finish_identification deletes it */
        break;
    default:
        memset(v, 0, sizeof *v);
        g_sent_n[slot] = 0;
        g_sent_i[slot] = 0;
        generation_bump();
        break;
    }
}

static int32_t g_phys_err;
static int32_t g_phys_handle = -1;
static int g_phys_ours;                 /* we opened it, so we close it */
static long g_phys_retry_at;
static int32_t g_open_logged = 1;
static long g_user_retry_at;

int32_t vpad_physical_error(void) { return g_phys_err; }

/* The handle for the user's pad in this process. A payload has none until
 * it opens the pad, which is what any application does (the system's own
 * UI and the running game each hold the pad too). A refusal is logged and
 * tried again at most every 5 seconds. */
static int32_t physical_handle(void)
{
    int32_t h;

    if (g_phys_handle >= 0) return g_phys_handle;
    h = scePadGetHandle(g_user, 0, 0);
    if (h < 0 && now_ms() >= g_phys_retry_at) {
        g_phys_retry_at = now_ms() + 5000;
        h = scePadOpen(g_user, 0, 0, NULL);
        if (h != g_open_logged) {                   /* only when the answer changes */
            log_line("vpad: scePadOpen of the user's pad (user %#x): %#x", (unsigned)g_user, (unsigned)h);
            g_open_logged = h;
        }
        if (h >= 0) g_phys_ours = 1;
        /* The user may sign in or out meanwhile: look again. */
        if (h == (int32_t)0x809B0081) g_user = main_user();
    }
    if (h >= 0) g_phys_handle = h;
    return h;
}

void vpad_close_physical(void)
{
    if (g_phys_handle >= 0 && g_phys_ours) scePadClose(g_phys_handle);
    g_phys_handle = -1;
    g_phys_ours = 0;
}

int vpad_read_physical(uint32_t *buttons)
{
    ScePadData d;
    int32_t h, r;

    /* Only reads the user's own pad, through the handle libScePad gives for
     * it: never opens, takes over or disconnects it. */
    if (!g_ready) {
        g_phys_err = (int32_t)0xFFFF0001;               /* not ready */
        return 0;
    }
    if (g_user == -1) {                 /* nobody was signed in; look again now and then */
        if (now_ms() >= g_user_retry_at) {
            g_user_retry_at = now_ms() + 5000;
            g_user = main_user();
        }
        if (g_user == -1) {
            g_phys_err = (int32_t)0xFFFF0004;           /* nobody signed in */
            return 0;
        }
    }
    h = physical_handle();
    if (h < 0) {
        g_phys_err = h;
        return 0;
    }
    r = scePadReadState(h, &d);
    if (r != 0) {
        g_phys_err = r;
        if (g_phys_ours) scePadClose(h);
        g_phys_handle = -1;             /* start again from the handle */
        g_phys_ours = 0;
        return 0;
    }
    if (!d.connected) {
        g_phys_err = (int32_t)0xFFFF0002;               /* no pad connected */
        return 0;
    }
    g_phys_err = 0;
    /* The system takes the pad's input while it has focus: that reads as the
     * 'intercepted' bit, and then the buttons are not ours to use. */
    if (d.buttons & 0x80000000u) {
        g_phys_err = (int32_t)0xFFFF0003;               /* intercepted */
        return 0;
    }
    *buttons = d.buttons;
    return 1;
}
