#pragma once
/* Ethernet port backend and the network family seen by one port, as function tables, so the port logic
 * (eth_port.cpp) runs on the host against fakes (tests/eth_q8b_driver.cpp) and in the kext against the TC956x
 * (eth_tc956x.cpp) and IONetworkingFamily (eth_q8b.cpp). */

#include <stddef.h>
#include <stdint.h>

namespace ravyn::eth {

inline constexpr uint32_t kMaxFrame = 1518; /* without FCS: the MAC adds it on transmit and strips it on receive */

struct Link {
    bool up;
    uint32_t mbps;
    bool full_duplex;
};

struct EthHw {
    void *ctx;
    uint32_t ports;
    bool (*present)(void *, uint32_t port);
    bool (*read_mac)(void *, uint32_t port, uint8_t out[6]); /* false: no address stored for this port */
    bool (*init)(void *, uint32_t port, const uint8_t mac[6]);
    Link (*link)(void *, uint32_t port); /* follows a change into the MAC (speed, SerDes) before it returns */
    uint32_t (*tx_room)(void *, uint32_t port);
    int (*tx)(void *, uint32_t port, const uint8_t *frame, uint32_t len);
    uint32_t (*reclaim)(void *, uint32_t port);
    uint32_t (*rx)(void *, uint32_t port, void (*deliver)(void *, const uint8_t *, uint32_t), void *arg,
                   uint32_t budget);
    void (*filter)(void *, uint32_t port, bool promisc, bool allmulti, uint32_t mc_count);
    void (*stop)(void *, uint32_t port); /* optional: DMA and MAC off before power goes away */
};

/* The family side of one port; `pkt` is an opaque output packet (an mbuf in the kext). */
struct Family {
    void *ctx;
    void (*set_link)(void *, uint32_t port, const Link &l);
    void *(*dequeue)(void *, uint32_t port);
    uint32_t (*copy)(void *, void *pkt, uint8_t *buf, uint32_t cap); /* packet length; nothing copied if > cap */
    void (*free_pkt)(void *, void *pkt);
    bool (*input)(void *, uint32_t port, const uint8_t *frame, uint32_t len); /* queued; false: no buffer */
    void (*flush)(void *, uint32_t port);
    void (*signal)(void *, uint32_t port); /* wake the output thread after a stall */
    void (*lock)(void *, uint32_t port);   /* serialises the TX ring between output and poll */
    void (*unlock)(void *, uint32_t port);
    void (*log)(const char *fmt, uint32_t a, uint32_t b);
    /* optional: frames handed to the ring and frames dropped in one output pass, for the interface's
     * statistics (the pull model counts nothing itself) */
    void (*count_tx)(void *, uint32_t port, uint32_t packets, uint32_t bytes, uint32_t errors);
};

} // namespace ravyn::eth
