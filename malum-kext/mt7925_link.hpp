#pragma once
/* One station's link: find the network, authenticate, associate, carry the frames of the handshake to the helper,
 * take its keys, and notice the loss of the access point. The 4-way handshake itself runs in a root helper
 * (tools/malum-wifid.cpp): the password and the parsing of EAPOL stay out of the kernel. Not yet seen on this
 * board. Host-tested against a fake card and access point (tests/mt7925_link_driver.cpp). */
#include "mt7925_sta.hpp"

namespace malum::mt7925 {

enum class LinkState : uint8_t { kDown, kJoining, kAssociated, kUp };
enum class LinkFail : uint8_t {
    kNone,
    kNotFound,     /* no joinable access point with that name */
    kNoGrant,      /* the card did not give the channel */
    kNoAuth,
    kAuthRefused,
    kNoAssoc,
    kAssocRefused,
    kDeauthenticated, /* or disassociated; `reason` says why */
    kLost,            /* nothing heard from the access point */
    kCard,            /* a command to the card failed */
};
const char *fail_name(LinkFail f) noexcept;

/* Assumption to confirm on the board: the access point's beacons reach the host while associated. */
inline constexpr uint32_t kLostMs = 15000;
inline constexpr uint32_t kJoinTries = 3, kJoinWaitMs = 300, kRocMs = 4000, kTxLimitMs = 2000;
/* Assumption: the card reports the packet number of every frame it decrypted. Without it a replayed frame cannot
 * be told from a new one, so such frames are dropped and counted (no_pn). */
inline constexpr bool kRequirePn = true;

struct LinkHost {
    void *ctx;
    void (*eapol)(void *ctx, const uint8_t *frame, uint32_t len); /* Ethernet frames */
    void (*data)(void *ctx, const uint8_t *frame, uint32_t len);
};

struct Link {
    Dev *dev;
    LinkHost host;
    uint8_t own[6];
    uint32_t bands; /* a bit per band the card has */
    LinkState state;
    LinkFail fail;
    uint16_t reason, status; /* of the access point's last refusal */
    wlan::Bss bss;
    Tx tx;
    uint32_t quiet_ms;
    /* receive protection */
    bool pairwise_in, group_in[4];
    uint8_t pairwise_key[16], group_key[4][16];
    uint64_t pairwise_pn, group_pn[4];
    /* what was dropped */
    uint32_t replayed, no_pn, bad, unprotected;
    uint32_t first_bad[4]; /* the first bad frame's descriptor: flags, no address */
    uint32_t delivered, beacon_loss; /* beacon_loss: the firmware said so */
};

/* Scans and joins; returns with the link associated (state kAssociated) or down with `fail` set. */
void join(Link &link, const uint8_t *ssid, uint32_t ssid_len, wlan::ScanTable &table) noexcept;
/* Takes what the card has received; `elapsed_ms` since the last call. True if there was anything. */
bool poll(Link &link, uint32_t elapsed_ms) noexcept;
/* An Ethernet frame out: any once the link is up, only EAPOL before. */
Err send(Link &link, const uint8_t *frame, uint32_t len) noexcept;
/* A key from the helper. A key that is already in is left alone, so that its packet numbers never start over. */
Err install_key(Link &link, bool pairwise, uint8_t index, const uint8_t key[16], const uint8_t rsc[6]) noexcept;
/* The handshake is done: data may flow. Refused without both keys. */
bool authorize(Link &link) noexcept;
/* Deauthenticates if associated, removes the records and forgets the keys. */
void leave(Link &link) noexcept;

} // namespace malum::mt7925
