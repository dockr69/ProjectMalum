/* Spec gate G1a: starting the board's DSPs (ADSP runs the fan and Type-C services) before ExitBootServices. */
#ifndef EFI_RPROC_H
#define EFI_RPROC_H

#include "efi.h"

/* Starts the image in data (\malum\qebspilaa64.efi: stephan-gh/qebspil, GPL-2.0, built separately) as a
 * boot-services driver. qebspil reads the installed DTB at load, picks the remoteprocs to start, and starts them
 * at ExitBootServices from \firmware\<firmware-name> on the volume it was loaded from, which is set to ours
 * here. Frees data. Returns nonzero (after printing why) if the driver did not start. */
int mq8b_start_qebspil(efi_handle image, uint8_t *data, uint64_t size);

#endif
