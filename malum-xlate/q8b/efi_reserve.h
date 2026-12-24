/* Memory for devices that address 32 bits (efi_reserve.c). */
#ifndef EFI_RESERVE_H
#define EFI_RESERVE_H

#include "q8b_layout.h" /* first: efi_out.h needs its size_t */
#include "efi_out.h"

/* Takes `bytes`, XNU-page aligned, below 4 GiB out of `regions`: the loader's conventional memory with the DTB's
 * /reserved-memory already cut out, which UEFI's own allocator knows nothing of. `managed` (XNU's range) is cut out
 * first and what is taken is cut out too, so a later call gets other memory. 0: none, or UEFI refused the address. */
uint64_t mq8b_reserve_below_4g(struct mq8b_region *regions, size_t *count, size_t cap, struct mq8b_region managed,
                               uint64_t bytes);

#endif
