/* Console and log output shared by the Q8B UEFI loader's files (efi_out.c). Every line printed is also kept in
 * g_log, which the loader saves as \malum\probe.txt or \malum\boot.txt. */
#ifndef EFI_OUT_H
#define EFI_OUT_H

#include "efi.h"

#define LOG_CAPACITY 65536U

extern efi_system_table *g_st;
extern efi_boot_services *g_bs;
extern char g_log[LOG_CAPACITY];
extern uint32_t g_log_len;

void out(const char *s);
void out_hex(uint64_t v);
void out_kv(const char *name, uint64_t v); /* NAME then 0x... */
void out_hexw(uint64_t v, int digits);     /* `digits` hex digits without a prefix */
void out_dec(uint64_t v);
void out_status(const char *what, efi_status st);
int guid_eq(const efi_guid *a, const efi_guid *b);

/* Defined in efi_out.c: clang emits calls to these even with -ffreestanding. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

#endif
