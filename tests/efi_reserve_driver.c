/* malum-xlate/q8b/efi_reserve.c against a fake UEFI: memory for 32-bit DMA comes out of the loader's filtered
 * regions, never from what UEFI alone would offer. */
#include <stdio.h>
#include <string.h>

#include "efi_reserve.h"

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            printf("line %d: %s\n", __LINE__, #e);                                                           \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

static efi_boot_services bs;
efi_boot_services *g_bs = &bs;

static struct mq8b_region taken[8];
static unsigned ntaken, calls;
static int refuse;

static efi_status allocate_pages(uint32_t type, uint32_t memory_type, uint64_t pages, uint64_t *memory) {
    (void)memory_type;
    ++calls;
    if (type != EFI_ALLOCATE_ADDRESS || refuse) return 9;
    for (unsigned i = 0; i < ntaken; ++i) /* as UEFI: an address already allocated is refused */
        if (*memory < taken[i].start + taken[i].size && taken[i].start < *memory + pages * 4096) return 9;
    taken[ntaken++] = (struct mq8b_region){.start = *memory, .size = pages * 4096};
    return 0;
}

#define CAP 16U
#define AUDIO 0x4000ULL
#define WIFI MQ8B_WIFI_DMA_BYTES

static int apart(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a + an <= b || b + bn <= a; }

int main(void) {
    bs.allocate_pages = allocate_pages;
    struct mq8b_region r[CAP];
    const struct mq8b_region far = {.start = 0x140000000ULL, .size = 0x10000000ULL};

    /* DSP firmware's /reserved-memory at the top below 4 GiB, listed as conventional memory by UEFI: AllocateMaxAddress
     * would take it, the filtered regions do not have it */
    r[0] = (struct mq8b_region){.start = 0x80000000ULL, .size = 0x80000000ULL};
    r[1] = (struct mq8b_region){.start = 0x140000000ULL, .size = 0x200000000ULL};
    const struct mq8b_region dsp = {.start = 0xf0000000ULL, .size = 0x10000000ULL};
    size_t n = mq8b_subtract_regions(r, 2, CAP, &dsp, 1);
    uint64_t at = mq8b_reserve_below_4g(r, &n, CAP, far, WIFI);
    CHECK(at && at + WIFI <= dsp.start && !(at & 0x3fff));
    CHECK(at == dsp.start - WIFI);

    /* the audio buffer, then the Wi-Fi pool: apart from each other and from XNU's memory below 4 GiB */
    ntaken = 0;
    const struct mq8b_region low = {.start = 0xc0000000ULL, .size = 0x40000000ULL};
    r[0] = (struct mq8b_region){.start = 0x80000000ULL, .size = 0x80000000ULL};
    n = 1;
    const uint64_t audio = mq8b_reserve_below_4g(r, &n, CAP, low, AUDIO);
    const uint64_t wifi = mq8b_reserve_below_4g(r, &n, CAP, low, WIFI);
    CHECK(audio && wifi && apart(audio, AUDIO, wifi, WIFI));
    CHECK(apart(audio, AUDIO, low.start, low.size) && apart(wifi, WIFI, low.start, low.size));
    CHECK(audio == low.start - AUDIO && wifi == audio - WIFI);

    /* nothing below 4 GiB outside XNU's memory: 0, and UEFI is not asked */
    calls = 0;
    r[0] = (struct mq8b_region){.start = 0xc0000000ULL, .size = 0x40000000ULL};
    r[1] = (struct mq8b_region){.start = 0x140000000ULL, .size = 0x100000000ULL};
    n = 2;
    CHECK(mq8b_reserve_below_4g(r, &n, CAP, low, WIFI) == 0 && calls == 0);
    n = 0;
    CHECK(mq8b_reserve_below_4g(r, &n, CAP, far, WIFI) == 0 && calls == 0);
    n = (size_t)-1; /* the region list did not fit */
    CHECK(mq8b_reserve_below_4g(r, &n, CAP, far, WIFI) == 0 && calls == 0);

    /* UEFI refuses the address */
    r[0] = (struct mq8b_region){.start = 0x80000000ULL, .size = 0x80000000ULL};
    n = 1;
    refuse = 1;
    CHECK(mq8b_reserve_below_4g(r, &n, CAP, far, WIFI) == 0);
    puts("OK");
    return 0;
}
