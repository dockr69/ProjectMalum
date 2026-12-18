/* Spec gate G1a (efi_rproc.h): hands \malum\qebspilaa64.efi to the firmware as a boot-services driver. */
#include "efi_rproc.h"

#include "efi_out.h"

static const efi_guid kLoadedImageGuid = {
    0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

int mq8b_start_qebspil(efi_handle image, uint8_t *data, uint64_t size) {
    efi_loaded_image *self, *li;
    efi_handle driver = 0;
    efi_status st = g_bs->handle_protocol(image, &kLoadedImageGuid, (void **)&self);
    if (!st) st = g_bs->load_image(0, image, 0, data, size, &driver);
    g_bs->free_pool(data);
    if (st) return out_status("LoadImage of qebspil", st), 1;
    /* loaded from memory it has no device: give it ours, so it finds \firmware on this volume */
    st = g_bs->handle_protocol(driver, &kLoadedImageGuid, (void **)&li);
    if (st) return g_bs->unload_image(driver), out_status("LoadedImage of qebspil", st), 1;
    li->device_handle = self->device_handle;
    out("[Q8B] G1a starting qebspil; it starts the DSPs from \\firmware at ExitBootServices\n");
    st = g_bs->start_image(driver, 0, 0);
    if (st) return out_status("StartImage of qebspil", st), 1;
    out("[Q8B] G1a qebspil resident\n");
    return 0;
}
