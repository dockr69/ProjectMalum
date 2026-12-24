#pragma once
/* The user client of the Q8B Wi-Fi driver, for the root helper (tools/malum-wifid.cpp). Plain C layout. */
#include <stdint.h>

#define MWQ_SERVICE "MalumQ8BWiFi" /* the class of the network controller the helper opens */
#define MWQ_ABI 1u

enum {
    MWQ_STATE = 0,      /* out: mwq_state */
    MWQ_JOIN = 1,       /* in: mwq_join; blocks while it scans, authenticates and associates */
    MWQ_READ_EAPOL = 2, /* out: mwq_frame, len 0 when none waits */
    MWQ_SEND_EAPOL = 3, /* in: mwq_frame */
    MWQ_SET_KEY = 4,    /* in: mwq_key */
    MWQ_AUTHORIZE = 5,  /* the handshake is done */
    MWQ_LEAVE = 6,
    MWQ_SELECTORS = 7,
};

enum { MWQ_DOWN = 0, MWQ_JOINING = 1, MWQ_ASSOCIATED = 2, MWQ_UP = 3 };

#define MWQ_FRAME_MAX 1514u
#define MWQ_RSN_MAX 64u

struct mwq_state {
    uint32_t abi, state, fail;
    uint16_t reason, status; /* of the access point's last refusal */
    uint32_t generation;     /* counts the joins: a new one needs a new handshake */
    uint8_t own[6], bssid[6];
    uint32_t rsn_len;
    uint8_t rsn[MWQ_RSN_MAX]; /* the access point's RSN element */
};
struct mwq_join {
    uint32_t ssid_len;
    uint8_t ssid[32];
};
struct mwq_frame {
    uint32_t len;
    uint8_t data[MWQ_FRAME_MAX]; /* an Ethernet frame of type 0x888e */
};
struct mwq_key {
    uint32_t pairwise, index;
    uint8_t key[16];
    uint8_t rsc[6];
    uint8_t pad[2];
};
