#pragma once
/* The part of the xHCI driver (xhci_rp1.cpp, Q8B build) that a class driver in its own file needs. "_locked": the
 * caller holds the controller's lock, as the driver's own calls into the class driver do. */
#include <stdint.h>

namespace malum::xhci::raw {

/* One uncached page; dma is the address the controller uses. Alloc and free with a controller lock held. */
struct Page {
    void *md;
    uint8_t *va;
    uint64_t dma;
};
bool alloc_page_locked(Page &page) noexcept;
void free_page_locked(Page &page) noexcept;

struct Ring {
    Page page;
    uint32_t enq;
    uint8_t pcs;
};
/* An enumerated, configured device. root_port is 0-based. */
struct Device {
    uint8_t hc, slot, speed, root_port;
    uint32_t route, tt;
};
struct Endpoint {
    uint8_t dci, type, interval; /* xHCI endpoint type and interval exponent */
    uint16_t mps;
    uint8_t burst;
    uint64_t ring_dma;
};

void lock(uint8_t hc) noexcept;
void unlock(uint8_t hc) noexcept;
bool online_locked(uint8_t hc) noexcept;
bool configure_locked(const Device &dev, const Endpoint *ep, uint32_t count) noexcept;
bool control_locked(uint8_t hc, uint8_t slot, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                    uint16_t len, uint8_t *data, uint32_t *got) noexcept;
/* One Normal TRB with a completion event, and the doorbell. */
void queue_locked(uint8_t hc, uint8_t slot, uint8_t dci, Ring &ring, uint64_t buffer_dma,
                  uint32_t len) noexcept;

} // namespace malum::xhci::raw
