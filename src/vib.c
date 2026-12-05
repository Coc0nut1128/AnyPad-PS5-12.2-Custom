/* AnyPad PS5 -- vibration hook, phase 0: read-only diagnosis (1.0.4).
 *
 * The game calls scePadSetVibration in its own process, against its own copy
 * of libScePad. Patching libScePad's code is not an option: it is execute-only
 * and shared. So the hook is planned one level up, at the game's own GOT slot
 * for scePadSetVibration: ordinary data, per process, and what a call really
 * goes through.
 *
 * This file only looks; it writes nothing.
 *
 *   - enumerate processes by walking the kernel's allproc list (sysctl is
 *     ENOENT on 13.60);
 *   - find libScePad and scePadSetVibration through kernel_dynlib_*;
 *   - report whether the code can be read, whether a zero page exists;
 *   - find the GOT slot(s) that currently hold the function's address:
 *     first by parsing eboot's dynamic relocations, then by scanning the
 *     module's data pages for that 8-byte value.
 *   - a process whose GOT had no hit yet is looked at again later: the slot
 *     only gains the real address once the game first calls the function.
 *
 * /data/anypad/vibration: "off" disables it, "dryrun" (default) runs it.
 */
#include "vib.h"
#include <ps5/nid.h>

#include "sce_dynamic.h"

#include "ps5_vpad.h"
#include "vibhook.h"

#include "log.h"
#include "util.h"

#include <ps5/kernel.h>

#include <sys/mman.h>
#include <sys/types.h>

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Implemented in the SDK's CRT but missing from this header copy. */
int kernel_dynlib_path(pid_t pid, uint32_t handle, char *path, unsigned long size);

#define VIB_MODE_PATH     "/data/anypad/vibration"
#define VIB_SCAN_DELAY_MS 10000         /* let start-up settle first */
#define VIB_SCAN_EVERY_MS 5000          /* look for new processes this often */
#define VIB_RETRY_MS      45000         /* re-check a process whose GOT was empty */
#define VIB_RETRIES       100000
#define VIB_FRESH_MAX     40            /* new processes probed per scan */
#define VIB_RETRY_MAX     4             /* GOT re-checks per scan */
#define VIB_REC_MAX       96
#define VIB_PAGE          0x1000
#define VIB_CHUNK         0x10000
#define VIB_CAVE_WINDOW   0x40000
#define VIB_CAVE_MIN      64
#define VIB_DATA_WINDOW   0x400000      /* zero-page search around the base */
#define VIB_DATA_PAGES    1024
#define VIB_SCAN_WINDOW   0x04000000    /* GOT scan: 64 MB of data */
#define VIB_MAX_RELA      4096
#define VIB_MAX_TEXT      4096          /* pages to walk looking for the end of text */

#define PT_DYNAMIC  2
#define DT_NULL     0
#define DT_PLTRELSZ 2
#define DT_RELA     7
#define DT_RELASZ   8
#define DT_PLTREL   20
#define DT_JMPREL   23

#define R_X86_64_GLOB_DAT  6
#define R_X86_64_JUMP_SLOT 7

enum { VIB_OFF, VIB_DRY, VIB_ON };

typedef struct {
    unsigned char e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} elf64_ehdr;

typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} elf64_phdr;

typedef struct {
    int64_t d_tag;
    uint64_t d_val;
} elf64_dyn;

typedef struct {
    uint64_t r_offset, r_info;
    int64_t r_addend;
} elf64_rela;

/* Kernel-side view of a loaded module (crt/kernel.h in the SDK). */
typedef struct {
    unsigned long next;
    unsigned long path;
    unsigned long unknown0[2];
    unsigned int refcount;
    unsigned long handle;
    unsigned long mapbase;
    unsigned long mapsize;
    unsigned long textsize;
    unsigned long database;
    unsigned long datasize;
    unsigned long unknown1;
    unsigned long unknown1size;
    unsigned long entry;
    unsigned long unknown2;
    unsigned long vaddrbase;
    unsigned int tlsindex;
    unsigned long tlsinit;
    unsigned long tlsinitsize;
    unsigned long tlssize;
    unsigned long tlsoffset;
    unsigned long tlsalign;
    unsigned long pltgot;
    unsigned long unknown3[6];
    unsigned long init;
    unsigned long fini;
    unsigned long eh_frame_hdr;
    unsigned long eh_frame_hdr_size;
    unsigned long eh_frame;
    unsigned long eh_frame_size;
    int status;
    int flags;
    unsigned long unknown4[5];
    unsigned long dynsec;
    unsigned long unknown5[6];
} dynlib_obj_t;

typedef struct {
    unsigned long le_next_unused, le_prev;
    unsigned long sysvec;
    unsigned int refcount;
    unsigned long size;
    unsigned long symtab, symtabsize;
    unsigned long strtab, strtabsize;
    unsigned long pltrela, pltrelasize;
    unsigned long rela, relasize;
    unsigned long hash, hashsize;
    unsigned long dynamic, dynamicsize;
    unsigned long sce_comment, sce_commentsize;
    unsigned long sce_dynlib, sce_dynlibsize;
    unsigned long unknown1, unknown1size;
    unsigned long buckets, bucketssize;
    unsigned int nbuckets;
    unsigned long chains, chainssize;
    unsigned int nchains;
    unsigned long unknown2[7];
} dynlib_dynsec_t;

int kernel_dynlib_obj(pid_t pid, uint32_t handle, dynlib_obj_t *obj);

#define PROC_MODULES_OFF 0x3e8      /* struct proc: module list head */
static void proc_name(pid_t pid, char *out, size_t size);

typedef struct {
    pid_t pid;
    intptr_t proc;
    intptr_t modhead;
    int   hits;         /* GOT slots pointing at the function, -1: no libScePad */
    int   tries;
    long  next;         /* when to probe again, 0: never */
} vrec;

static int  g_mode = VIB_ON;
static long g_cave_page;
static pid_t g_cave_pid;
static long g_open_addr, g_get_addr, g_read_addr;
static pid_t g_target_pid;
static long g_used[16];
static int  g_used_n;
static char g_nid_setvib[12], g_nid_read[12], g_nid_read2[12];
static int g_reloc_logs;
static int g_verbose;
static void log_user_handles(void);
static int g_off_dynsec = -1;
static int g_game_refreshed;
static int is_game_process(pid_t pid);
static long g_next_scan;
static vrec g_rec[VIB_REC_MAX];
static int  g_rec_n;
static int  g_no_pad_logged;
static int  g_got_count;
static int  g_comm_off = -1;
static unsigned char g_page[VIB_PAGE];
static unsigned char g_chunk[VIB_CHUNK];

/* ---- small helpers --------------------------------------------------------- */

static void dump_hex(char *dst, const unsigned char *src, int n)
{
    int i;

    for (i = 0; i < n; i++) sprintf(dst + i * 3, "%02x ", src[i]);
    dst[n * 3] = '\0';
}

/* A record for this pid. If the pid now belongs to a different process
 * (pids are reused), the old record is reset and the process probed again. */
static vrec *rec_get(pid_t pid, intptr_t proc, intptr_t modhead)
{
    int i;

    for (i = 0; i < g_rec_n; i++) {
        if (g_rec[i].pid != pid) continue;
        if (g_rec[i].proc == proc && g_rec[i].modhead == modhead) return &g_rec[i];
        memset(&g_rec[i], 0, sizeof g_rec[i]);
        g_rec[i].pid = pid;
        g_rec[i].proc = proc;
        g_rec[i].modhead = modhead;
        g_rec[i].hits = -1;
        return &g_rec[i];
    }
    if (g_rec_n >= VIB_REC_MAX) return NULL;
    memset(&g_rec[g_rec_n], 0, sizeof g_rec[0]);
    g_rec[g_rec_n].pid = pid;
    g_rec[g_rec_n].proc = proc;
    g_rec[g_rec_n].modhead = modhead;
    g_rec[g_rec_n].hits = -1;
    return &g_rec[g_rec_n++];
}

static int readable(pid_t pid, long addr)
{
    unsigned char b;

    return kernel_proc_copyout(pid, addr, &b, 1) == 0;
}

/* ---- where a detour could live -------------------------------------------- */

/* A run of zero bytes in an executable page. Note that the page protection
 * may read as execute-only while kernel_proc_copyout still succeeds, so the
 * read itself decides, not the protection bits. */
static void find_code_cave(pid_t pid, long entry)
{
    long page = entry & ~(long)(VIB_PAGE - 1);
    long p, from = page - VIB_CAVE_WINDOW, to = page + VIB_CAVE_WINDOW;
    int prot, i, run, run_at, best_run, best_off;
    long best_at = 0;
    int best_len = 0;
    int exec_pages = 0, readable_pages = 0;

    if (from < 0) from = 0;
    for (p = from; p <= to; p += VIB_PAGE) {
        prot = kernel_get_vmem_protection(pid, p, 1);
        if (prot < 0 || !(prot & PROT_EXEC)) continue;
        exec_pages++;
        if (kernel_proc_copyout(pid, p, g_page, VIB_PAGE) != 0) continue;
        readable_pages++;
        run = 0;
        run_at = -1;
        best_run = 0;
        best_off = -1;
        for (i = 0; i < VIB_PAGE; i++) {
            if (g_page[i] == 0) {
                if (run == 0) run_at = i;
                run++;
            } else {
                run = 0;
            }
            if (run > best_run) { best_run = run; best_off = run_at; }
        }
        if (best_run >= VIB_CAVE_MIN) {
            best_at = p + best_off;
            best_len = best_run;
            break;
        }
    }
    if (best_len)
        log_line("vib:   zero run in code at %#lx, %d bytes", (unsigned long)best_at, best_len);
    else
        log_line("vib:   no zero run in code (%d exec pages seen, %d readable)",
                 exec_pages, readable_pages);
}

/* An all-zero writable page in the module: stub plus mailbox. */
static long find_mailbox_page(pid_t pid, long base)
{
    long p;
    int prot, i, pages = 0, rw = 0;

    for (p = base; p < base + VIB_DATA_WINDOW && pages < VIB_DATA_PAGES; p += VIB_PAGE, pages++) {
        prot = kernel_get_vmem_protection(pid, p, 1);
        if (prot < 0) continue;
        if (!(prot & PROT_WRITE) || (prot & PROT_EXEC)) continue;
        rw++;
        if (kernel_proc_copyout(pid, p, g_page, 64) != 0) continue;
        for (i = 0; i < 64; i++) if (g_page[i]) break;
        if (i != 64) continue;
        log_line("vib:   zero writable page at %#lx (prot %#x)", (unsigned long)p, prot);
        return p;
    }
    log_line("vib:   no zero writable page (%d pages walked, %d writable)", pages, rw);
    return 0;
}

/* First page after the code segment: the GOT lives after it, so the scan
 * starts here instead of walking megabytes of execute-only text. */
static long data_start(pid_t pid, long base)
{
    long p;
    int i;

    for (i = 0, p = base; i < VIB_MAX_TEXT; i++, p += VIB_PAGE) {
        int prot = kernel_get_vmem_protection(pid, p, 1);

        if (prot < 0) return 0;
        if (!(prot & PROT_EXEC)) return p;
    }
    return 0;
}

/* ---- the GOT slot that actually gets called -------------------------------- */

static void got_hit(pid_t pid, long slot, long orig)
{
    int prot = kernel_get_vmem_protection(pid, slot, 8);

    g_got_count++;
    if (g_got_count <= 6)
        log_line("vib:   GOT slot %#lx -> %#lx (prot %#x)%s", (unsigned long)slot,
                 (unsigned long)orig, prot, (prot & PROT_WRITE) ? "" : ", read-only");
}

/* Read the eboot's dynamic relocation table and look for slots that already
 * hold scePadSetVibration. Precise, when the header is still readable. */
static int got_from_dynamic(pid_t pid, long base, long orig)
{
    elf64_ehdr eh;
    elf64_phdr ph[64];
    elf64_dyn dyn[64];
    uint64_t jmprel = 0, pltrelsz = 0, rela = 0, relasz = 0;
    int i, n, dyn_i, found = 0, delta = 0;
    long dyn_addr = 0;
    unsigned long dyn_size = 0;

    if (kernel_proc_copyout(pid, base, &eh, sizeof eh) != 0) return -1;
    if (memcmp(eh.e_ident, "\177ELF", 4) != 0) {
        log_line("vib:   eboot %#lx: no ELF magic (%02x %02x %02x %02x)",
                 (unsigned long)base, eh.e_ident[0], eh.e_ident[1],
                 eh.e_ident[2], eh.e_ident[3]);
        return -1;
    }
    if (eh.e_phentsize != sizeof(elf64_phdr) || eh.e_phnum == 0) {
        log_line("vib:   eboot: unexpected headers (phentsize %u, phnum %u)",
                 (unsigned)eh.e_phentsize, (unsigned)eh.e_phnum);
        return -1;
    }
    n = eh.e_phnum > 64 ? 64 : eh.e_phnum;
    if (kernel_proc_copyout(pid, base + (long)eh.e_phoff, ph, (size_t)n * sizeof ph[0]) != 0) {
        log_line("vib:   eboot: program headers not readable");
        return -1;
    }
    for (i = 0; i < n; i++) {
        if (ph[i].p_type == PT_DYNAMIC) {
            dyn_addr = base + (long)ph[i].p_vaddr;
            dyn_size = (unsigned long)ph[i].p_memsz;
            break;
        }
    }
    if (!dyn_addr) {
        log_line("vib:   eboot: no PT_DYNAMIC (static?)");
        return -1;
    }
    n = (int)(dyn_size / sizeof dyn[0]);
    if (n > 64) n = 64;
    if (kernel_proc_copyout(pid, dyn_addr, dyn, (size_t)n * sizeof dyn[0]) != 0) {
        log_line("vib:   eboot: dynamic table not readable");
        return -1;
    }
    for (dyn_i = 0; dyn_i < n && dyn[dyn_i].d_tag != DT_NULL; dyn_i++) {
        switch (dyn[dyn_i].d_tag) {
        case DT_JMPREL:   jmprel = dyn[dyn_i].d_val; break;
        case DT_PLTRELSZ: pltrelsz = dyn[dyn_i].d_val; break;
        case DT_RELA:     rela = dyn[dyn_i].d_val; break;
        case DT_RELASZ:   relasz = dyn[dyn_i].d_val; break;
        default: break;
        }
    }
    log_line("vib:   eboot: dynamic at %#lx, jmprel %#llx/%llu, rela %#llx/%llu",
             (unsigned long)dyn_addr, (unsigned long long)jmprel,
             (unsigned long long)pltrelsz, (unsigned long long)rela,
             (unsigned long long)relasz);

    for (delta = 0; delta < 2; delta++) {
        long rbase = (long)(jmprel ? jmprel : rela);
        unsigned long rsize = jmprel ? pltrelsz : relasz;
        int k;

        if (!rbase || !rsize) continue;
        if (delta == 0) rbase += base;
        if (!readable(pid, rbase)) continue;
        k = (int)(rsize / sizeof(elf64_rela));
        if (k > VIB_MAX_RELA) k = VIB_MAX_RELA;
        for (i = 0; i < k; i++) {
            elf64_rela r;
            uint64_t val = 0;
            int type;

            if (kernel_proc_copyout(pid, rbase + (long)i * (long)sizeof r, &r, sizeof r) != 0)
                break;
            type = (int)(r.r_info & 0xffffffffu);
            if (type != R_X86_64_JUMP_SLOT && type != R_X86_64_GLOB_DAT) continue;
            if (kernel_proc_copyout(pid, base + (long)r.r_offset, &val, sizeof val) != 0)
                continue;
            if (val != (uint64_t)orig) continue;
            got_hit(pid, base + (long)r.r_offset, orig);
            found++;
        }
        if (found) break;
    }
    return found;
}

/* Bounded fallback: walk the module's data pages and look for the pointer.
 * The slot only holds the real address after the game's first call. */
static int got_from_scan(pid_t pid, long base, long orig)
{
    long start = data_start(pid, base);
    long p;
    int chunks = 0, found = 0;

    if (!start) start = base;
    log_line("vib:   data starts at %#lx, scanning %lu MB",
             (unsigned long)start, (unsigned long)(VIB_SCAN_WINDOW >> 20));
    for (p = start; p < start + VIB_SCAN_WINDOW; p += VIB_CHUNK, chunks++) {
        int prot = kernel_get_vmem_protection(pid, p, 1);
        size_t off;

        if (prot < 0) continue;
        if (prot & PROT_EXEC) continue;
        if (kernel_proc_copyout(pid, p, g_chunk, VIB_CHUNK) != 0) continue;
        for (off = 0; off + 8 <= VIB_CHUNK; off += 8) {
            uint64_t v;
            memcpy(&v, g_chunk + off, 8);
            if (v != (uint64_t)orig) continue;
            got_hit(pid, p + (long)off, orig);
            found++;
        }
        if (found >= 6) break;
    }
    if (!found)
        log_line("vib:   data scan: %d chunk(s), nothing", chunks);
    return found;
}


/* The kernel's module object layout is not the one in the private header
 * this file copied, so measure it: kernel_dynlib_obj() fills a raw copy and
 * the public getters say which 8-byte field holds which value. */
static int g_off_mapbase = -1, g_off_mapsize = -1, g_off_path = -1;

static void calibrate_module(pid_t pid, uint32_t h)
{
    unsigned long mapbase;
    char path[256] = "";
    static unsigned char buf[0x800];
    int off;

    mapbase = (unsigned long)kernel_dynlib_mapbase_addr(pid, h);
    if (kernel_dynlib_path(pid, h, path, sizeof path) != 0) path[0] = '\0';
    if (!mapbase) return;
    memset(buf, 0, sizeof buf);
    if (kernel_dynlib_obj(pid, h, (dynlib_obj_t *)buf) != 0) {
        log_line("vib: cannot read a module object (errno %d)", errno);
        return;
    }
    for (off = 0; off + 8 <= (int)sizeof buf; off += 8) {
        unsigned long v;

        memcpy(&v, buf + off, 8);
        if (v == mapbase && g_off_mapbase < 0) g_off_mapbase = off;
        if (path[0] && g_off_path < 0 && v && (v >> 48) == 0xffff) {
            char tmp[256];

            memset(tmp, 0, sizeof tmp);
            if (kernel_copyout(v, tmp, sizeof tmp - 1) == 0 &&
                strncmp(tmp, path, 64) == 0)
                g_off_path = off;
        }
    }
    if (g_off_mapbase >= 0) g_off_mapsize = g_off_mapbase + 8;
    log_line("vib: module layout: mapbase@%#x mapsize@%#x path@%#x",
             g_off_mapbase, g_off_mapsize, g_off_path);
}


/* A zero writable page close to the GOT slot, in the game's own module: the
 * page to borrow for the stub and the mailbox. */
static long find_zero_page_near(pid_t pid, long at)
{
    long base = at & ~(long)(VIB_PAGE - 1);
    long d;

    for (d = 0; d <= 0x1000000; d += VIB_PAGE) {
        long cand[2];
        int k;

        cand[0] = base - d;
        cand[1] = base + d;
        for (k = 0; k < 2; k++) {
            long p = cand[k];
            int prot, i;

            if (p <= 0 || (k == 0 && d == 0)) continue;
            for (i = 0; i < g_used_n; i++) if (g_used[i] == p) break;
            if (i < g_used_n) continue;
            prot = kernel_get_vmem_protection(pid, p, 1);
            if (prot < 0 || !(prot & PROT_WRITE) || (prot & PROT_EXEC)) continue;
            if (kernel_proc_copyout(pid, p, g_page, 64) != 0) continue;
            for (i = 0; i < 64; i++) if (g_page[i]) break;
            if (i != 64) continue;
            log_line("vib:   cave page %#lx (next to the GOT)", p);
            if (g_used_n < 16) g_used[g_used_n++] = p;
            return p;
        }
    }
    return 0;
}

/* Look for the function pointer in one module's data pages. */
static int scan_module_range(pid_t pid, long base, long size, long orig)
{
    long p, end = base + size;
    int found = 0;

    if (base <= 0 || size <= 0 || size > 0x20000000) return 0;
    if (!is_game_process(pid)) return 0;   /* not the game: leave it alone */
    for (p = base; p < end; p += VIB_CHUNK) {
        size_t n = (size_t)(end - p < VIB_CHUNK ? end - p : VIB_CHUNK);
        size_t off;
        int prot = kernel_get_vmem_protection(pid, p, 1);

        if (prot < 0) continue;
        if (prot & PROT_EXEC) continue;
        if (kernel_proc_copyout(pid, p, g_chunk, n) != 0) continue;
        for (off = 0; off + 8 <= n; off += 8) {
            unsigned long v;

            memcpy(&v, g_chunk + off, 8);
            if (v == (unsigned long)orig) {
                got_hit(pid, p + (long)off, orig);
                if (g_mode == VIB_ON) {
                    long cave = find_zero_page_near(pid, p + (long)off);
                    if (cave) vibhook_install(pid, p + (long)off, orig, cave);
                }
                found++;
                continue;
            }
            if (pid == g_target_pid && g_mode == VIB_ON &&
                (v == (unsigned long)g_open_addr || v == (unsigned long)g_get_addr)) {
                const char *tag = (v == (unsigned long)g_open_addr)
                                      ? "scePadOpen" : "scePadGetHandle";
                long cave = find_zero_page_near(pid, p + (long)off);
                if (cave) vibhook_install_log(pid, p + (long)off, (long)v, cave, tag);
                found++;
                continue;
            }
            if (pid == g_target_pid && g_mode == VIB_ON &&
                v == (unsigned long)g_read_addr) {
                long cave = find_zero_page_near(pid, p + (long)off);
                if (cave) vibhook_install_read(pid, p + (long)off, (long)v, cave);
                found++;
            }
        }
        if (found >= 6) break;
    }
    return found;
}

/* Offsets inside the kernel's module object and its dynamic section. The
 * object ones were confirmed at runtime (mapbase@0x30, mapsize@0x38). */
#define OBJ_DYNSEC   0x148
#define DYN_SYMTAB   0x28
#define DYN_SYMTABSZ 0x30
#define DYN_STRTAB   0x38
#define DYN_STRTABSZ 0x40
#define DYN_PLTRELA  0x48
#define DYN_PLTRELSZ 0x50


/* A candidate dynamic-section pointer is accepted only if its fields look
 * like a real one: kernel pointers, sane sizes, and a string table that
 * starts with the usual NUL byte. */
static int dynsec_ok(pid_t pid, unsigned long d)
{
    unsigned char ds[0x80];
    unsigned long symtab, symtabsz, strtab, strtabsz, pltrela, pltrelsz;
    unsigned char first;

    if (!d || (d >> 48) != 0xffff) return 0;
    if (kernel_copyout(d, ds, sizeof ds) != 0) return 0;
    memcpy(&symtab, ds + DYN_SYMTAB, 8);
    memcpy(&symtabsz, ds + DYN_SYMTABSZ, 8);
    memcpy(&strtab, ds + DYN_STRTAB, 8);
    memcpy(&strtabsz, ds + DYN_STRTABSZ, 8);
    memcpy(&pltrela, ds + DYN_PLTRELA, 8);
    memcpy(&pltrelsz, ds + DYN_PLTRELSZ, 8);
    if (!symtab || !strtab || !pltrela) return 0;
    if ((symtab >> 48) != 0xffff || (strtab >> 48) != 0xffff ||
        (pltrela >> 48) != 0xffff)
        return 0;
    if (symtabsz == 0 || symtabsz % 24 || symtabsz > 0x100000) return 0;
    if (strtabsz == 0 || strtabsz > 0x40000) return 0;
    if (pltrelsz == 0 || pltrelsz % 24 || pltrelsz > 0x100000) return 0;
    if (kernel_copyout(strtab, &first, 1) != 0 || first != 0) return 0;
    return 1;
}

static void discover_dynsec(pid_t pid, const unsigned char *raw, int size)
{
    int off;

    for (off = 0x40; off + 8 <= size; off += 8) {
        unsigned long cand;

        memcpy(&cand, raw + off, 8);
        if (!dynsec_ok(pid, cand)) continue;
        g_off_dynsec = off;
        log_line("vib: dynsec offset %#x (candidate %#lx)", off, cand);
        return;
    }
    log_line("vib: dynsec offset not found in the module object");
}

/* Look through one module's PLT relocations, matching the symbol NID. */
static int scan_relocs_nid(pid_t pid, long mapbase, long dynsec)
{
    unsigned char ds[0x80], rel[24], sym[24];
    unsigned long symtab = 0, symtabsz = 0, strtab = 0, strtabsz = 0;
    unsigned long pltrela = 0, pltrelsz = 0;
    unsigned long i, n;
    int hits = 0;

    if (!dynsec || ((unsigned long)dynsec >> 48) != 0xffff) {
        if (g_verbose && g_reloc_logs < 5) {
            g_reloc_logs++;
            log_line("vib:   reloc skip: dynsec %#lx", (unsigned long)dynsec);
        }
        return 0;
    }
    {
        int rc = kernel_copyout(dynsec, ds, sizeof ds);

        if (g_verbose && g_reloc_logs < 5) {
            g_reloc_logs++;
            log_line("vib:   reloc scan base %#lx dynsec %#lx rc %d",
                     mapbase, (unsigned long)dynsec, rc);
        }
        if (rc != 0) return 0;
    }
    memcpy(&symtab, ds + DYN_SYMTAB, 8);
    memcpy(&symtabsz, ds + DYN_SYMTABSZ, 8);
    memcpy(&strtab, ds + DYN_STRTAB, 8);
    memcpy(&strtabsz, ds + DYN_STRTABSZ, 8);
    memcpy(&pltrela, ds + DYN_PLTRELA, 8);
    memcpy(&pltrelsz, ds + DYN_PLTRELSZ, 8);

    if (g_verbose && g_reloc_logs < 3) {
        g_reloc_logs++;
        log_line("vib:   dynsec %#lx symtab %#lx/%lu strtab %#lx/%lu plt %#lx/%lu",
                 (unsigned long)dynsec, symtab, symtabsz, strtab, strtabsz,
                 pltrela, pltrelsz);
    }
    if (!symtab || !strtab || !pltrela || !symtabsz || !strtabsz) return 0;
    if (symtabsz > 0x100000 || strtabsz > 0x40000 || pltrelsz % 24 ||
        pltrelsz == 0 || pltrelsz > 0x100000)
        return 0;

    n = pltrelsz / 24;
    for (i = 0; i < n; i++) {
        unsigned long off = 0, info = 0, cur = 0;
        unsigned symidx, st_name;
        unsigned type;
        char name[16];
        long slot, cave;

        if (kernel_copyout(pltrela + i * 24, rel, sizeof rel) != 0) break;
        memcpy(&off, rel, 8);
        memcpy(&info, rel + 8, 8);
        type = (unsigned)(info & 0xffffffffu);
        if (type != R_X86_64_JUMP_SLOT) continue;
        symidx = (unsigned)(info >> 32);
        if (symidx * 24 + 24 > symtabsz) continue;
        if (kernel_copyout(symtab + (unsigned long)symidx * 24, sym, sizeof sym) != 0) continue;
        memcpy(&st_name, sym, 4);
        if (st_name >= strtabsz) continue;
        memset(name, 0, sizeof name);
        if (kernel_copyout(strtab + st_name, name, 11) != 0) continue;
        name[11] = 0;

        if (memcmp(name, g_nid_setvib, 11) && memcmp(name, g_nid_read, 11) &&
            memcmp(name, g_nid_read2, 11))
            continue;
        slot = mapbase + (long)off;
        if (kernel_proc_copyout(pid, slot, &cur, sizeof cur) != 0 || !cur) continue;
        if (g_mode != VIB_ON) continue;
        {
            int attempt, ok = 0;

            for (attempt = 0; attempt < 4 && !ok; attempt++) {
                cave = find_zero_page_near(pid, slot);
                if (!cave) {
                    log_line("vib:   no cave page for slot %#lx", slot);
                    break;
                }
                if (!memcmp(name, g_nid_setvib, 11))
                    ok = vibhook_install(pid, slot, (long)cur, cave);
                else
                    ok = vibhook_install_read(pid, slot, (long)cur, cave);
            }
            if (ok) {
                log_line("vib:   %s slot at %#lx", name, slot);
                log_user_handles();
                hits++;
            }
        }
    }
    return hits;
}

/* Walk the process's module list. For a game (comm "eboot.bin") every
 * module's PLT relocations are matched against the two NIDs. */
static int modules_probe(pid_t pid, long orig)
{
    intptr_t proc = (intptr_t)kernel_get_proc(pid);
    unsigned long node = 0;
    char name[32];
    int nmod = 0, hits = 0, log_all;

    if (!proc || g_off_mapbase < 0) return -1;
    if (kernel_copyout(proc + PROC_MODULES_OFF, &node, sizeof node) != 0) return -1;
    proc_name(pid, name, sizeof name);
    log_all = strcmp(name, "eboot.bin") == 0;
    (void)orig;

    while (node && nmod < 200 && (node >> 48) == 0xffff) {
        unsigned char raw[0x800];
        unsigned long next = 0, mapbase = 0, mapsize = 0, pathptr = 0, dynsec = 0;
        char path[256] = "?";

        if (kernel_copyout(node, &next, sizeof next) != 0 || !next) break;
        if ((next >> 48) != 0xffff) break;
        if (kernel_copyout(next, raw, sizeof raw) != 0) break;
        memcpy(&mapbase, raw + g_off_mapbase, 8);
        if (g_off_mapsize >= 0) memcpy(&mapsize, raw + g_off_mapsize, 8);
        if (g_off_path >= 0) memcpy(&pathptr, raw + g_off_path, 8);
        if (g_off_dynsec < 0 && log_all) discover_dynsec(pid, raw, (int)sizeof raw);
        if (g_off_dynsec >= 0) memcpy(&dynsec, raw + g_off_dynsec, 8);
        if (pathptr && (pathptr >> 48) == 0xffff &&
            kernel_copyout(pathptr, path, sizeof path) == 0)
            path[sizeof path - 1] = 0;

        if ((mapbase >> 48) == 0xffff || mapsize > 0x20000000) {
            log_line("vib:   bad module node %#lx+%#lx, stopping", mapbase, mapsize);
            break;
        }
        if (g_verbose && log_all && nmod < 32)
            log_line("vib:   mod %#lx+%#lx %s", mapbase, mapsize, path);
        if (log_all && mapbase)
            hits += scan_relocs_nid(pid, (long)mapbase, (long)dynsec);
        node = next;
        nmod++;
    }
    log_line("vib:   %d module(s), %d NID match(es)", nmod, hits);
    return hits;
}

/* Resolve the function, then look for its GOT slot in eboot. */
static int got_probe(pid_t pid, long orig)
{
    uint32_t eh = 0;
    long ebase;
    int n;

    g_got_count = 0;
    n = modules_probe(pid, orig);
    if (n < 0) {
        if (kernel_dynlib_handle(pid, "eboot.bin", &eh) != 0) {
            log_line("vib:   no eboot.bin module");
            return 0;
        }
        ebase = (long)kernel_dynlib_mapbase_addr(pid, eh);
        if (ebase <= 0) return 0;
        n = got_from_scan(pid, ebase, orig);
    }
    log_line("vib:   GOT: %d slot(s) point at scePadSetVibration", n);
    return n;
}

/* p_comm is a fixed field of struct proc, but its offset is not in the SDK.
 * Find it once by looking for this process's own name inside its proc. */
static void calibrate_comm(void)
{
    static const char *const names[] = { "anypad", "init" };
    static const pid_t pids[] = { -1, 1 };
    int i;

    for (i = 0; i < 2 && g_comm_off < 0; i++) {
        pid_t pid = pids[i] < 0 ? getpid() : pids[i];
        intptr_t proc = (intptr_t)kernel_get_proc(pid);
        unsigned char buf[0x800];
        size_t off, n = strlen(names[i]) + 1;

        if (!proc) continue;
        if (kernel_copyout(proc, buf, sizeof buf) != 0) continue;
        for (off = 0x40; off + n <= sizeof buf; off++) {
            if (buf[off] == (unsigned char)names[i][0] &&
                memcmp(buf + off, names[i], n) == 0) {
                g_comm_off = (int)off;
                break;
            }
        }
    }
    log_line("vib: process name offset %s (%d)", g_comm_off > 0 ? "found" : "unknown",
             g_comm_off);
}

static void proc_name(pid_t pid, char *out, size_t size)
{
    intptr_t proc;
    char buf[24];
    char *p;

    snprintf(out, size, "?");
    if (g_comm_off < 0) return;
    if (!(proc = (intptr_t)kernel_get_proc(pid))) return;
    if (kernel_copyout(proc + g_comm_off, buf, sizeof buf - 1) != 0) return;
    buf[sizeof buf - 1] = '\0';
    for (p = buf; *p; p++) {
        if (!isprint((unsigned char)*p)) { *p = '\0'; break; }
    }
    if (buf[0]) snprintf(out, size, "%s", buf);
}

/* ---- one process ---------------------------------------------------------- */

/* Full look: everything, once per process (and again if the GOT was empty). */
static int probe_full(pid_t pid)
{
    uint32_t h = 0;
    long base, addr;
    unsigned char code[32];
    char hexbuf[3 * sizeof code + 1];
    int e, prot;

    if (kernel_dynlib_handle(pid, "libScePad.sprx", &h) != 0) {
        if (g_no_pad_logged++ < 3)
            log_line("vib: pid %d: no libScePad (errno %d)", (int)pid, errno);
        return -1;
    }
    base = (long)kernel_dynlib_mapbase_addr(pid, h);
    addr = (long)kernel_dynlib_dlsym(pid, h, "scePadSetVibration");
    {
        char path[256] = "";
        if (kernel_dynlib_path(pid, h, path, sizeof path) == 0)
            log_line("vib: pid %d libScePad %s", (int)pid, path);
    }
    {
        char name[32];
        proc_name(pid, name, sizeof name);
        log_line("vib: pid %d (%s) libScePad handle %#x base %#lx", (int)pid, name,
                 (unsigned)h, (unsigned long)base);
    }
    if (addr <= 0x10000) {
        log_line("vib:   scePadSetVibration not resolved (%#lx, errno %d)",
                 (unsigned long)addr, errno);
        return -1;
    }

    if (g_off_mapbase < 0) calibrate_module(pid, h);
    g_target_pid = pid;
    g_open_addr = 0;
    g_get_addr = 0;
    g_read_addr = 0;
    if (g_mode == VIB_ON) {
        g_open_addr = (long)kernel_dynlib_dlsym(pid, h, "scePadOpen");
        g_get_addr = (long)kernel_dynlib_dlsym(pid, h, "scePadGetHandle");
        g_read_addr = (long)kernel_dynlib_dlsym(pid, h, "scePadReadState");
        if (g_open_addr <= 0x10000) g_open_addr = 0;
        if (g_get_addr <= 0x10000) g_get_addr = 0;
        if (g_read_addr <= 0x10000) g_read_addr = 0;
    }
    e = kernel_proc_copyout(pid, addr, code, sizeof code);
    prot = kernel_get_vmem_protection(pid, addr, 16);
    log_line("vib:   entry %#lx prot %#x read %s", (unsigned long)addr, prot,
             e == 0 ? "ok" : "FAILED");
    if (e == 0) {
        dump_hex(hexbuf, code, (int)sizeof code);
        log_line("vib:   bytes %s", hexbuf);
    }

    find_code_cave(pid, addr);
    g_cave_page = find_mailbox_page(pid, base);
    g_cave_pid = pid;
    return got_probe(pid, addr);
}

/* Cheap look, for a process whose GOT was still empty last time. */
static int probe_got_only(pid_t pid)
{
    uint32_t h = 0;
    long addr;

    if (kernel_dynlib_handle(pid, "libScePad.sprx", &h) != 0) return -1;
    addr = (long)kernel_dynlib_dlsym(pid, h, "scePadSetVibration");
    if (addr <= 0x10000) return -1;
    log_line("vib: pid %d: re-checking its GOT", (int)pid);
    return got_probe(pid, addr);
}


/* The game's main module is /app0/eboot.bin; the system's own eboot.bin
 * lives under /system, and must not trigger a refresh. */
/* A game's main module is large (tens of MB); the system's own eboot.bin
 * files are a few MB. That is what tells them apart. */
static int is_game_process(pid_t pid)
{
    uint32_t h = 0;
    unsigned char buf[0x800];
    unsigned long mapsize = 0;

    char nm[32];

    if (g_off_mapsize < 0) return 0;
    proc_name(pid, nm, sizeof nm);
    if (strncmp(nm, "Sce", 3) == 0) return 0;
    if (kernel_dynlib_handle(pid, "eboot.bin", &h) != 0) return 0;
    memset(buf, 0, sizeof buf);
    if (kernel_dynlib_obj(pid, h, (dynlib_obj_t *)buf) != 0) return 0;
    memcpy(&mapsize, buf + g_off_mapsize, 8);
    return mapsize >= 0x1000000UL;
}


/* libScePad may hand out the same handle value in every process. If it does,
 * this maps account -> handle directly and the game's handles become known. */
static void log_user_handles(void)
{
    static int done;
    int32_t list[4] = { -1, -1, -1, -1 };
    int i;

    if (done) return;
    done = 1;
    if (!p_sceUserServiceGetLoginUserIdList || !p_scePadGetHandle) return;
    if (p_sceUserServiceGetLoginUserIdList(list) != 0) return;
    for (i = 0; i < 4; i++) {
        int32_t h;

        if (list[i] == -1 || list[i] == 0) continue;
        h = p_scePadGetHandle(list[i], 0, 0);
        log_line("vib: user %#x -> pad handle %#x", (unsigned)list[i], (unsigned)h);
    }
}

/* ---- process list ---------------------------------------------------------- */

/* Walk the kernel's process list. sysctl(KERN_PROC) answers ENOENT on this
 * firmware, but allproc and the pid offset inside struct proc are known. */
/* Walk the kernel's process list twice: new processes first, then the ones
 * whose GOT was empty and are due for another look. sysctl(KERN_PROC) is
 * ENOENT on this firmware, but allproc and the pid offset are known. */
static void scan(long now)
{
    intptr_t addr = 0, head = 0;
    pid_t fresh[96];
    intptr_t fresh_proc[96];
    intptr_t fresh_mod[96];
    int nfresh = 0, i, walked = 0, probes = 0, retries = 0, found = 0;

    if (!KERNEL_ADDRESS_ALLPROC) {
        log_line("vib: allproc address is not set for this firmware");
        return;
    }
    if (kernel_copyout(KERNEL_ADDRESS_ALLPROC, &head, sizeof head) != 0) {
        log_line("vib: cannot read allproc (errno %d)", errno);
        return;
    }

    addr = head;
    while (addr && walked < 512) {
        int pid = 0;
        intptr_t next = 0;
        intptr_t modhead = 0;

        if (kernel_copyout(addr + KERNEL_OFFSET_PROC_P_PID, &pid, sizeof pid) != 0) break;
        if (kernel_copyout(addr, &next, sizeof next) != 0) break;
        kernel_copyout(addr + PROC_MODULES_OFF, &modhead, sizeof modhead);
        walked++;
        if (pid > 0 && pid != getpid() && nfresh < 96) {
            fresh[nfresh] = pid;
            fresh_proc[nfresh] = addr;
            fresh_mod[nfresh] = modhead;
            nfresh++;
        }
        addr = next;
    }

    for (i = 0; i < nfresh && probes < VIB_FRESH_MAX; i++) {
        vrec *r = rec_get(fresh[i], fresh_proc[i], fresh_mod[i]);

        if (!r) continue;
        if (r->tries != 0 && !(r->next && now >= r->next)) continue;
        probes++;
        r->tries++;
        r->hits = (r->tries > 1) ? probe_got_only(fresh[i]) : probe_full(fresh[i]);
        r->next = (r->hits <= 0) ? now + VIB_RETRY_MS : 0;
        if (r->hits > 0) found++;
        if (!g_game_refreshed && is_game_process(fresh[i])) {
            g_game_refreshed = 1;
            log_line("vib: game pid %d started, refreshing the virtual pads",
                     (int)fresh[i]);
            vpad_cycle_all();
        }
    }

    addr = head;
    walked = 0;
    while (addr && walked < 512 && retries < VIB_RETRY_MAX) {
        int pid = 0;
        intptr_t next = 0;
        vrec *r;

        if (kernel_copyout(addr + KERNEL_OFFSET_PROC_P_PID, &pid, sizeof pid) != 0) break;
        if (kernel_copyout(addr, &next, sizeof next) != 0) break;
        walked++;
        intptr_t mh = 0;

        kernel_copyout(addr + PROC_MODULES_OFF, &mh, sizeof mh);
        r = rec_get(pid, addr, mh);
        if (r && r->tries != 0 && r->next && now >= r->next) {
            retries++;
            r->tries++;
            r->hits = probe_got_only(pid);
            r->next = (r->hits <= 0) ? now + VIB_RETRY_MS : 0;
            if (r->hits > 0) found++;
        }
        addr = next;
    }

    if (g_verbose)
        log_line("vib: scan done: %d walked, %d new, %d re-checked, %d hits",
                 walked, probes, retries, found);
}

/* ---- entry points ---------------------------------------------------------- */

static void read_mode(void)
{
    FILE *f = fopen(VIB_MODE_PATH, "r");
    char line[32];

    if (!f) return;                     /* no file: dry-run */
    if (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strcmp(line, "off") == 0) {
            g_mode = VIB_OFF;
        } else if (strcmp(line, "dryrun") == 0 || strcmp(line, "dry-run") == 0) {
            g_mode = VIB_DRY;
        }
    }
    fclose(f);
}

void vib_init(void)
{
    read_mode();
    g_verbose = access("/data/anypad/vib_debug", F_OK) == 0;
    calibrate_comm();
    g_next_scan = now_ms() + VIB_SCAN_DELAY_MS;
    nid_encode("scePadSetVibration", g_nid_setvib);
    nid_encode("scePadReadState", g_nid_read);
    nid_encode("scePadRead", g_nid_read2);
    if (g_verbose)
        log_line("vib: nid %s / %s / %s", g_nid_setvib, g_nid_read, g_nid_read2);
    log_line("vib: mode %s%s", g_mode == VIB_OFF ? "off" : (g_mode == VIB_DRY ? "dry-run" : "hook"),
             g_verbose ? ", verbose" : "");
}

void vib_poll(long now)
{
    vibhook_poll(now);
    if (g_mode == VIB_OFF) return;
    if (now < g_next_scan) return;
    g_next_scan = now + VIB_SCAN_EVERY_MS;
    scan(now);
}
