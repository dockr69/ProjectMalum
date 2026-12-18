/* Console and log output shared by the Q8B UEFI loader's files, plus the freestanding memcpy/memset. */
#include "efi_out.h"

/* clang emits calls to these for struct copies and zero-initialisation even with -ffreestanding. */
void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--)
        *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    while (n--)
        *d++ = (uint8_t)c;
    return dst;
}

efi_system_table *g_st;
efi_boot_services *g_bs;
char g_log[LOG_CAPACITY];
uint32_t g_log_len;

void out(const char *s) {
    char16 buf[130];
    uint32_t n = 0;
    for (; *s; ++s) {
        if (g_log_len < LOG_CAPACITY) g_log[g_log_len++] = *s;
        if (*s == '\n') buf[n++] = '\r';
        buf[n++] = (char16)(uint8_t)*s;
        if (n >= 126) {
            buf[n] = 0;
            g_st->con_out->output_string(g_st->con_out, buf);
            n = 0;
        }
    }
    if (n) {
        buf[n] = 0;
        g_st->con_out->output_string(g_st->con_out, buf);
    }
}

void out_hex(uint64_t v) {
    static const char digits[] = "0123456789abcdef";
    char b[19] = "0x";
    for (int i = 0; i < 16; ++i)
        b[2 + i] = digits[(v >> (60 - 4 * i)) & 0xf];
    b[18] = 0;
    out(b);
}

/* " NAME=0x..." in one call */
void out_kv(const char *name, uint64_t v) {
    out(name);
    out_hex(v);
}

/* `digits` hex digits without a prefix, for PCI locations and IDs. */
void out_hexw(uint64_t v, int digits) {
    static const char hex[] = "0123456789abcdef";
    char b[17];
    for (int i = 0; i < digits; ++i)
        b[i] = hex[(v >> (4 * (digits - 1 - i))) & 0xf];
    b[digits] = 0;
    out(b);
}

void out_dec(uint64_t v) {
    char b[21];
    int i = 20;
    b[i] = 0;
    do {
        b[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    out(&b[i]);
}

void out_status(const char *what, efi_status st) {
    out("[Q8B] ERROR: ");
    out(what);
    out(" failed, status ");
    out_hex(st);
    out("\n");
}

int guid_eq(const efi_guid *a, const efi_guid *b) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (unsigned i = 0; i < sizeof(*a); ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}
