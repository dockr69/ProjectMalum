/* QEMU-only stand-in for qebspil (qemu_smoke.py): a boot-services driver that opens its firmware the way
 * qebspil does, through its own LoadedImage->DeviceHandle, and prints what it read. Proves that
 * mq8b_start_qebspil gives a driver loaded from memory the boot volume. Never shipped to the board. */
#include "efi.h"

static const efi_guid kLoadedImageGuid = {
    0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const efi_guid kSimpleFsGuid = {
    0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

static void say(efi_system_table *st, const char16 *s) {
    st->con_out->output_string(st->con_out, (char16 *)s);
}

efi_status efi_main(efi_handle image, efi_system_table *st) {
    efi_boot_services *bs = st->boot_services;
    efi_loaded_image *li;
    efi_simple_file_system *fs;
    efi_file *root, *f;
    char16 text[40];
    uint64_t n = sizeof(text) - 2;
    if (bs->handle_protocol(image, &kLoadedImageGuid, (void **)&li) || !li->device_handle ||
        bs->handle_protocol(li->device_handle, &kSimpleFsGuid, (void **)&fs) || fs->open_volume(fs, &root) ||
        root->open(root, &f, u"\\firmware\\standin.txt", EFI_FILE_MODE_READ, 0)) {
        say(st, u"[QEBSPIL-STANDIN] no boot volume through LoadedImage->DeviceHandle\r\n");
        return EFI_NOT_FOUND;
    }
    efi_status rs = f->read(f, &n, text);
    f->close(f);
    text[rs ? 0 : n / 2] = 0;
    say(st, u"[QEBSPIL-STANDIN] read \\firmware\\standin.txt: ");
    say(st, text);
    say(st, u"\r\n");
    return EFI_SUCCESS;
}
