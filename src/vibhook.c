/* Vibration hook: the writing half. The diagnostic in vib.c finds the game's
 * GOT slot for scePadSetVibration and a spare zero page in the same process;
 * here the slot is pointed at a small stub written into that page.
 *
 *   game calls the GOT slot
 *     -> stub records {handle, first 4 bytes of the parameter} in a mailbox
 *     -> stub jumps to the real scePadSetVibration, arguments untouched
 *
 * AnyPad then reads the mailbox from outside and sends the two motor values
 * to the Bluetooth pad through host_set_rumble().
 *
 * The handle in that mailbox is a libScePad handle of the game's process, and
 * on 13.60 it is not the virtual device id (nor the account, nor anything the
 * MBus log tells). What it *is* is the handle the game read its pad data
 * through: the stubs on scePadRead/scePadReadState copy the frame the game got
 * back, and ps5_vpad.c recognises which of its virtual pads inserted that
 * frame (vpad_slot_for_frame()). So reads build "handle -> virtual pad", and
 * the rumble hook uses it. A handle that never belonged to one of our pads is
 * then left alone instead of moving the wrong controller.
 */
#include "vibhook.h"

#include "host.h"
#include "log.h"
#include "ps5_vpad.h"
#include "util.h"

#include <ps5/kernel.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>

#define VIBHOOK_MAX      16
#define VIBHOOK_MAPS     16
#define VIBHOOK_OPENS    16
#define VIBHOOK_MIN_MS   16        /* at most ~60 updates/s to one pad */
#define VIBHOOK_MAX_LOG  20

/* Mailbox layout. Every hook gets a page of its own, so the three layouts may
 * overlap; each kind of hook reads only its own. */
#define MB_HANDLE   0x00        /* rumble and read: the handle; log: the user */
#define MB_ARG2     0x04        /* log: the type */
#define MB_ARG3     0x08        /* log: the index */
#define MB_RAW      0x10        /* rumble: the first 4 bytes of the parameter */
#define MB_SEQ      0x10        /* log: sequence number */
#define MB_SEQ_R    0x14        /* rumble: sequence number */
#define MB_SEQ_RD   0x18        /* read: sequence number */
#define MB_RES      0x18        /* log: the answer */
#define MB_FRAME    0x20        /* read: the ScePadData the game got back */
#define MB_BYTES    (MB_FRAME + VPAD_FRAME_BYTES)

typedef struct {
    pid_t    pid;
    long     slot;                 /* GOT entry */
    long     orig;                 /* the function it pointed at */
    long     stub;
    long     mailbox;
    unsigned seq;                  /* last sequence number seen */
    unsigned last_raw;
    long     last_send;
    long     last_zero_log;
    unsigned calls;
    unsigned max_raw;
    long     last_summary;
    int      kind;                 /* 0: rumble, 1: log, 2: read */
    char     tag[16];              /* copied: the caller's buffer is reused */
    int      live;
    int      last_slot;            /* the virtual pad it last drove, -1: none */
    int      unmatched;            /* reads that matched no virtual pad */
} vhook;

static vhook g_hook[VIBHOOK_MAX];
static int   g_hook_n;

/* Whether the page holding `addr` is writable and executable already. Setting the
 * protection of a page that already is can be refused the second time it is
 * asked for, and four stubs share one page: the fourth call failed and the
 * vibration stub was dropped, which left every pad silent. Asking what the page
 * is costs one call and answers the question that matters. */
static int page_rwx(pid_t pid, long addr)
{
    int prot = kernel_get_vmem_protection(pid, addr & ~(long)0xFFF, 1);

    return prot >= 0 && (prot & PROT_EXEC) && (prot & PROT_WRITE);
}
static int   g_samples_logged;
static int   g_logs_logged;
static int   g_read_logged;
static int   g_fallback_logged;
static int   g_forward_logged;          /* first rumble values actually sent */

/* Every handle a game has driven, for the log: a handle that never shows up
 * again is a pad the game opened once and forgot. */
static unsigned g_handles[8];
static int      g_handles_n;

/* Which virtual pad a game handle belongs to, per process: libScePad handles
 * are per process, so the pid is part of the key. Learned from the read hook
 * and forgotten as soon as the virtual device it was learned against is
 * replaced. */
typedef struct {
    pid_t    pid;
    unsigned handle;
    int      slot;
    int      rank;                 /* best evidence so far, see vpad_slot_for_frame */
    unsigned gen;                  /* vpad_generation() it was learned against */
} vmap;

static vmap g_map[VIBHOOK_MAPS];
static int  g_map_n;

/* Handles the game read whose frame carried none of our markers: they belong
 * to the user's own controllers (a DualSense reports a real orientation
 * quaternion where we always write (0,0,0,1)). Their motors are left alone,
 * which is what stops a game's DualSense rumble from reaching the AnyPad pad. */
#define VIBHOOK_FOREIGN 16
typedef struct {
    pid_t    pid;
    unsigned handle;
} vforeign;

static vforeign g_foreign[VIBHOOK_FOREIGN];
static int      g_foreign_n;
static int      g_foreign_logged;

/* The handles the game opened or looked up, for the log: "handle 0x80000002
 * opened for user 0x10000000 (type 0, index 1)" next to "that handle is
 * virtual pad slot 0" is what makes a mapping believable. */
typedef struct {
    pid_t    pid;
    unsigned handle;
    unsigned user;
    int      type;
    int      index;
} vopen;

static vopen g_open[VIBHOOK_OPENS];
static int   g_open_n;

extern host_t *g_host;

static void put64(unsigned char *p, unsigned long v)
{
    memcpy(p, &v, sizeof v);
}

static void hex_bytes(char *dst, const unsigned char *p, int n)
{
    int i;

    for (i = 0; i < n; i++) sprintf(dst + i * 3, "%02x ", p[i]);
    dst[n * 3] = '\0';
}

/* ---- the stubs ------------------------------------------------------------ */

/* mov rax,M; mov [rax],edi; mov [rax+8],rsi; test esi,esi; jz +5;
 * mov edx,[rsi]; mov [rax+0x10],edx; lock inc dword [rax+0x14];
 * mov rax,T; jmp rax */
static int build_stub(unsigned char *b, unsigned long mailbox, unsigned long target)
{
    int n = 0;

    b[n++] = 0x48; b[n++] = 0xB8; put64(b + n, mailbox); n += 8;
    b[n++] = 0x89; b[n++] = 0x38;
    b[n++] = 0x48; b[n++] = 0x89; b[n++] = 0x70; b[n++] = 0x08;
    b[n++] = 0x85; b[n++] = 0xF6;
    b[n++] = 0x74; b[n++] = 0x06;
    b[n++] = 0x0F; b[n++] = 0xB7; b[n++] = 0x16;
    b[n++] = 0x89; b[n++] = 0x50; b[n++] = 0x10;
    b[n++] = 0xF0; b[n++] = 0xFF; b[n++] = 0x40; b[n++] = 0x14;
    b[n++] = 0x48; b[n++] = 0xB8; put64(b + n, target); n += 8;
    b[n++] = 0xFF; b[n++] = 0xE0;
    return n;
}

/* mov rax,M; store rdi/rsi/rdx; lock inc seq; sub rsp,8; mov rax,T;
 * call rax; add rsp,8; mov rcx,M; mov [rcx+0x18],eax; ret */
static int build_log_stub(unsigned char *b, unsigned long mailbox,
                          unsigned long target)
{
    int n = 0;

    b[n++] = 0x48; b[n++] = 0xB8; put64(b + n, mailbox); n += 8;
    b[n++] = 0x89; b[n++] = 0x38;
    b[n++] = 0x89; b[n++] = 0x70; b[n++] = 0x04;
    b[n++] = 0x89; b[n++] = 0x50; b[n++] = 0x08;
    b[n++] = 0xF0; b[n++] = 0xFF; b[n++] = 0x40; b[n++] = 0x10;
    b[n++] = 0x48; b[n++] = 0x83; b[n++] = 0xEC; b[n++] = 0x08;
    b[n++] = 0x48; b[n++] = 0xB8; put64(b + n, target); n += 8;
    b[n++] = 0xFF; b[n++] = 0xD0;
    b[n++] = 0x48; b[n++] = 0x83; b[n++] = 0xC4; b[n++] = 0x08;
    b[n++] = 0x48; b[n++] = 0xB9; put64(b + n, mailbox); n += 8;
    b[n++] = 0x89; b[n++] = 0x41; b[n++] = 0x18;
    b[n++] = 0xC3;
    return n;
}

/* The read hook: the same call, plus the whole frame the game got back.
 *
 *   mov rax,M; mov [rax],edi          the handle
 *   push rsi                          keep the caller's ScePadData pointer
 *   mov r11,T; call r11               the real scePadRead/scePadReadState
 *   pop rsi
 *   test rsi,rsi; jz +20              a caller with no buffer is left alone
 *   push rax                          keep the return value
 *   mov rdi,M+0x20; mov ecx,15; rep movsq   copy 120 bytes back to the mailbox
 *   pop rax
 *   mov rdx,M; lock inc dword [rdx+0x18]
 *   ret
 *
 * Only the timestamp in that frame is the system's own; the rest is what we
 * inserted, which is what identifies the pad (see vpad_frame_matches()). */
static int build_read_stub(unsigned char *b, unsigned long mailbox,
                           unsigned long target)
{
    int n = 0;

    b[n++] = 0x48; b[n++] = 0xB8; put64(b + n, mailbox); n += 8;
    b[n++] = 0x89; b[n++] = 0x38;
    b[n++] = 0x56;
    b[n++] = 0x49; b[n++] = 0xBB; put64(b + n, target); n += 8;
    b[n++] = 0x41; b[n++] = 0xFF; b[n++] = 0xD3;
    b[n++] = 0x5E;
    b[n++] = 0x48; b[n++] = 0x85; b[n++] = 0xF6;            /* test rsi,rsi */
    b[n++] = 0x74; b[n++] = 20;                            /* jz: no buffer, skip */
    b[n++] = 0x50;
    b[n++] = 0x48; b[n++] = 0xBF; put64(b + n, mailbox + MB_FRAME); n += 8;
    b[n++] = 0xB9; b[n++] = (unsigned char)(VPAD_FRAME_BYTES / 8);
    b[n++] = 0x00; b[n++] = 0x00; b[n++] = 0x00;
    b[n++] = 0xF3; b[n++] = 0x48; b[n++] = 0xA5;
    b[n++] = 0x58;
    b[n++] = 0x48; b[n++] = 0xBA; put64(b + n, mailbox); n += 8;
    b[n++] = 0xF0; b[n++] = 0xFF; b[n++] = 0x42; b[n++] = 0x18;
    b[n++] = 0xC3;
    return n;
}

_Static_assert(VPAD_FRAME_BYTES % 8 == 0, "the frame is copied 8 bytes at a time");

/* ---- handle -> virtual pad ------------------------------------------------ */

static void map_purge(void)
{
    unsigned gen = vpad_generation();
    int i, w = 0;

    for (i = 0; i < g_map_n; i++) {
        if (g_map[i].gen != gen || !vpad_live(g_map[i].slot)) continue;
        g_map[w++] = g_map[i];
    }
    g_map_n = w;
}

static int map_slot(pid_t pid, unsigned handle)
{
    int i;

    for (i = 0; i < g_map_n; i++)
        if (g_map[i].pid == pid && g_map[i].handle == handle) return g_map[i].slot;
    return -1;
}

/* 1 when the mapping is new or points somewhere else, 2 when it is the same
 * but now rests on better evidence, 0 when there is nothing to say. */
static int map_set(pid_t pid, unsigned handle, int slot, int rank)
{
    unsigned gen = vpad_generation();
    int i;

    for (i = 0; i < g_map_n; i++) {
        if (g_map[i].pid != pid || g_map[i].handle != handle) continue;
        if (g_map[i].slot == slot && g_map[i].gen == gen) {
            if (rank <= g_map[i].rank) return 0;
            g_map[i].rank = rank;
            return 2;
        }
        g_map[i].slot = slot;
        g_map[i].gen = gen;
        g_map[i].rank = rank;
        return 1;
    }
    if (g_map_n >= VIBHOOK_MAPS) return 0;
    g_map[g_map_n].pid = pid;
    g_map[g_map_n].handle = handle;
    g_map[g_map_n].slot = slot;
    g_map[g_map_n].rank = rank;
    g_map[g_map_n].gen = gen;
    g_map_n++;
    return 1;
}

/* How many handles of this process are known to be one of our pads. While it
 * is zero nothing can be told apart yet, and the old "use the only pad"
 * behaviour is kept so that a single-pad setup keeps working. */

static int foreign_is(pid_t pid, unsigned handle)
{
    int i;

    for (i = 0; i < g_foreign_n; i++)
        if (g_foreign[i].pid == pid && g_foreign[i].handle == handle) return 1;
    return 0;
}

/* 1 when this is the first time the handle is seen as someone else's. */
static int foreign_mark(pid_t pid, unsigned handle)
{
    if (foreign_is(pid, handle)) return 0;
    if (g_foreign_n >= VIBHOOK_FOREIGN) return 0;
    g_foreign[g_foreign_n].pid = pid;
    g_foreign[g_foreign_n].handle = handle;
    g_foreign_n++;
    return 1;
}

/* The frame said otherwise after all: stop calling it someone else's. */
static void foreign_clear(pid_t pid, unsigned handle)
{
    int i;

    for (i = 0; i < g_foreign_n; i++) {
        if (g_foreign[i].pid != pid || g_foreign[i].handle != handle) continue;
        g_foreign[i] = g_foreign[--g_foreign_n];
        return;
    }
}

static void open_note(pid_t pid, unsigned handle, unsigned user, int type, int index)
{
    int i;

    for (i = 0; i < g_open_n; i++) {
        if (g_open[i].pid != pid || g_open[i].handle != handle) continue;
        g_open[i].user = user;
        g_open[i].type = type;
        g_open[i].index = index;
        return;
    }
    if (g_open_n >= VIBHOOK_OPENS) return;
    g_open[g_open_n].pid = pid;
    g_open[g_open_n].handle = handle;
    g_open[g_open_n].user = user;
    g_open[g_open_n].type = type;
    g_open[g_open_n].index = index;
    g_open_n++;
}

static int open_lookup(pid_t pid, unsigned handle, unsigned *user, int *type, int *index)
{
    int i;

    for (i = 0; i < g_open_n; i++) {
        if (g_open[i].pid != pid || g_open[i].handle != handle) continue;
        *user = g_open[i].user;
        *type = g_open[i].type;
        *index = g_open[i].index;
        return 1;
    }
    return 0;
}

/* Which virtual pad this handle drives: a mapping already learned, else the
 * device id (should the two ever be the same), else the only pad while
 * nothing at all is known about this process's handles. -1 to leave it alone. */
static int hook_target(pid_t pid, unsigned handle)
{
    int slot = map_slot(pid, handle);

    if (slot >= 0) return slot;
    if (foreign_is(pid, handle)) {
        if (g_foreign_logged++ < 6)
            log_line("vib: pid %d: handle %#x is a real controller: "
                     "its motors are left alone", (int)pid, handle);
        return -1;
    }
    slot = vpad_slot_for_handle(handle);
    if (slot >= 0) return slot;
    /* With one controller in play there is nothing to get wrong, whatever the
     * mapping table holds. It used to need an *empty* table, but a game whose GOT
     * slot for scePadOpen no longer pointed at scePadOpen filled it with handles
     * read from unrelated arguments - `scePadOpen(user 0xffffffff ...)` - and then
     * every real rumble request was dropped for lack of a mapping. */
    if (vpad_live_count() == 1) {
        if (g_fallback_logged++ < 5)
            log_line("vib: pid %d: handle %#x is not in the mapping; the only "
                     "virtual pad is used", (int)pid, handle);
        return vpad_first_live();
    }
    return -1;
}

/* The pad a hook last drove, for sending 0,0 when it goes quiet. */
static int hook_slot(vhook *h)
{
    if (h->last_slot >= 0 && vpad_live(h->last_slot)) return h->last_slot;
    if (vpad_live_count() == 1) return vpad_first_live();
    return -1;
}

static void stop_motors(vhook *h, const char *why)
{
    int slot = hook_slot(h);

    if (g_host && slot >= 0) host_set_rumble(g_host, slot, 0, 0);
    if (h->last_raw && why) log_line("vib: pid %d: motors off (%s)", (int)h->pid, why);
    h->last_raw = 0;
    h->last_slot = -1;
}

/* A frame the game read matched none of our pads. Print enough to see why:
 * the first bytes of what it got, and where it parts company with each pad. */
static void log_unmatched(vhook *h, unsigned handle, const unsigned char *frame,
                          const char *why)
{
    char hex[3 * 24 + 1];
    int slot, printed = 0;

    hex_bytes(hex, frame, 24);
    log_line("vib: pid %d: %s handle %#x: %s; read %s",
             (int)h->pid, h->tag, handle, why, hex);
    for (slot = 0; slot < HOST_MAX_PADS && printed < 2; slot++) {
        unsigned char last[VPAD_FRAME_BYTES];
        int i;

        if (!vpad_live(slot) || !vpad_last_frame(slot, last)) continue;
        for (i = 0; i < VPAD_FRAME_BYTES && last[i] == frame[i]; i++) ;
        hex_bytes(hex, last, 24);
        log_line("vib:   slot %d sent %s (first difference at byte %d)", slot, hex, i);
        printed++;
    }
}

/* ---- install --------------------------------------------------------------- */

int vibhook_install_read(pid_t pid, long slot, long orig, long stub,
                         long mailbox, const char *tag)
{
    unsigned char code[96];
    long now_stub;
    int n, i, r;

    if (stub <= 0 || mailbox <= 0 || slot <= 0 || g_hook_n >= VIBHOOK_MAX) return 0;
    for (i = 0; i < g_hook_n; i++)
        if (g_hook[i].pid == pid && g_hook[i].slot == slot) return 0;
    n = build_read_stub(code, (unsigned long)mailbox, (unsigned long)orig);
    if (kernel_proc_copyin(pid, code, stub, (size_t)n) != 0) return 0;
    r = kernel_set_vmem_protection(pid, stub & ~(long)0xFFF, 0x1000,
                                   PROT_READ | PROT_WRITE | PROT_EXEC);
    if (r != 0 && !page_rwx(pid, stub)) return 0;
    if (kernel_proc_copyin(pid, &stub, slot, sizeof stub) != 0) return 0;
    if (kernel_proc_copyout(pid, slot, &now_stub, sizeof now_stub) != 0 ||
        now_stub != stub) return 0;

    memset(&g_hook[g_hook_n], 0, sizeof g_hook[0]);
    g_hook[g_hook_n].pid = pid;
    g_hook[g_hook_n].slot = slot;
    g_hook[g_hook_n].orig = orig;
    g_hook[g_hook_n].stub = stub;
    g_hook[g_hook_n].mailbox = mailbox;
    g_hook[g_hook_n].kind = 2;
    snprintf(g_hook[g_hook_n].tag, sizeof g_hook[g_hook_n].tag, "%s",
             (tag && *tag) ? tag : "read");
    g_hook[g_hook_n].live = 1;
    g_hook[g_hook_n].last_slot = -1;
    g_hook_n++;
    log_line("vib: pid %d: %s stub at %#lx (mailbox %#lx), %d bytes of frame",
             (int)pid, g_hook[g_hook_n - 1].tag, stub, mailbox, VPAD_FRAME_BYTES);
    return 1;
}

int vibhook_install_log(pid_t pid, long slot, long orig, long stub,
                        long mailbox, const char *tag)
{
    unsigned char code[96];
    long now_stub;
    int n, i, r;

    if (stub <= 0 || mailbox <= 0 || slot <= 0 || g_hook_n >= VIBHOOK_MAX) return 0;
    for (i = 0; i < g_hook_n; i++)
        if (g_hook[i].pid == pid && g_hook[i].slot == slot) return 0;
    n = build_log_stub(code, (unsigned long)mailbox, (unsigned long)orig);
    if (kernel_proc_copyin(pid, code, stub, (size_t)n) != 0) return 0;
    r = kernel_set_vmem_protection(pid, stub & ~(long)0xFFF, 0x1000,
                                   PROT_READ | PROT_WRITE | PROT_EXEC);
    if (r != 0 && !page_rwx(pid, stub)) return 0;
    log_line("vib: pid %d: %s stub at %#lx (mailbox %#lx), page RWX ok",
             (int)pid, (tag && *tag) ? tag : "log", stub, mailbox);
    if (kernel_proc_copyin(pid, &stub, slot, sizeof stub) != 0) return 0;
    if (kernel_proc_copyout(pid, slot, &now_stub, sizeof now_stub) != 0 ||
        now_stub != stub) return 0;

    memset(&g_hook[g_hook_n], 0, sizeof g_hook[0]);
    g_hook[g_hook_n].pid = pid;
    g_hook[g_hook_n].slot = slot;
    g_hook[g_hook_n].orig = orig;
    g_hook[g_hook_n].stub = stub;
    g_hook[g_hook_n].mailbox = mailbox;
    g_hook[g_hook_n].kind = 1;
    snprintf(g_hook[g_hook_n].tag, sizeof g_hook[g_hook_n].tag, "%s",
             (tag && *tag) ? tag : "log");
    g_hook[g_hook_n].live = 1;
    g_hook[g_hook_n].last_slot = -1;
    g_hook_n++;
    log_line("vib: pid %d: logging %s at %#lx", (int)pid, g_hook[g_hook_n - 1].tag, slot);
    return 1;
}

int vibhook_install(pid_t pid, long slot, long orig, long stub, long mailbox)
{
    unsigned char code[64];
    long now_stub;
    int n, i, r;

    if (stub <= 0 || mailbox <= 0 || slot <= 0) return 0;
    for (i = 0; i < g_hook_n; i++)
        if (g_hook[i].pid == pid && g_hook[i].slot == slot) return 0;
    if (g_hook_n >= VIBHOOK_MAX) return 0;

    n = build_stub(code, (unsigned long)mailbox, (unsigned long)orig);

    if (kernel_proc_copyin(pid, code, stub, (size_t)n) != 0) {
        log_line("vib: pid %d: cannot write the stub (errno %d)", (int)pid, errno);
        return 0;
    }
    r = kernel_set_vmem_protection(pid, stub & ~(long)0xFFF, 0x1000,
                                   PROT_READ | PROT_WRITE | PROT_EXEC);
    log_line("vib: pid %d: stub at %#lx (mailbox %#lx, %d bytes), page RWX %s",
             (int)pid, stub, mailbox, n,
             r == 0 || page_rwx(pid, stub) ? "ok" : "FAILED");
    if (r != 0 && !page_rwx(pid, stub)) return 0;

    if (kernel_proc_copyin(pid, &stub, slot, sizeof stub) != 0) {
        log_line("vib: pid %d: cannot patch the GOT slot (errno %d)", (int)pid, errno);
        return 0;
    }
    if (kernel_proc_copyout(pid, slot, &now_stub, sizeof now_stub) != 0 ||
        now_stub != stub) {
        log_line("vib: pid %d: GOT patch did not stick", (int)pid);
        return 0;
    }

    memset(&g_hook[g_hook_n], 0, sizeof g_hook[0]);
    g_hook[g_hook_n].pid = pid;
    g_hook[g_hook_n].slot = slot;
    g_hook[g_hook_n].orig = orig;
    g_hook[g_hook_n].stub = stub;
    g_hook[g_hook_n].mailbox = mailbox;
    g_hook[g_hook_n].live = 1;
    g_hook[g_hook_n].last_slot = -1;
    g_hook[g_hook_n].last_summary = now_ms();
    g_hook_n++;
    log_line("vib: pid %d: hooked scePadSetVibration at %#lx", (int)pid, slot);
    return 1;
}

/* ---- polling --------------------------------------------------------------- */

/* One rumble sample: {handle, raw, seq}. */
static void rumble_poll(vhook *h, const unsigned char *mb, long now)
{
    unsigned handle, raw, seq;
    int slot, k;

    memcpy(&handle, mb + MB_HANDLE, 4);
    memcpy(&raw, mb + MB_RAW, 4);
    memcpy(&seq, mb + MB_SEQ_R, 4);

    if (h->last_raw && now - h->last_send > 1200) stop_motors(h, "no more samples");
    if (seq == h->seq) return;
    h->seq = seq;

    for (k = 0; k < g_handles_n; k++) if (g_handles[k] == handle) break;
    if (k == g_handles_n) {
        if (g_handles_n < 8) g_handles[g_handles_n++] = handle;
        log_line("vib: pid %d: new pad handle %#x", (int)h->pid, handle);
    }

    h->calls++;
    if (raw > h->max_raw) h->max_raw = raw;
    if (now - h->last_summary >= 5000) {
        log_line("vib: pid %d: %u call(s) in %ld ms, peak raw %08x",
                 (int)h->pid, h->calls, now - h->last_summary, h->max_raw);
        h->last_summary = now;
        h->calls = 0;
        h->max_raw = 0;
    }
    if (raw) {
        if (g_samples_logged++ < 40)
            log_line("vib: sample handle %#x raw %08x", handle, raw);
    } else if (now - h->last_zero_log > 5000) {
        h->last_zero_log = now;
        log_line("vib: sample handle %#x raw 0 (motors off)", handle);
    }

    if (now - h->last_send < VIBHOOK_MIN_MS && raw == h->last_raw) return;

    slot = hook_target(h->pid, handle);
    if (slot < 0 || !g_host) {
        h->last_raw = 0;
        h->last_slot = -1;
        return;
    }
    if (raw && g_forward_logged++ < 20)
        log_line("vib: slot %d: rumble %#06x from handle %#x", slot, raw & 0xFFFF, handle);
    host_set_rumble(g_host, slot, (uint8_t)(raw & 0xFF), (uint8_t)((raw >> 8) & 0xFF));
    h->last_send = now;
    h->last_raw = raw;
    h->last_slot = slot;
}

/* One read: {handle, seq, frame}. Turns the handle into a virtual pad. */
static void read_poll(vhook *h, const unsigned char *mb)
{
    unsigned handle, seq;
    int slot, rank = 0;

    memcpy(&handle, mb + MB_HANDLE, 4);
    memcpy(&seq, mb + MB_SEQ_RD, 4);
    if (seq == h->seq) return;
    h->seq = seq;

    if (g_read_logged < 6) {
        char hex[3 * 16 + 1];

        g_read_logged++;
        hex_bytes(hex, mb + MB_FRAME, 16);
        log_line("vib: pid %d: %s handle %#x frame %s", (int)h->pid, h->tag,
                 handle, hex);
    }
    /* scePadRead answers "no new data" without filling the buffer, and a game
     * that clears its struct first leaves zeros. Zeros are not a pad (a real
     * one reports both sticks near 0x80), so such a frame says nothing about
     * who owns the handle and must not condemn it. */
    if (!vpad_frame_is_ours(mb + MB_FRAME) && !mb[MB_FRAME + 4] && !mb[MB_FRAME + 5] &&
        !mb[MB_FRAME + 6] && !mb[MB_FRAME + 7])
        return;
    slot = vpad_slot_for_frame(mb + MB_FRAME, &rank);
    if (slot < 0) {
        int mapped = map_slot(h->pid, handle);

        if (vpad_frame_is_ours(mb + MB_FRAME)) {
            /* It carries our marker, so it is one of ours and should have
             * matched. With no virtual pad alive there is nothing to match
             * against, which needs no report. */
            if (vpad_live_count() > 0 && h->unmatched++ < 3)
                log_unmatched(h, handle, mb + MB_FRAME, "no virtual pad matches");
        } else if (mapped >= 0) {
            /* A handle already proven to be ours is not condemned by a frame
             * that lacks the marker: a game reading into a struct that still
             * holds another pad's data is enough to produce one, and dropping
             * the handle over that would cost the vibration the next time the
             * virtual pad is re-created. */
            if (h->unmatched++ < 3)
                log_unmatched(h, handle, mb + MB_FRAME,
                              "is a virtual pad, but this frame is not ours");
        } else if (foreign_mark(h->pid, handle)) {
            log_line("vib: pid %d: %s handle %#x is a real controller, kept apart",
                     (int)h->pid, h->tag, handle);
        }
        return;
    }
    foreign_clear(h->pid, handle);
    {
        static const char *const how[] = { "?", "the marker only", "the data",
                                           "the whole frame" };
        unsigned user = 0;
        int type = 0, index = 0, changed;

        changed = map_set(h->pid, handle, slot, rank);
        if (changed == 2) {
            log_line("vib: pid %d: handle %#x is virtual pad slot %d, now (%s)",
                     (int)h->pid, handle, slot, how[rank]);
        } else if (changed) {
            if (open_lookup(h->pid, handle, &user, &type, &index))
                log_line("vib: pid %d: handle %#x is virtual pad slot %d (%s; "
                         "opened for user %#x, type %d, index %d)",
                         (int)h->pid, handle, slot, how[rank], user, type, index);
            else
                log_line("vib: pid %d: handle %#x is virtual pad slot %d (%s)",
                         (int)h->pid, handle, slot, how[rank]);
        }
    }
}

/* One open/get-handle: {user, type, index, result}. Diagnostic only, kept so
 * the mapping log can name the account a handle was opened for. */
static void log_poll(vhook *h, const unsigned char *mb)
{
    unsigned user, type, index, res, seq;

    memcpy(&seq, mb + MB_SEQ, 4);
    if (seq == h->seq) return;
    h->seq = seq;
    memcpy(&user, mb + MB_HANDLE, 4);
    memcpy(&type, mb + MB_ARG2, 4);
    memcpy(&index, mb + MB_ARG3, 4);
    memcpy(&res, mb + MB_RES, 4);
    open_note(h->pid, res, user, (int)type, (int)index);
    if (g_logs_logged++ < VIBHOOK_MAX_LOG)
        log_line("vib: pid %d: %s(user %#x, type %d, index %d) -> %#x",
                 (int)h->pid, h->tag, user, (int)type, (int)index, res);
}

void vibhook_poll(long now)
{
    int i;

    map_purge();
    for (i = 0; i < g_hook_n; i++) {
        vhook *h = &g_hook[i];
        unsigned char mb[MB_BYTES];

        if (!h->live) continue;
        if (kernel_proc_copyout(h->pid, h->mailbox, mb, sizeof mb) != 0) {
            log_line("vib: pid %d: mailbox gone, dropping the hook", (int)h->pid);
            stop_motors(h, NULL);
            h->live = 0;
            continue;
        }
        if (h->kind == 2) read_poll(h, mb);
        else if (h->kind == 1) log_poll(h, mb);
        else rumble_poll(h, mb, now);
    }
}

int vibhook_count(void)
{
    return g_hook_n;
}
