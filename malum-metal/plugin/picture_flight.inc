/* picture_flight.inc - the picture in flight. Part of MalumV3DMetal.m, included by command_buffer.inc.
 *
 * -commit of a finished desktop picture hands its passes over and returns. A thread runs them,
 * then does the rest of -commit: the picture goes to the screen, the command buffer completes. The next -commit in
 * WindowServer waits for all of that, so the two never do it side by side. */
extern void *dispatch_queue_attr_make_with_qos_class(void *attr, unsigned qos, int priority);
static void *gPictureGroup; /* entered while a picture is in flight */
static _Thread_local BOOL t_rvPicture; /* this thread does the rest of a -commit */
static void rv_picture_wait(void) {
    if (gPictureGroup && !t_rvPicture) dispatch_group_wait(gPictureGroup, ~(uint64_t)0);
}
static void rv_picture_run(void *ctx) {
    MalumV3DCommandBuffer *cb = ctx;
    t_rvPicture = YES;
    mvk_plugin_run_picture();
    @autoreleasepool {
        rv_render_barrier(cb); /* its passes have run: only whether they failed */
        [cb rvCommitRest:NO];
        [cb release];
    }
    t_rvPicture = NO;
    dispatch_group_leave(gPictureGroup);
}
/* YES: the rest of cb's -commit is another thread's. After rv_picture_wait. */
static BOOL rv_picture_hand_over(MalumV3DCommandBuffer *cb) {
    static MalumDispatchQueue q; /* one thread of WindowServer composes */
    if (!gIsWindowServer || t_rvPicture || gDev.displayDirectedSwaps || !cb->_presentTex || cb->_cpuWrotePresent ||
        cb->_rvDrawableCount || cb->_rvDefer || cb->_status >= 2 || !mvk_plugin_screen_on())
        return NO;
    if (!gPictureGroup) gPictureGroup = dispatch_group_create();
    if (!q)
        q = dispatch_queue_create("com.malum.MalumV3DMetal.picture",
                                  dispatch_queue_attr_make_with_qos_class(NULL, 0x21 /* user interactive */, 0));
    if (!gPictureGroup || !q || !mvk_plugin_hand_over()) return NO;
    [cb retain];
    const struct rv_handlers scheduled = rv_handlers_take(&cb->_scheduled);
    rv_overlap_begin(&cb->_rvOverlap);
    __atomic_store_n(&cb->_status, (NSUInteger)3, __ATOMIC_RELEASE);
    rv_handlers_run(scheduled, cb, malum_invoke_block1);
    dispatch_group_enter(gPictureGroup);
    dispatch_async_f(q, cb, rv_picture_run);
    return YES;
}
