/* Gate G10 (efi_pci.c): PCIe functions UEFI enumerated that the loader hands to XNU. */
#ifndef EFI_PCI_H
#define EFI_PCI_H

#include "efi.h"
#include "q8b_layout.h"

/* NVMe controllers (class 01/08/02): prints each, stores up to `cap` usable ones. With enable_first the first
 * usable one gets memory decode and bus mastering; one that refuses is reported and not stored. */
/* Every function UEFI enumerated: "[Q8B] G10 PCI SSSS:BB:DD.F VVVV:DDDD class CCCCCC [link GenN xW]". Read-only;
 * for slots Malum does not drive yet (the MT7925 Wi-Fi card in the E-key slot, research R6). */
void g10_pci_census(void);
size_t g10_nvme_inventory(struct mq8b_nvme *list, size_t cap, int enable_first);

/* TC956x Ethernet functions 0 and 1 (1179:0220): fills eth[fn] and returns a bit per usable function
 * (bit 0 = eMAC0). With enable, each gets memory decode and bus mastering, and so does every bridge above them. */
unsigned g10_eth_inventory(struct mq8b_eth eth[2], int enable);

/* MT7925 Wi-Fi (14c3:7925): BAR0 as a CPU address and its size, both 0 if UEFI did not enumerate it or it is not
 * proven reachable. Turns on memory decode only: nothing drives its DMA yet. Call it only for a bundle that asks
 * (fixup MQ8B_FIX_WIFI_BAR0): it is the one access to that controller. With `dma` (fixup MQ8B_FIX_WIFI_DMA) and a
 * card handed over, also reserves MQ8B_WIFI_DMA_BYTES below 4 GiB for its rings; call it after XNU's memory is taken. */
void g10_wifi_inventory(uint64_t *bar0, uint64_t *size, uint64_t *dma);

#endif
