/* See efi_reserve.h. */
#include "efi_reserve.h"

uint64_t mq8b_reserve_below_4g(struct mq8b_region *regions, size_t *count, size_t cap, struct mq8b_region managed,
                               uint64_t bytes) {
    if (*count != (size_t)-1) *count = mq8b_subtract_regions(regions, *count, cap, &managed, 1);
    if (*count == (size_t)-1) return 0;
    const uint64_t want = mq8b_place_below(regions, *count, bytes, MQ8B_XNU_PAGE, 1ULL << 32);
    uint64_t got = want;
    if (!want || g_bs->allocate_pages(EFI_ALLOCATE_ADDRESS, EFI_LOADER_DATA, bytes >> 12, &got) || got != want)
        return 0;
    const struct mq8b_region taken = {.start = got, .size = bytes};
    *count = mq8b_subtract_regions(regions, *count, cap, &taken, 1);
    return got;
}
