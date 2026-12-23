/* Malum Q8B UEFI loader (BOOTAA64.EFI).
 *
 * Without \malum\bundle.bin on the boot volume it only probes: it prints the bring-up gates (G1-G5, G8-G11 of
 * docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md), the memory map and GOP mode,
 * writes \malum\probe.txt and \malum\fw.dtb, and returns to the firmware. Nothing is changed on the
 * board.
 *
 * With a bundle it validates it, reserves the managed range at an aligned address, copies the
 * segments, applies fixups, writes \malum\boot.txt, exits boot services, cleans the caches to PoC and
 * enters the EL2 stub with the MMU off (mq8b_enter_stub, efi_jump.S).
 */
#include "efi.h"
#include "efi_out.h"
#include "efi_gop.h"
#include "efi_pci.h"
#include "efi_rproc.h"
#include "q8b_abi.h"
#include "q8b_gunyah.h"
#include "q8b_layout.h"

void mq8b_enter_stub(uint64_t entry_pa, uint64_t handoff_pa) __attribute__((noreturn));

static const efi_guid kLoadedImageGuid = {
    0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const efi_guid kSimpleFsGuid = {
    0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const efi_guid kFileInfoGuid = {
    0x09576e92, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const efi_guid kDtbTableGuid = {
    0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}};

#define MAX_REGIONS 512U
#define MAX_DTB_BYTES (4U << 20)
#define MAX_NVME 8U
#define MAX_RESERVED 128U

static struct mq8b_region g_regions[MAX_REGIONS];

struct cpu_ids {
    uint64_t current_el, midr, mpidr, mmfr0, isar0, isar1, isar2, pfr0, pfr1, cntfrq;
};

static void read_cpu_ids(struct cpu_ids *c) {
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(c->current_el));
    __asm__ volatile("mrs %0, midr_el1" : "=r"(c->midr));
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(c->mpidr));
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(c->mmfr0));
    __asm__ volatile("mrs %0, id_aa64isar0_el1" : "=r"(c->isar0));
    __asm__ volatile("mrs %0, id_aa64isar1_el1" : "=r"(c->isar1));
    __asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(c->pfr0));
    __asm__ volatile("mrs %0, id_aa64pfr1_el1" : "=r"(c->pfr1));
    __asm__ volatile("mrs %0, S3_0_C0_C6_2" : "=r"(c->isar2)); /* ID_AA64ISAR2_EL1 */
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(c->cntfrq));
    c->current_el = (c->current_el >> 2) & 3;
}

static int tgran16_supported(const struct cpu_ids *c) {
    uint64_t t = (c->mmfr0 >> 20) & 0xf; /* 0: absent, 1: 16 KiB, 2: 16 KiB with 52-bit addresses */
    return t == 1 || t == 2;
}

/* Gates G1-G4 for the boot CPU only; the other cluster is checked when SMP comes up (Stage 2). */
static void report_cpu_gates(const struct cpu_ids *c) {
    out_kv("[Q8B] boot CPU MIDR=", c->midr);
    out_kv(" MPIDR=", c->mpidr);
    out("\n[Q8B] G1 CurrentEL=");
    out_dec(c->current_el);
    out(c->current_el == 2   ? " PASS\n"
        : c->current_el == 1 ? " (EL1 under the firmware's hypervisor: it hands over EL2 at ExitBootServices with BIOS"
                               " Hypervisor Override = Enabled; checked again there)\n"
                             : " FAIL\n");
    out_kv("[Q8B] G2 ID_AA64MMFR0_EL1=", c->mmfr0);
    out(" TGran16=");
    out_dec((c->mmfr0 >> 20) & 0xf);
    out(tgran16_supported(c) ? " PASS\n" : " FAIL (no 16 KiB granule)\n");
    uint64_t apa = (c->isar1 >> 4) & 0xf, api = (c->isar1 >> 8) & 0xf;
    uint64_t gpa = (c->isar1 >> 24) & 0xf, gpi = (c->isar1 >> 28) & 0xf, apa3 = (c->isar2 >> 12) & 0xf;
    out_kv("[Q8B] G3 ID_AA64ISAR1_EL1=", c->isar1);
    out_kv(" ISAR2=", c->isar2);
    out((apa | api | gpa | gpi | apa3) ? " FEAT_PAuth present (review EL0 PAC path)\n" : " no FEAT_PAuth\n");
    /* What the x86-64 translator (Rosetta 2) needs and malum-xlate emulates on cores without it (the Pi 5's A76):
     * FlagM/FlagM2 = ISAR0.TS [55:52], FRINTTS = ISAR1.FRINTTS [35:32], FJCVTZS = ISAR1.JSCVT [15:12],
     * RCpc = ISAR1.LRCPC [23:20]; LSE atomics = ISAR0.Atomic [23:20]. Report only: nothing depends on it yet. */
    out_kv("[Q8B] CPU features ISAR0=", c->isar0);
    out_kv(" PFR0=", c->pfr0);
    out_kv(" PFR1=", c->pfr1);
    out(" FlagM=");
    out_dec((c->isar0 >> 52) & 0xf);
    out(" FRINTTS=");
    out_dec((c->isar1 >> 32) & 0xf);
    out(" JSCVT=");
    out_dec((c->isar1 >> 12) & 0xf);
    out(" LRCPC=");
    out_dec((c->isar1 >> 20) & 0xf);
    out(" LSE=");
    out_dec((c->isar0 >> 20) & 0xf);
    out("\n");
    out("[Q8B] G4 CNTFRQ_EL0=");
    out_dec(c->cntfrq);
    out(" Hz\n");
}

static const char *memory_type_name(uint32_t t) {
    static const char *const names[] = {"Reserved", "LoaderCode", "LoaderData",   "BSCode",   "BSData",
                                        "RTCode",   "RTData",     "Conventional", "Unusable", "ACPIReclaim",
                                        "ACPINVS",  "MMIO",       "MMIOPort",     "PalCode",  "Persistent"};
    return t < sizeof(names) / sizeof(names[0]) ? names[t] : "Other";
}

/* Fetches the memory map into a pool buffer with headroom for the allocations that follow. */
static efi_status get_memory_map(efi_memory_descriptor **map, uint64_t *map_size, uint64_t *capacity,
                                 uint64_t *map_key, uint64_t *desc_size) {
    uint32_t version;
    uint64_t size = 0;
    *map = 0;
    efi_status st = g_bs->get_memory_map(&size, 0, map_key, desc_size, &version);
    if (st != EFI_BUFFER_TOO_SMALL) return st == EFI_SUCCESS ? EFI_ABORTED : st;
    for (int attempt = 0; attempt < 4; ++attempt) {
        *capacity = size + 16 * *desc_size;
        st = g_bs->allocate_pool(EFI_LOADER_DATA, *capacity, (void **)map);
        if (st) return st;
        size = *capacity;
        st = g_bs->get_memory_map(&size, *map, map_key, desc_size, &version);
        if (st == EFI_SUCCESS) {
            *map_size = size;
            return EFI_SUCCESS;
        }
        g_bs->free_pool(*map);
        *map = 0;
        if (st != EFI_BUFFER_TOO_SMALL) return st;
    }
    return st;
}

#define DESC_AT(map, ds, i) ((efi_memory_descriptor *)((uint8_t *)(map) + (uint64_t)(i) * (ds)))

/* Conventional memory as merged regions in g_regions; returns the count, or 0 if the map does not fit. */
static size_t collect_regions(efi_memory_descriptor *map, uint64_t map_size, uint64_t desc_size, int print) {
    size_t n = 0;
    for (uint64_t i = 0; i < map_size / desc_size; ++i) {
        efi_memory_descriptor *d = DESC_AT(map, desc_size, i);
        if (print) {
            out("[Q8B]   ");
            out_hex(d->physical_start);
            out_kv(" pages=", d->number_of_pages);
            out_kv(" attr=", d->attribute);
            out(" ");
            out(memory_type_name(d->type));
            out("\n");
        }
        if (d->type != EFI_CONVENTIONAL_MEMORY || d->number_of_pages > (UINT64_MAX >> 12)) continue;
        uint64_t start = d->physical_start, size = d->number_of_pages << 12;
#ifdef MQ8B_TEST_MIN_PHYS
        /* QEMU test hook (qemu_xnu.py --min-phys): place above an address, as the Q8B's DRAM layout does.
         * Board builds never define it. */
        if (start + size <= MQ8B_TEST_MIN_PHYS) continue;
        if (start < MQ8B_TEST_MIN_PHYS) {
            size -= MQ8B_TEST_MIN_PHYS - start;
            start = MQ8B_TEST_MIN_PHYS;
        }
#endif
        if (n == MAX_REGIONS) {
            out("[Q8B] ERROR: more conventional regions than the loader can track\n");
            return 0;
        }
        g_regions[n].start = start;
        g_regions[n].size = size;
        ++n;
    }
    return mq8b_merge_regions(g_regions, n);
}

static efi_file *open_boot_volume(efi_handle image) {
    efi_loaded_image *li;
    efi_simple_file_system *fs;
    efi_file *root;
    efi_status st = g_bs->handle_protocol(image, &kLoadedImageGuid, (void **)&li);
    if (st) return out_status("LoadedImage", st), (efi_file *)0;
    st = g_bs->handle_protocol(li->device_handle, &kSimpleFsGuid, (void **)&fs);
    if (st) return out_status("SimpleFileSystem on the boot device", st), (efi_file *)0;
    st = fs->open_volume(fs, &root);
    if (st) return out_status("OpenVolume", st), (efi_file *)0;
    return root;
}

/* Reads a whole file into a pool buffer. EFI_NOT_FOUND is returned silently. */
static efi_status read_file(efi_file *root, const char16 *name, uint8_t **data, uint64_t *size) {
    efi_file *f;
    efi_status st = root->open(root, &f, name, EFI_FILE_MODE_READ, 0);
    if (st) return st;
    uint64_t info_size = 0;
    efi_file_info *info = 0;
    st = f->get_info(f, &kFileInfoGuid, &info_size, 0);
    if (st == EFI_BUFFER_TOO_SMALL && !(st = g_bs->allocate_pool(EFI_LOADER_DATA, info_size, (void **)&info)))
        st = f->get_info(f, &kFileInfoGuid, &info_size, info);
    if (!st) {
        *size = info->file_size;
        st = g_bs->allocate_pool(EFI_LOADER_DATA, *size ? *size : 1, (void **)data);
    }
    if (info) g_bs->free_pool(info);
    if (!st) {
        uint64_t got = *size;
        st = f->read(f, &got, *data);
        if (!st && got != *size) st = EFI_ABORTED;
        if (st) g_bs->free_pool(*data);
    }
    f->close(f);
    return st;
}

/* \malum\trial.bin is started once: it is deleted before it runs, so that a build that hangs or resets the board
 * leaves the next start to bundle.bin. If it cannot be deleted it is not started. */
static efi_status read_bundle(efi_file *root, uint8_t **data, uint64_t *size) {
    static const char16 kTrial[] = u"\\malum\\trial.bin";
    efi_file *f;
    if (read_file(root, kTrial, data, size) == EFI_SUCCESS) {
        if (root->open(root, &f, kTrial, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0) == EFI_SUCCESS)
            f->delete_file(f);
        if (root->open(root, &f, kTrial, EFI_FILE_MODE_READ, 0) == EFI_NOT_FOUND) {
            out("[Q8B] trial bundle: started this once, then bundle.bin again\n");
            return EFI_SUCCESS;
        }
        out("[Q8B] trial bundle: could not be deleted, not started\n");
        g_bs->free_pool(*data);
    }
    return read_file(root, u"\\malum\\bundle.bin", data, size);
}

static efi_status write_file(efi_file *root, const char16 *name, const void *data, uint64_t size) {
    efi_file *f;
    if (root->open(root, &f, name, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0) == EFI_SUCCESS)
        f->delete_file(f); /* recreate so no stale tail survives a shorter write */
    efi_status st =
        root->open(root, &f, name, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
    if (st) return st;
    uint64_t n = size;
    st = f->write(f, &n, data);
    if (!st && n != size) st = EFI_ABORTED;
    efi_status close_st = f->close(f);
    return st ? st : close_st;
}

static void ensure_malum_dir(efi_file *root) {
    efi_file *d;
    if (root->open(root, &d, u"\\malum", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                   0x10 /* EFI_FILE_DIRECTORY */) == EFI_SUCCESS)
        d->close(d);
}

static void save_log(efi_file *root, const char16 *name) {
    efi_status st = write_file(root, name, g_log, g_log_len);
    if (st) out_status("writing the log file", st);
}

/* EFI_RUNTIME_SERVICES.GetTime (the first function after the 24-byte table header) in UTC seconds, 0 without a clock.
 * macOS gets it as a PL031 (q8b_dt.py): without any clock it waits for one at boot, and its date is 1970. */
static uint64_t firmware_time(void) {
    typedef efi_status (*get_time_fn)(uint8_t *time, void *capabilities);
    uint8_t t[16] = {0};
    const efi_status st = (*(const get_time_fn *)((const uint8_t *)g_st->runtime_services + 24))(t, 0);
    const uint64_t s = st ? 0 : mq8b_unix_time(t);
    out("[Q8B] firmware clock: ");
    if (st) out("none");
    else out_dec(s);
    out("\n");
    return s;
}

/* The firmware's DTB configuration table, or NULL (*why says which) if there is none or it is no FDT. */
/* The firmware's own DTB, remembered at its first lookup: a DTB installed later for qebspil (\malum\dsp.dtb)
 * replaces the table entry, but G5 and the census keep reading the firmware's. */
static const uint8_t *g_fw_dtb;
static uint32_t g_fw_dtb_size;
static const char *g_fw_dtb_why; /* why the first lookup found none; set once that lookup is done */
static const uint8_t *g_dsp_dtb; /* \malum\dsp.dtb once installed */
static uint32_t g_dsp_dtb_size;

static const uint8_t *firmware_dtb(uint32_t *size, const char **why) {
    if (g_fw_dtb) return *size = g_fw_dtb_size, g_fw_dtb;
    if (g_fw_dtb_why) return *why = g_fw_dtb_why, NULL;
    for (uint64_t i = 0; i < g_st->number_of_table_entries; ++i) {
        const efi_configuration_table *t = &g_st->configuration_table[i];
        if (!guid_eq(&t->vendor_guid, &kDtbTableGuid)) continue;
        const uint8_t *fdt = (const uint8_t *)t->vendor_table;
        uint32_t magic = (uint32_t)fdt[0] << 24 | (uint32_t)fdt[1] << 16 | (uint32_t)fdt[2] << 8 | fdt[3];
        *size = (uint32_t)fdt[4] << 24 | (uint32_t)fdt[5] << 16 | (uint32_t)fdt[6] << 8 | fdt[7];
        if (magic != 0xd00dfeedU || *size < 40 || *size > MAX_DTB_BYTES) {
            *why = g_fw_dtb_why = "firmware DTB table entry is not a valid FDT";
            return NULL;
        }
        g_fw_dtb_size = *size;
        return g_fw_dtb = fdt;
    }
    *why = g_fw_dtb_why = "firmware provides no DTB configuration table";
    return NULL;
}

static void dump_firmware_dtb(efi_file *root) {
    uint32_t size;
    const char *why;
    const uint8_t *fdt = firmware_dtb(&size, &why);
    if (!fdt) {
        out("[Q8B] ");
        out(why);
        out("\n");
        return;
    }
    efi_status st = write_file(root, u"\\malum\\fw.dtb", fdt, size);
    if (st) return out_status("writing fw.dtb", st);
    out("[Q8B] firmware DTB (");
    out_dec(size);
    out(" bytes) saved to \\malum\\fw.dtb\n");
}

/* QEMU-only test hook: read DS after ExitBootServices as on the board, and take it as 0. */
#ifdef MQ8B_TEST_LATE_DS
#define TEST_LATE_DS 1
#else
#define TEST_LATE_DS 0
#endif

/* Gate G8: XNU makes the virtual timer (INTID 27) a Group 0 interrupt and takes it as FIQ (pe_fiq.c:
 * GICR_IGROUPR0, ICC_IGRPEN0_EL1). Non-secure software can do that only if the GIC has a single security
 * state, GICD_CTLR.DS = 1; in the Non-secure view of a GIC with DS = 0 that bit reads as 0. Read-only.
 * Returns DS (0 or 1), or -1 if it could not be read. At EL1 before ExitBootServices (Radxa's BIOS) *late_gicd is
 * the distributor for late_gic_relay(). */
static int report_gic_security(const struct cpu_ids *ids, uint64_t *late_gicd) {
    uint32_t size;
    const char *why = NULL;
    uint64_t gicd = 0;
    const uint8_t *fdt = firmware_dtb(&size, &why);
    if (fdt) why = mq8b_fdt_gicv3_dist(fdt, size, &gicd);
    *late_gicd = 0;
    if (!why && (ids->current_el != 2 || TEST_LATE_DS)) {
        *late_gicd = gicd;
        why = "not at EL2 (gate G1), so a hypervisor may own the GIC; read after ExitBootServices";
    }
    if (why) {
        out("[Q8B] G8 not checked: ");
        out(why);
        out("\n");
        return -1;
    }
    uint32_t ctlr = *(volatile const uint32_t *)(uintptr_t)gicd;
    out_kv("[Q8B] G8 GICD_CTLR=", ctlr);
    out(" at ");
    out_hex(gicd);
    if (ctlr & (1U << 6)) {
        out(" DS=1 PASS: Group 0 usable from Non-secure, XNU's timer FIQ works as under QEMU\n");
        return 1;
    }
    out(" DS=0: Group 0 is Secure; XNU's timer FIQ needs the stub's GIC relay\n");
    return 0;
}

/* The stub's GIC relay writes the bundle's redistributor range (from Linux's sc8280xp.dtsi): say whether the
 * firmware's DT puts the GICR there. Only logs; a parser surprise must not stop a boot that may work. */
static void report_gicr(const struct cpu_ids *ids, uint64_t base, uint64_t len) {
    uint32_t size;
    const char *why = "not at EL2 (gate G1)";
    uint64_t fw_base = 0, fw_len = 0;
    const uint8_t *fdt = NULL;
    if (ids->current_el == 2) fdt = firmware_dtb(&size, &why);
    if (fdt) why = mq8b_fdt_gicv3_redist(fdt, size, &fw_base, &fw_len);
    out("[Q8B] G8 GICR ");
    out_hex(base);
    out("+");
    out_hex(len);
    if (why) {
        out(" not checked: ");
        out(why);
        out("\n");
        return;
    }
    why = mq8b_gicr_covers(fw_base, fw_len, base, len);
    out(why ? " MISMATCH, firmware has " : " inside the firmware's ");
    out_hex(fw_base);
    out("+");
    out_hex(fw_len);
    out(why ? ": the relay may write memory that is not the GIC\n" : "\n");
}

/* Resolves the bundle's relay mode against G8; returns 1 if the stub relays interrupts. */
static uint32_t gic_relay_on(uint32_t mode, int ds) {
    uint32_t on = mode == MQ8B_RELAY_FORCE || (mode == MQ8B_RELAY_AUTO && ds == 0);
    out("[Q8B] G8 GIC relay ");
    out(on ? "on" : "off");
    if (mode == MQ8B_RELAY_OFF)
        out(" (bundle: off)");
    else if (mode == MQ8B_RELAY_FORCE)
        out(" (bundle: force)");
    else if (ds < 0)
        out(" (bundle: auto, DS unknown so far)");
    else
        out(" (bundle: auto)");
    out("\n");
    return on;
}

/* Gate G8 once more, at EL2 after ExitBootServices, for firmware that runs UEFI at EL1: turns the relay on for
 * DS = 0. No console here; the stub prints "G8 GIC relay cpu=0 on". */
static void late_gic_relay(struct mq8b_handoff *ho, uint64_t gicd) {
    const uint32_t ds = TEST_LATE_DS ? 0 : (*(volatile const uint32_t *)(uintptr_t)gicd >> 6) & 1U;
    ho->gic_ds = ds;
    ho->gic_relay = !ds;
}

static int same_text(const char *a, const char *b) {
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static const char *const g_smmu_kinds[] = {"translate", "bypass", "fault"};

/* sCR0 and the stream-match groups (sIDR0.NUMSMRG, at most 128 in SMMUv2) of an SMMU-500; returns the count. */
static uint32_t read_apps_smmu(uint64_t base, uint32_t *scr0, uint32_t smr[128], uint32_t s2cr[128]) {
    volatile const uint32_t *gr0 = (volatile const uint32_t *)(uintptr_t)base;
    uint32_t count = gr0[0x20 / 4] & 0xff;
    if (count > 128) count = 128;
    *scr0 = gr0[0];
    for (uint32_t i = 0; i < count; ++i) {
        smr[i] = gr0[(0x800 + 4 * i) / 4];
        s2cr[i] = gr0[(0xc00 + 4 * i) / 4];
    }
    return count;
}

static void report_apps_smmu(uint64_t base) {
    /* usb@a400000, a600000, a800000 (fw DTB); 0xc01: the audio DSP's sample buffers (Linux sc8280xp.dtsi) */
    static const uint16_t sids[] = {0x800, 0x820, 0x860, 0xc01};
    uint32_t smr[128], s2cr[128], scr0;
    uint32_t count = read_apps_smmu(base, &scr0, smr, s2cr);
    for (uint32_t k = 0; k < sizeof(sids) / sizeof(sids[0]); ++k) {
        uint32_t kind;
        int32_t index;
        const char *err = mq8b_smmu500_route(scr0, smr, s2cr, count, sids[k], &kind, &index);
        out_kv("[Q8B] G9 apps_smmu sCR0=", scr0);
        out(" SID ");
        out_hex(sids[k]);
        if (err) {
            out(" ");
            out(err);
            out("\n");
            continue;
        }
        out(" ");
        out(g_smmu_kinds[kind]);
        if (kind == MQ8B_SMMU_TRANSLATE) {
            out(" cb=");
            out_dec(s2cr[index] & 0xff);
        }
        if (index >= 0) {
            out(" (SMR ");
            out_dec((uint64_t)index);
            out(")\n");
        } else {
            out(scr0 & 1 ? " (sCR0.CLIENTPD)\n" : " (unmatched)\n");
        }
    }
}

/* Gate G11: the GPU power state, read-only. Only the gpucc GDSC words: GPU and GMU registers may sit behind
 * clocks that are off (docs/superpowers/specs/2026-12-17-q8b-a690-bringup.md). The caller saves the log
 * first, as for G9: a protected gpucc faults here with G1-G10 already on the stick. */
static const char *find_gpucc(const uint8_t *fdt, uint32_t size, uint64_t *gpucc) {
    uint64_t gpu = 0;
    const char *why = mq8b_fdt_find_reg(fdt, size, "qcom,adreno", 0, &gpu);
    if (why && same_text(why, MQ8B_FDT_NOT_FOUND)) return "no Adreno in the firmware DTB";
    return why ? why : mq8b_fdt_find_reg(fdt, size, "qcom,sc8280xp-gpucc", 0, gpucc);
}

static void report_gpu(const struct cpu_ids *ids) {
    uint32_t size;
    const char *why = "not at EL2 (gate G1), so a hypervisor may own the GPU";
    const uint8_t *fdt = NULL;
    uint64_t gpucc = 0;
    if (ids->current_el == 2) fdt = firmware_dtb(&size, &why);
    if (fdt) why = find_gpucc(fdt, size, &gpucc);
    if (why) {
        out("[Q8B] G11 not checked: ");
        out(why);
        out("\n");
        return;
    }
    volatile const uint32_t *cc = (volatile const uint32_t *)(uintptr_t)gpucc;
    uint32_t cx = cc[MQ8B_GPUCC_CX_GDS_HW_CTRL / 4], gx = cc[MQ8B_GPUCC_GX_GDSCR / 4];
    out("[Q8B] G11 gpucc ");
    out_hex(gpucc);
    out_kv(" CX GDSC=", cx);
    out(mq8b_gdsc_on(cx) ? " on GX GDSC=" : " off GX GDSC=");
    out_hex(gx);
    out(mq8b_gdsc_on(gx) ? " on\n" : " off\n");
}

static void report_pcie_smmu(uint64_t base) {
    static const char *const names[] = {"per-stream", "bypass", "abort"};
    volatile const uint32_t *r = (volatile const uint32_t *)(uintptr_t)base;
    uint32_t cr0 = r[0x20 / 4], gbpa = r[0x44 / 4];
    out_kv("[Q8B] G9 pcie_smmu CR0=", cr0);
    out_kv(" GBPA=", gbpa);
    out(" ");
    out(names[mq8b_smmuv3_global(cr0, gbpa)]);
    out("\n");
}

/* Gate G9: does device DMA reach memory? apps_smmu (SMMU-500) routes the USB controllers' streams; the
 * PCIe SMMUv3 is "reserved" for a hypervisor that does not exist at EL2. Read-only. The SMMUs may be
 * protected (XPU), so the caller saves the log first: a fault here keeps G1-G8 on the stick. */
static void report_smmu(const struct cpu_ids *ids) {
    uint32_t size;
    const char *why = "not at EL2 (gate G1), so a hypervisor may own the SMMUs";
    const uint8_t *fdt = NULL;
    if (ids->current_el == 2) fdt = firmware_dtb(&size, &why);
    if (!fdt) {
        out("[Q8B] G9 not checked: ");
        out(why);
        out("\n");
        return;
    }
    uint64_t apps = 0, pcie = 0;
    /* the Adreno SMMU shares apps_smmu's first compatible and comes first in the firmware DTB */
    const char *apps_why = mq8b_fdt_find_reg(fdt, size, "qcom,sc8280xp-smmu-500", "qcom,adreno-smmu", &apps);
    const char *pcie_why = mq8b_fdt_find_reg(fdt, size, "arm,smmu-v3", 0, &pcie);
    if (apps_why && pcie_why && same_text(apps_why, MQ8B_FDT_NOT_FOUND) &&
        same_text(pcie_why, MQ8B_FDT_NOT_FOUND)) {
        out("[Q8B] G9 not checked: no SMMU in the firmware DTB\n");
        return;
    }
    if (apps_why) {
        out("[Q8B] G9 apps_smmu not checked: ");
        out(apps_why);
        out("\n");
    } else {
        report_apps_smmu(apps);
    }
    if (pcie_why) {
        out("[Q8B] G9 pcie_smmu not checked: ");
        out(pcie_why);
        out("\n");
    } else {
        report_pcie_smmu(pcie);
    }
}

/* USB gadget (ABI 8): apps_smmu's base from the firmware DTB. The EL2 stub reads the stream's route after
 * ExitBootServices (before it the loader may run at EL1, where the firmware's hypervisor owns the SMMU) and sets
 * the DT's dma cell once DMA bypasses it. *dma is set here only when the DTB has no apps_smmu. */
static void usb_gadget_route(uint32_t sid, uint64_t *apps, uint64_t *dma) {
    uint32_t size;
    const char *why = 0;
    *apps = *dma = 0;
    if (sid == 0) return;
    const uint8_t *fdt = firmware_dtb(&size, &why);
    if (fdt) why = mq8b_fdt_find_reg(fdt, size, "qcom,sc8280xp-smmu-500", "qcom,adreno-smmu", apps);
    out("[Q8B] USB gadget SID ");
    out_hex(sid);
    if (!why) {
        out(": the EL2 stub resolves its apps_smmu route after ExitBootServices\n");
        return;
    }
    *apps = 0;
    *dma = same_text(why, MQ8B_FDT_NOT_FOUND); /* no apps_smmu: nothing translates the stream */
    out(*dma ? ": no apps_smmu in the firmware DTB, DMA untranslated\n" : ": apps_smmu not found: ");
    if (!*dma) {
        out(why);
        out("; USB gadget off\n");
    }
}

/* Gate G12: the device-capable DWC3s (usb_0, usb_1; Linux sc8280xp.dtsi) as the firmware left them. Their
 * registers may sit behind clocks that are off, which hangs the bus: read last, the log saved before each. */
static void report_usb(efi_file *root, const struct cpu_ids *ids) {
    static const struct { const char *name; uint64_t core, qscratch; } ctl[] = {
        {"usb0", 0xa600000, 0xa6f8800}, {"usb1", 0xa800000, 0xa8f8800}};
    uint32_t size;
    uint64_t glue = 0;
    const char *why = "not at EL2 (gate G1)";
    const uint8_t *fdt = ids->current_el == 2 ? firmware_dtb(&size, &why) : 0;
    if (fdt) why = mq8b_fdt_find_reg(fdt, size, "qcom,sc8280xp-dwc3", 0, &glue);
    if (why && same_text(why, MQ8B_FDT_NOT_FOUND)) why = "no DWC3 in the firmware DTB";
    if (!why && glue != ctl[0].qscratch) why = "the firmware DTB places usb_0 elsewhere";
    if (why) {
        out("[Q8B] G12 not checked: ");
        out(why);
        out("\n");
        return;
    }
    for (unsigned i = 0; i < 2; ++i) {
        save_log(root, u"\\malum\\probe.txt");
        volatile const uint32_t *core = (volatile const uint32_t *)(uintptr_t)ctl[i].core;
        volatile const uint32_t *qs = (volatile const uint32_t *)(uintptr_t)ctl[i].qscratch;
        char buf[8];
        uint32_t gctl = core[MQ8B_DWC3_GCTL / 4], dsts = core[MQ8B_DWC3_DSTS / 4];
        out("[Q8B] G12 ");
        out(ctl[i].name);
        out_kv(" GSNPSID=", core[MQ8B_DWC3_GSNPSID / 4]);
        out_kv(" GCTL=", gctl);
        out_kv(" DSTS=", dsts);
        out_kv(" HS_PHY_CTRL=", qs[MQ8B_QSCRATCH_HS_PHY_CTRL / 4]);
        out_kv(" SS_PHY_CTRL=", qs[MQ8B_QSCRATCH_SS_PHY_CTRL / 4]);
        out(" (");
        out(mq8b_dwc3_mode(gctl));
        out(", ");
        out(mq8b_dwc3_speed(dsts, buf));
        out(")\n");
    }
}

static efi_status probe(efi_file *root, const struct cpu_ids *ids) {
    efi_memory_descriptor *map;
    uint64_t map_size, capacity, key, desc_size;
    efi_status st = get_memory_map(&map, &map_size, &capacity, &key, &desc_size);
    if (st) return out_status("GetMemoryMap", st), st;
    out("[Q8B] UEFI memory map:\n");
    size_t n = collect_regions(map, map_size, desc_size, 1);
    g_bs->free_pool(map);
    uint64_t largest = 0, largest_start = 0;
    for (size_t i = 0; i < n; ++i)
        if (g_regions[i].size > largest) largest = g_regions[i].size, largest_start = g_regions[i].start;
    out("[Q8B] G5 largest conventional region ");
    out_hex(largest_start);
    out(" size ");
    out_hex(largest);
    out(" (");
    out_dec(largest >> 20);
    out(" MiB)\n");
    dump_firmware_dtb(root);
    g10_pci_census();
    struct mq8b_nvme nvme[MAX_NVME];
    g10_nvme_inventory(nvme, MAX_NVME, 0);
    struct mq8b_eth eth[2];
    g10_eth_inventory(eth, 0);
    /* G8 reads MMIO the firmware may not have mapped; save everything gathered so far first */
    save_log(root, u"\\malum\\probe.txt");
    uint64_t late_gicd;
    report_gic_security(ids, &late_gicd);
    save_log(root, u"\\malum\\probe.txt");
    report_smmu(ids);
    save_log(root, u"\\malum\\probe.txt");
    report_gpu(ids);
    save_log(root, u"\\malum\\probe.txt");
    report_usb(root, ids);
    out("[Q8B] probe done; log saved to \\malum\\probe.txt\n");
    save_log(root, u"\\malum\\probe.txt");
    return EFI_SUCCESS;
}

static void clean_inval_to_poc(uint64_t start, uint64_t size) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uint64_t line = 4ULL << ((ctr >> 16) & 0xf); /* DminLine, in words */
    for (uint64_t p = start & ~(line - 1); p < start + size; p += line)
        __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Cuts the firmware DTB's /reserved-memory out of g_regions (gate G5): DSP firmware qebspil starts lives there,
 * and UEFI may list it as conventional memory. Returns the new count, or (size_t)-1 after printing why. */
static size_t exclude_reserved(size_t n) {
    static struct mq8b_region holes[MAX_RESERVED];
    uint32_t size;
    const char *why;
    size_t nh = 0;
    const uint8_t *fdt = firmware_dtb(&size, &why);
    const char *err = fdt ? mq8b_fdt_reserved_memory(fdt, size, holes, MAX_RESERVED, &nh) : 0;
    if (!err) n = mq8b_subtract_regions(g_regions, n, MAX_REGIONS, holes, nh);
    /* the DSP carve-outs qebspil loads into come from the DTB it was given */
    size_t nd = 0;
    if (!err && n != (size_t)-1 && g_dsp_dtb) {
        err = mq8b_fdt_reserved_memory(g_dsp_dtb, g_dsp_dtb_size, holes, MAX_RESERVED, &nd);
        if (!err) n = mq8b_subtract_regions(g_regions, n, MAX_REGIONS, holes, nd);
    }
    if (err || n == (size_t)-1) {
        out("[Q8B] G5 FAIL: firmware DTB /reserved-memory: ");
        out(err ? err : "too many regions after excluding it");
        out("\n");
        return (size_t)-1;
    }
    out("[Q8B] G5 ");
    out_dec(nh);
    out(" /reserved-memory regions excluded");
    if (g_dsp_dtb) {
        out(", plus ");
        out_dec(nd);
        out(" from \\malum\\dsp.dtb");
    }
    out("\n");
    return n;
}

/* Gate G1a: qebspil starts the remoteprocs of the installed DTB. When the stick carries \malum\dsp.dtb (the
 * board's Linux DTB, which names the remoteprocs and their firmware), it is installed in the firmware's place
 * before qebspil loads, as GRUB's devicetree command did in the setup that preloads the Q8B's DSPs at EL2.
 * The firmware's own DTB (or its absence) stays what G5 reads. */
static void install_dsp_dtb(efi_file *root) {
    uint32_t fw_size;
    const char *why;
    const uint8_t *fw = firmware_dtb(&fw_size, &why);
    uint8_t *dtb;
    uint64_t size;
    efi_status st = read_file(root, u"\\malum\\dsp.dtb", &dtb, &size);
    if (st == EFI_NOT_FOUND) return;
    if (st) return out_status("reading \\malum\\dsp.dtb", st), (void)0;
    uint64_t adsp;
    const char *err = size < 40 || size > MAX_DTB_BYTES || ((uint32_t)dtb[0] << 24 | (uint32_t)dtb[1] << 16 | (uint32_t)dtb[2] << 8 | dtb[3]) != 0xd00dfeedU
                          ? "not an FDT"
                          : mq8b_fdt_find_reg(dtb, size, "qcom,sc8280xp-adsp-pas", NULL, &adsp);
    if (err) {
        out("[Q8B] G1a ignoring \\malum\\dsp.dtb: ");
        out(err);
        out("\n");
        g_bs->free_pool(dtb);
        return;
    }
    /* the old table may be freed once its entry is replaced: G5 reads a copy */
    uint8_t *copy = 0;
    if (fw && g_bs->allocate_pool(EFI_LOADER_DATA, fw_size, (void **)&copy)) {
        out("[Q8B] G1a ignoring \\malum\\dsp.dtb: no memory to keep the firmware DTB\n");
        g_bs->free_pool(dtb);
        return;
    }
    if (fw) g_fw_dtb = memcpy(copy, fw, fw_size);
    st = g_bs->install_configuration_table(&kDtbTableGuid, dtb);
    if (st) return g_bs->free_pool(dtb), out_status("installing \\malum\\dsp.dtb", st), (void)0;
    g_dsp_dtb = dtb, g_dsp_dtb_size = (uint32_t)size;
    out("[Q8B] G1a installed \\malum\\dsp.dtb for qebspil (ADSP node reg ");
    out_hex(adsp);
    out(")\n");
}

/* Memory for the audio DSP's samples, below 4 GiB and outside XNU's range. Before the stub takes any page it likes.
 * Not written here: the kernel cleans the caches over it before the DSP hears of it. 0: no sound, the boot goes on. */
static uint64_t reserve_audio_buffer(size_t n, uint64_t managed, uint64_t managed_size) {
    const struct mq8b_region taken = {.start = managed, .size = managed_size};
    n = mq8b_subtract_regions(g_regions, n, MAX_REGIONS, &taken, 1);
    const uint64_t want = n == (size_t)-1 ? 0 : mq8b_place_below(g_regions, n, MQ8B_AUDIO_BUF_BYTES, MQ8B_XNU_PAGE,
                                                                 1ULL << 32);
    uint64_t got = want;
    if (!want || g_bs->allocate_pages(EFI_ALLOCATE_ADDRESS, EFI_LOADER_DATA, MQ8B_AUDIO_BUF_BYTES >> 12, &got) ||
        got != want) {
        out("[Q8B] HDMI audio: no buffer below 4 GiB, there will be no sound\n");
        return 0;
    }
    out("[Q8B] HDMI audio buffer ");
    out_hex(got);
    out("\n");
    return got;
}

static efi_status boot(efi_handle image, efi_file *root, const uint8_t *bundle, uint64_t bundle_size,
                       const struct cpu_ids *ids) {
    const char *err = mq8b_validate(bundle, bundle_size);
    if (err) {
        out("[Q8B] ERROR: invalid bundle: ");
        out(err);
        out("\n");
        return EFI_LOAD_ERROR;
    }
    if (!mq8b_el_gate_ok(ids->current_el) || !tgran16_supported(ids)) {
        out("[Q8B] ERROR: gate G1 or G2 failed; not booting\n");
        return EFI_UNSUPPORTED;
    }
    uint64_t late_gicd;
    int gic_ds = report_gic_security(ids, &late_gicd);
    struct mq8b_bundle_header h = mq8b_header(bundle);
    uint32_t relay = gic_relay_on(h.gic_relay, gic_ds);
    if (relay) report_gicr(ids, h.gicr_base, h.gicr_size);
    g10_pci_census();
    struct mq8b_nvme nvme[MAX_NVME];
    size_t nvme_count = g10_nvme_inventory(nvme, MAX_NVME, 1);
    struct mq8b_eth eth[2];
    const unsigned eth_present = g10_eth_inventory(eth, 1);

    struct framebuffer fb;
    gop_prefer_1080p();
    query_gop(&fb);
    uint8_t *drv;
    uint64_t drv_size;
    efi_status drv_st = read_file(root, u"\\malum\\qebspilaa64.efi", &drv, &drv_size);
    if (drv_st == EFI_NOT_FOUND) out("[Q8B] G1a skipped: no \\malum\\qebspilaa64.efi, the DSPs stay off\n");
    else if (drv_st) out_status("reading \\malum\\qebspilaa64.efi", drv_st);
    else {
        install_dsp_dtb(root);
        mq8b_start_qebspil(image, drv, drv_size);
    }

    efi_memory_descriptor *map;
    uint64_t map_size, capacity, key, desc_size;
    efi_status st = get_memory_map(&map, &map_size, &capacity, &key, &desc_size);
    if (st) return out_status("GetMemoryMap", st), st;
    size_t n = collect_regions(map, map_size, desc_size, 0);
    g_bs->free_pool(map);
    if ((n = exclude_reserved(n)) == (size_t)-1) return EFI_UNSUPPORTED;

    struct mq8b_runtime rt = {0};
    if (mq8b_place(g_regions, n, h.mem_size, h.phys_align, h.virt_base, &rt.phys_base) != 0) {
        out("[Q8B] G5 FAIL: no conventional region holds ");
        out_hex(h.mem_size);
        out(" bytes at the required alignment\n");
        return EFI_UNSUPPORTED;
    }
    uint64_t got = rt.phys_base;
    st = g_bs->allocate_pages(EFI_ALLOCATE_ADDRESS, EFI_LOADER_DATA, h.mem_size >> 12, &got);
    if (st || got != rt.phys_base) return out_status("reserving the managed range", st), EFI_ABORTED;
    out("[Q8B] G5 PASS managed range ");
    out_hex(rt.phys_base);
    out(" + ");
    out_hex(h.mem_size);
    out("\n");

    uint32_t audio_seg;
    uint64_t audio_off;
    if (mq8b_fixup_find(bundle, MQ8B_FIX_AUDIO_BUF, &audio_seg, &audio_off))
        rt.audio_buf = reserve_audio_buffer(n, rt.phys_base, h.mem_size);

    uint8_t *seg_dest[MQ8B_MAX_SEGMENTS];
    uint64_t stub_pa = 0, stub_bytes = 0, handoff_pa = 0;
    for (uint32_t i = 0; i < h.segment_count; ++i) {
        struct mq8b_segment s = mq8b_segment_at(bundle, i);
        if (s.kind != MQ8B_SEG_EL2_STUB) continue;
        handoff_pa = (s.mem_size + 63) & ~63ULL;
        stub_bytes = handoff_pa + sizeof(struct mq8b_handoff);
        st = g_bs->allocate_pages(EFI_ALLOCATE_ANY_PAGES, EFI_LOADER_CODE, (stub_bytes + 4095) >> 12,
                                  &stub_pa);
        if (st) {
            out_status("allocating the EL2 stub", st);
            stub_pa = 0;
            goto fail;
        }
        handoff_pa += stub_pa;
    }
    for (uint32_t i = 0; i < h.segment_count; ++i) {
        struct mq8b_segment s = mq8b_segment_at(bundle, i);
        uint8_t *dst =
            (uint8_t *)(uintptr_t)(s.kind == MQ8B_SEG_EL2_STUB ? stub_pa : rt.phys_base + s.load_offset);
        memcpy(dst, bundle + s.file_offset, s.file_size);
        memset(dst + s.file_size, 0, s.mem_size - s.file_size);
        seg_dest[i] = dst;
    }

    rt.timebase = ids->cntfrq;
    /* The device tree (macOS's display) gets the framebuffer only in BGRX; the stub's console takes either. */
    const int fb_macos = fb.base && mq8b_fb_for_macos(fb.pixel_format);
    if (fb.base && !fb_macos)
        out("[Q8B] GOP is RGBX: macOS would show red and blue swapped, so it gets no display; screen console only\n");
    rt.fb_base = fb_macos ? fb.base : 0;
    rt.fb_size = fb_macos ? fb.size : 0;
    rt.fb_stride = fb_macos ? fb.stride : 0;
    rt.fb_width = fb_macos ? fb.width : 0;
    rt.fb_height = fb_macos ? fb.height : 0;
    rt.fb_depth = fb_macos ? fb.depth : 0;
    rt.unix_time = firmware_time();
    mq8b_rt_set_nvme(&rt, nvme_count ? &nvme[0] : 0);
    mq8b_rt_set_eth(&rt, eth_present & 1u ? &eth[0] : 0, eth_present & 2u ? &eth[1] : 0);
    uint64_t apps_smmu = 0;
    usb_gadget_route(h.usb_sid, &apps_smmu, &rt.usb_dma);
    err = mq8b_apply_fixups(bundle, seg_dest, &rt);
    uint32_t cell_seg = 0;
    uint64_t cell_off = 0, usb_cell = 0;
    if (!err && apps_smmu && mq8b_fixup_find(bundle, MQ8B_FIX_USB_DMA, &cell_seg, &cell_off))
        usb_cell = (uint64_t)(uintptr_t)seg_dest[cell_seg] + cell_off;
    if (err) {
        out("[Q8B] ERROR: fixup: ");
        out(err);
        out("\n");
        st = EFI_LOAD_ERROR;
        goto fail;
    }

    rt.fb_base = fb.base; /* the stub's screen console: any 32-bpp GOP */
    rt.fb_size = fb.size;
    rt.fb_stride = fb.stride;
    rt.fb_width = fb.width;
    rt.fb_height = fb.height;
    rt.fb_depth = fb.depth;
    const char *fb_err = mq8b_fb_usable(&rt, h.mem_size, stub_pa, stub_bytes);
    struct mq8b_handoff *ho = (struct mq8b_handoff *)(uintptr_t)handoff_pa;
    *ho = (struct mq8b_handoff){
        .magic = MQ8B_HANDOFF_MAGIC,
        .version = MQ8B_ABI_VERSION,
        .console_kind = h.console_kind,
        .console_base = h.console_base,
        .kernel_entry_pa = rt.phys_base + h.kernel_entry_offset,
        .boot_args_pa = rt.phys_base + h.boot_args_offset,
        .phys_base = rt.phys_base,
        .mem_size = h.mem_size,
        .fb_base = fb_err ? 0 : rt.fb_base,
        .fb_size = fb_err ? 0 : rt.fb_size,
        .fb_stride = fb_err ? 0 : (uint32_t)rt.fb_stride,
        .fb_width = fb_err ? 0 : (uint32_t)rt.fb_width,
        .fb_height = fb_err ? 0 : (uint32_t)rt.fb_height,
        .wdt_base = h.wdt_base,
        .wdt_mode = h.wdt_mode,
        .cpu_aff_shift = h.cpu_aff_shift,
        .gicr_base = h.gicr_base,
        .gicr_size = h.gicr_size,
        .gic_relay = relay,
        .gic_ds = gic_ds == 1,
        .pcie_smmu_base = h.pcie_smmu_base,
        .pcie_smmu_mode = h.pcie_smmu_mode,
        .apps_smmu_base = apps_smmu,
        .usb_sid = apps_smmu ? h.usb_sid : 0,
        .usb_dma_cell = usb_cell,
    };
    out("[Q8B] G6 screen fallback: ");
    out(fb_err ? fb_err : "EL2 stub console mirrored to the GOP framebuffer");
    out("\n");
    out("[Q8B] EL2 stub ");
    out_hex(stub_pa);
    out(" handoff ");
    out_hex(handoff_pa);
    out(" kernel entry ");
    out_hex(ho->kernel_entry_pa);
    out(" boot_args ");
    out_hex(ho->boot_args_pa);
    uint32_t dtb_size;
    const char *dtb_why;
    const uint8_t *fw_dtb = firmware_dtb(&dtb_size, &dtb_why);
    if (!fw_dtb || find_gpucc(fw_dtb, dtb_size, &ho->gpucc_base)) ho->gpucc_base = 0; /* stub G11 */
    const int gunyah_exit =
        q8b_current_el() == 1 && fw_dtb && mq8b_fdt_root_compatible(fw_dtb, dtb_size, "qcom,sc8280xp");
    if (gunyah_exit) out("\n[Q8B] G1 EL1 on SC8280XP: without EL2 after ExitBootServices the loader leaves Gunyah (SMC)");
    out("\n[Q8B] exiting boot services; further output comes from the EL2 stub console. If the board powers off"
        " instead, the firmware kept it at EL1: set BIOS Hypervisor Override = Enabled\n");
    save_log(root, u"\\malum\\boot.txt");
    if (!fb_err) gop_clear();

    /* The map buffer is allocated before the final GetMemoryMap so the key stays valid; on a stale
     * key the spec allows one more GetMemoryMap into the same buffer, without allocating. */
    st = get_memory_map(&map, &map_size, &capacity, &key, &desc_size);
    if (st) {
        out_status("GetMemoryMap", st);
        goto fail;
    }
    st = g_bs->exit_boot_services(image, key);
    if (st == EFI_INVALID_PARAMETER) {
        uint32_t version;
        map_size = capacity;
        st = g_bs->get_memory_map(&map_size, map, &key, &desc_size, &version);
        if (!st) st = g_bs->exit_boot_services(image, key);
    }
    if (st) {
        /* Boot services may already be partly torn down; only report, as the spec allows nothing else. */
        out_status("ExitBootServices", st);
        return st;
    }

    /* No boot services from here on. Clean the whole managed range, not only the copied segments:
     * XNU starts with its MMU off, and dirty lines left by firmware could otherwise be evicted over
     * memory the kernel has already written. */
    if (q8b_current_el() == 1 && gunyah_exit) q8b_gunyah_exit(); /* the firmware did not hand EL2 over */
    if (q8b_current_el() != 2) q8b_reset_system(g_st->runtime_services, 2); /* stub cannot run: power off */
    if (h.gic_relay == MQ8B_RELAY_AUTO && late_gicd) late_gic_relay(ho, late_gicd);
    clean_inval_to_poc(stub_pa, stub_bytes);
    clean_inval_to_poc(rt.phys_base, h.mem_size);
    __asm__ volatile("ic iallu\ndsb sy\nisb" ::: "memory");
    mq8b_enter_stub(stub_pa, handoff_pa);

fail:
    if (stub_pa) g_bs->free_pages(stub_pa, (stub_bytes + 4095) >> 12);
    g_bs->free_pages(rt.phys_base, h.mem_size >> 12);
    return st;
}

/* Radxa's BIOS takes an image for Linux if it has a PE section named exactly ".linux" (as a unified kernel image
 * does), and only then hands EL2 over at ExitBootServices (Hypervisor Override = Enabled). Without it the BIOS
 * prints "Booting Unknown OS" and stays at EL1 (board log 2026-12-23). Only the name counts. */
__attribute__((section(".linux"), used)) static const char g_linux_marker[] = "Malum loader, not a Linux kernel";

efi_status efi_main(efi_handle image, efi_system_table *st) {
    g_st = st;
    g_bs = st->boot_services;
    g_bs->set_watchdog_timer(0, 0, 0, 0);
    out("\n[Q8B] Malum Radxa Dragon Q8B loader (bundle ABI ");
    out_dec(MQ8B_ABI_VERSION);
    out(")\n");

    struct cpu_ids ids;
    read_cpu_ids(&ids);
    report_cpu_gates(&ids);

    efi_file *root = open_boot_volume(image);
    if (!root) return EFI_NOT_FOUND;
    ensure_malum_dir(root);

    uint8_t *bundle;
    uint64_t bundle_size;
    efi_status rc = read_bundle(root, &bundle, &bundle_size);
    if (rc == EFI_NOT_FOUND) {
        out("[Q8B] no \\malum\\bundle.bin: probe only\n");
        struct framebuffer fb;
        query_gop(&fb);
        return probe(root, &ids);
    }
    if (rc) return out_status("reading \\malum\\bundle.bin", rc), rc;
    out("[Q8B] bundle: ");
    out_dec(bundle_size);
    out(" bytes\n");
    rc = boot(image, root, bundle, bundle_size, &ids);
    save_log(root, u"\\malum\\boot.txt");
    return rc;
}
