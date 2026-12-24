#pragma once
/* The helper's only secret, in a file that only root can read:
 *     ssid=<name of the network>
 *     password=<WPA2 passphrase, 8 to 63 characters>
 * or psk=<64 hex digits> in place of the password. Lines starting with # are comments. Never a boot argument,
 * never logged, never in the repository. Host-tested (tests/wpa_driver.cpp). */
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "malum_wpa.hpp"

namespace malum::wifi_conf {

inline constexpr const char *kDefaultPath = "/var/root/malum-wifi.conf";
inline constexpr size_t kMaxFile = 512;

struct Config {
    uint8_t ssid[32];
    size_t ssid_len;
    uint8_t pmk[wpa::kPmkLen];
};

/* The text of the file. Null on success, else what is wrong with it, without quoting it. */
inline const char *parse(const char *text, size_t len, Config &c) noexcept {
    memset(&c, 0, sizeof(c));
    const char *pass = nullptr, *psk = nullptr;
    size_t pass_len = 0, psk_len = 0;
    for (size_t at = 0; at < len;) {
        size_t end = at;
        while (end < len && text[end] != '\n')
            ++end;
        size_t n = end - at;
        const char *line = text + at;
        at = end + 1;
        if (n && line[n - 1] == '\r') --n;
        if (!n || line[0] == '#') continue;
        if (n > 5 && !memcmp(line, "ssid=", 5)) {
            if (n - 5 > sizeof(c.ssid)) return "the network name is longer than 32 bytes";
            memcpy(c.ssid, line + 5, n - 5);
            c.ssid_len = n - 5;
        } else if (n > 9 && !memcmp(line, "password=", 9)) {
            pass = line + 9, pass_len = n - 9;
        } else if (n > 4 && !memcmp(line, "psk=", 4)) {
            psk = line + 4, psk_len = n - 4;
        } else {
            return "a line is none of ssid=, password=, psk=";
        }
    }
    if (!c.ssid_len) return "no ssid=";
    if (!pass == !psk) return "exactly one of password= and psk= is needed";
    if (pass)
        return wpa::derive_pmk(pass, pass_len, c.ssid, c.ssid_len, c.pmk) ? nullptr
                                                                          : "the password is not 8 to 63 characters";
    if (psk_len != 2 * wpa::kPmkLen) return "psk= is not 64 hex digits";
    for (size_t i = 0; i < psk_len; ++i) {
        const char h = psk[i];
        const int v = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10
                      : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
        if (v < 0) return "psk= is not 64 hex digits";
        c.pmk[i / 2] = static_cast<uint8_t>(c.pmk[i / 2] << 4 | v);
    }
    return nullptr;
}

/* Reads the file at `path` if it is a regular file that `owner` owns and nobody else can read. */
inline const char *load(const char *path, uid_t owner, Config &c) noexcept {
    const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return "cannot open the file (is it there, and not a link?)";
    struct stat st = {};
    char text[kMaxFile + 1];
    const char *why = nullptr;
    ssize_t n = 0;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
        why = "not a regular file";
    else if (st.st_uid != owner || (st.st_mode & 077))
        why = "must belong to root with mode 0600 or 0400";
    else if ((n = read(fd, text, sizeof(text))) < 0 || static_cast<size_t>(n) > kMaxFile)
        why = "cannot read it, or longer than 512 bytes";
    close(fd);
    if (!why) why = parse(text, static_cast<size_t>(n), c);
    wpa::wipe(text, sizeof(text));
    if (why) wpa::wipe(&c, sizeof(c));
    return why;
}

} // namespace malum::wifi_conf
