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
 */
#include "vibhook.h"

#include "host.h"
#include "log.h"
#include "ps5_vpad.h"
#include "util.h"

#include <ps5/kernel.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>

#define VIBHOOK_MAX      8
#define VIBHOOK_MIN_MS   16        /* at most ~60 updates/s to one pad */
#define VIBHOOK_MAILBOX  0x800     /* offset inside the borrowed page */
#define VIBHOOK_MAX_LOG  20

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
    int      kind;            /* 0: rumble, 1: log */
    const char *tag;
    int      live;
} vhook;

static unsigned g_handles[8];
static int      g_handles_n;
static struct { unsigned handle; int slot; } g_map[8];
static int g_map_n;

static vhook g_hook[VIBHOOK_MAX];
static int   g_hook_n;
static int   g_samples_logged;
static int   g_logs_logged;
static int   g_read_logged;
static int   g_slot_for(pid_t pid, long *slot);

extern host_t *g_host;

static void put64(unsigned char *p, unsigned long v)
{
    memcpy(p, &v, sizeof v);
}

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

static int build_read_stub(unsigned char *b, unsigned long mailbox,
                           unsigned long target)
{
    int n = 0;

    b[n++] = 0x48; b[n++] = 0xB8; put64(b + n, mailbox); n += 8;
    b[n++] = 0x89; b[n++] = 0x38;
    b[n++] = 0x56;
    b[n++] = 0x48; b[n++] = 0xB8; put64(b + n, target); n += 8;
    b[n++] = 0xFF; b[n++] = 0xD0;
    b[n++] = 0x5E;
    b[n++] = 0x48; b[n++] = 0xB9; put64(b + n, mailbox); n += 8;
    b[n++] = 0x48; b[n++] = 0x8B; b[n++] = 0x56; b[n++] = 0x50;
    b[n++] = 0x48; b[n++] = 0x89; b[n++] = 0x51; b[n++] = 0x08;
    b[n++] = 0xF0; b[n++] = 0xFF; b[n++] = 0x41; b[n++] = 0x10;
    b[n++] = 0xC3;
    return n;
}

int vibhook_install_read(pid_t pid, long slot, long orig, long cave_page)
{
    unsigned char stub[96];
    long mailbox, now_stub;
    int n, i, r;

    if (cave_page <= 0 || slot <= 0 || g_hook_n >= VIBHOOK_MAX) return 0;
    for (i = 0; i < g_hook_n; i++) {
        if (g_hook[i].pid == pid && g_hook[i].slot == slot) return 0;
        if (g_hook[i].pid == pid && g_hook[i].stub == cave_page) return 0;
    }
    mailbox = cave_page + VIBHOOK_MAILBOX;
    n = build_read_stub(stub, (unsigned long)mailbox, (unsigned long)orig);
    if (kernel_proc_copyin(pid, stub, cave_page, (size_t)n) != 0) return 0;
    r = kernel_set_vmem_protection(pid, cave_page, 0x1000,
                                   PROT_READ | PROT_WRITE | PROT_EXEC);
    if (r != 0) return 0;
    if (kernel_proc_copyin(pid, &cave_page, slot, sizeof cave_page) != 0) return 0;
    if (kernel_proc_copyout(pid, slot, &now_stub, sizeof now_stub) != 0 ||
        now_stub != cave_page) return 0;

    memset(&g_hook[g_hook_n], 0, sizeof g_hook[0]);
    g_hook[g_hook_n].pid = pid;
    g_hook[g_hook_n].slot = slot;
    g_hook[g_hook_n].orig = orig;
    g_hook[g_hook_n].stub = cave_page;
    g_hook[g_hook_n].mailbox = mailbox;
    g_hook[g_hook_n].kind = 2;
    g_hook[g_hook_n].tag = "scePadReadState";
    g_hook[g_hook_n].live = 1;
    g_hook_n++;
    log_line("vib: pid %d: read stub at %#lx (mailbox %#lx)", (int)pid,
             cave_page, mailbox);
    return 1;
}

int vibhook_install_log(pid_t pid, long slot, long orig, long cave_page,
                        const char *tag)
{
    unsigned char stub[96];
    long mailbox, now_stub;
    int n, i, r;

    if (cave_page <= 0 || slot <= 0 || g_hook_n >= VIBHOOK_MAX) return 0;
    for (i = 0; i < g_hook_n; i++) {
        if (g_hook[i].pid == pid && g_hook[i].slot == slot) return 0;
        if (g_hook[i].pid == pid && g_hook[i].stub == cave_page) return 0;
    }
    mailbox = cave_page + VIBHOOK_MAILBOX;
    n = build_log_stub(stub, (unsigned long)mailbox, (unsigned long)orig);
    if (kernel_proc_copyin(pid, stub, cave_page, (size_t)n) != 0) return 0;
    r = kernel_set_vmem_protection(pid, cave_page, 0x1000,
                                   PROT_READ | PROT_WRITE | PROT_EXEC);
    if (r != 0) return 0;
    log_line("vib: pid %d: %s stub at %#lx (mailbox %#lx), page RWX ok",
             (int)pid, tag, cave_page, mailbox);
    if (kernel_proc_copyin(pid, &cave_page, slot, sizeof cave_page) != 0) return 0;
    if (kernel_proc_copyout(pid, slot, &now_stub, sizeof now_stub) != 0 ||
        now_stub != cave_page) return 0;

    memset(&g_hook[g_hook_n], 0, sizeof g_hook[0]);
    g_hook[g_hook_n].pid = pid;
    g_hook[g_hook_n].slot = slot;
    g_hook[g_hook_n].orig = orig;
    g_hook[g_hook_n].stub = cave_page;
    g_hook[g_hook_n].mailbox = mailbox;
    g_hook[g_hook_n].kind = 1;
    g_hook[g_hook_n].tag = tag;
    g_hook[g_hook_n].live = 1;
    g_hook_n++;
    log_line("vib: pid %d: logging %s at %#lx", (int)pid, tag, slot);
    return 1;
}

int vibhook_install(pid_t pid, long slot, long orig, long cave_page)
{
    unsigned char stub[64];
    long mailbox, now_stub;
    unsigned char probe[16];
    int n, i, r;

    if (cave_page <= 0 || slot <= 0) return 0;
    for (i = 0; i < g_hook_n; i++)
        if (g_hook[i].pid == pid && g_hook[i].slot == slot) return 0;
    if (g_hook_n >= VIBHOOK_MAX) return 0;

    mailbox = cave_page + VIBHOOK_MAILBOX;
    n = build_stub(stub, (unsigned long)mailbox, (unsigned long)orig);

    if (kernel_proc_copyin(pid, stub, cave_page, (size_t)n) != 0) {
        log_line("vib: pid %d: cannot write the stub (errno %d)", (int)pid, errno);
        return 0;
    }
    r = kernel_set_vmem_protection(pid, cave_page, 0x1000,
                                   PROT_READ | PROT_WRITE | PROT_EXEC);
    log_line("vib: pid %d: stub at %#lx (mailbox %#lx, %d bytes), page RWX %s",
             (int)pid, cave_page, mailbox, n, r == 0 ? "ok" : "FAILED");
    if (r != 0) return 0;

    if (kernel_proc_copyin(pid, &cave_page, slot, sizeof cave_page) != 0) {
        log_line("vib: pid %d: cannot patch the GOT slot (errno %d)", (int)pid, errno);
        return 0;
    }
    if (kernel_proc_copyout(pid, slot, &now_stub, sizeof now_stub) != 0 ||
        now_stub != cave_page) {
        log_line("vib: pid %d: GOT patch did not stick", (int)pid);
        return 0;
    }

    memset(&g_hook[g_hook_n], 0, sizeof g_hook[0]);
    g_hook[g_hook_n].pid = pid;
    g_hook[g_hook_n].slot = slot;
    g_hook[g_hook_n].orig = orig;
    g_hook[g_hook_n].stub = cave_page;
    g_hook[g_hook_n].mailbox = mailbox;
    g_hook[g_hook_n].live = 1;
    g_hook[g_hook_n].last_summary = now_ms();
    g_hook_n++;
    (void)probe;
    log_line("vib: pid %d: hooked scePadSetVibration at %#lx", (int)pid, slot);
    return 1;
}

void vibhook_poll(long now)
{
    int i;

    for (i = 0; i < g_hook_n; i++) {
        vhook *h = &g_hook[i];
        unsigned char mb[32];
        unsigned handle, raw, seq;
        int slot;

        if (!h->live) continue;
        if (kernel_proc_copyout(h->pid, h->mailbox, mb, sizeof mb) != 0) {
            long s = -1;

            log_line("vib: pid %d: mailbox gone, dropping the hook", (int)h->pid);
            if (g_host && g_slot_for(h->pid, &s) == 0 && s >= 0)
                host_set_rumble(g_host, s, 0, 0);
            h->live = 0;
            continue;
        }
        memcpy(&handle, mb + 0x00, 4);
        memcpy(&raw, mb + 0x10, 4);
        memcpy(&seq, mb + 0x14, 4);
        if (h->kind == 0 && h->last_raw && now - h->last_send > 1200) {
            long s = -1;

            if (g_host && g_slot_for(h->pid, &s) == 0 && s >= 0)
                host_set_rumble(g_host, s, 0, 0);
            h->last_raw = 0;
        }
        if (seq == h->seq) continue;
        h->seq = seq;
        if (h->kind == 2) {
            unsigned handle;
            unsigned long long stamp;
            int s, k;

            memcpy(&handle, mb + 0x00, 4);
            memcpy(&stamp, mb + 0x08, 8);
            if (g_read_logged < 6) {
                g_read_logged++;
                log_line("vib: read handle %#x ts %#llx", handle,
                         (unsigned long long)stamp);
            }
            if (!stamp) continue;
            for (s = 0; s < 8; s++) if (g_map[s].handle == handle) break;
            if (s < g_map_n) continue;
            for (s = 0; s < 8; s++) {
                if (!vpad_live(s)) continue;
                if (!vpad_matches_timestamp(s, stamp)) continue;
                for (k = 0; k < g_map_n; k++) if (g_map[k].slot == s) break;
                if (k < g_map_n) break;
                if (g_map_n < 8) {
                    g_map[g_map_n].handle = handle;
                    g_map[g_map_n].slot = s;
                    g_map_n++;
                }
                log_line("vib: handle %#x is virtual pad slot %d", handle, s);
                break;
            }
            continue;
        }
        if (h->kind) {
            unsigned user, type, index, res;

            memcpy(&user, mb + 0x00, 4);
            memcpy(&type, mb + 0x04, 4);
            memcpy(&index, mb + 0x08, 4);
            memcpy(&res, mb + 0x18, 4);
            if (g_logs_logged++ < VIBHOOK_MAX_LOG)
                log_line("vib: %s(user %#x, type %d, index %d) -> %#x",
                         h->tag, user, type, index, res);
            continue;
        }
        h->calls++;
        if (raw > h->max_raw) h->max_raw = raw;
        {
            int k;

            for (k = 0; k < g_handles_n; k++) if (g_handles[k] == handle) break;
            if (k == g_handles_n && g_handles_n < 8) {
                g_handles[g_handles_n++] = handle;
                log_line("vib: new pad handle %#x", handle);
            }
        }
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

        if (now - h->last_send < VIBHOOK_MIN_MS && raw == h->last_raw) continue;
        slot = -1;
        {
            int k;

            for (k = 0; k < g_map_n; k++)
                if (g_map[k].handle == handle) { slot = g_map[k].slot; break; }
        }
        if (slot < 0) slot = vpad_slot_for_handle(handle);
        if (slot < 0 && g_map_n == 0 && vpad_live_count() == 1) {
            slot = vpad_first_live();
            if (slot >= 0 && g_samples_logged < 30)
                log_line("vib: handle %#x is not a vpad handle, using the only pad",
                         handle);
        }
        if (slot < 0 || !g_host) continue;
        host_set_rumble(g_host, slot, (uint8_t)(raw & 0xFF), (uint8_t)((raw >> 8) & 0xFF));
        h->last_send = now;
        h->last_raw = raw;
    }
}


/* Slot this hook's pid forwards to: the mapped one, or the only live pad. */
static int g_slot_for(pid_t pid, long *slot)
{
    (void)pid;
    if (g_map_n > 0) {
        *slot = g_map[0].slot;
        return 0;
    }
    if (vpad_live_count() == 1) {
        *slot = vpad_first_live();
        return 0;
    }
    *slot = -1;
    return -1;
}

int vibhook_count(void)
{
    return g_hook_n;
}
