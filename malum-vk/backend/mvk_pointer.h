/* The helper's pointer file (malum-metal/pointer_file.h), read for the plug-in, which is compiled without the system's
 * headers. */
#ifndef MVK_POINTER_H
#define MVK_POINTER_H
#include "../../malum-metal/pointer_file.h"

/* What was last read. */
struct mvk_pointer {
    MalumPointer head; /* visible 0: none to draw */
    uint32_t image[MALUM_POINTER_SIDE * MALUM_POINTER_SIDE];
    uint32_t seq;
    uint64_t alive; /* ns: when 'seq' last changed */
};
/* Looks at the file once. owner: whose it may be, besides root's and ours. true: what is to be drawn changed. A file
 * that is not there, not right, or has not changed for 3 s hides the pointer. */
bool mvk_pointer_read(const char *path, uint32_t owner, uint64_t now, struct mvk_pointer *state);
/* Calls 'changed' from a queue of its own whenever the pointer does; from the first call on. */
void mvk_plugin_pointer_watch(void (*changed)(const MalumPointer *head, const uint32_t *image));
#endif
