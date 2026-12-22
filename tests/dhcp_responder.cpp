// CLI around malum-kext/dhcp_responder for tests/test_dhcp_responder.py:
//   dhcp_responder reply HEXFRAME LEASE_IP SERVER_IP   -> reply frame as hex, or "none"
//   dhcp_responder uses HEXFRAME IP                     -> "yes" or "no"
#include "dhcp_responder.hpp"

#include <arpa/inet.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace malum::dhcp;

static std::vector<uint8_t> unhex(const char *s) {
    std::vector<uint8_t> out;
    for (size_t i = 0; s[i] && s[i + 1]; i += 2) {
        unsigned v = 0;
        std::sscanf(s + i, "%2x", &v);
        out.push_back(static_cast<uint8_t>(v));
    }
    return out;
}

static uint32_t ip(const char *s) {
    in_addr a{};
    inet_pton(AF_INET, s, &a);
    return ntohl(a.s_addr);
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const std::string cmd = argv[1];
    const std::vector<uint8_t> f = unhex(argv[2]);
    if (cmd == "reply" && argc == 5) {
        uint8_t out[kMaxReply];
        const uint32_t n = reply(f.data(), static_cast<uint32_t>(f.size()), Lease{ip(argv[3]), ip(argv[4])}, out,
                                 sizeof out);
        if (!n) {
            std::puts("none");
            return 0;
        }
        for (uint32_t i = 0; i < n; ++i) std::printf("%02x", out[i]);
        std::puts("");
        return 0;
    }
    if (cmd == "uses") {
        std::puts(uses_address(f.data(), static_cast<uint32_t>(f.size()), ip(argv[3])) ? "yes" : "no");
        return 0;
    }
    return 2;
}
