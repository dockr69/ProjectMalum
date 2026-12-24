/* A window with a CAMetalLayer for mc_bench (macOS). */
#ifndef MC_WINDOW_H
#define MC_WINDOW_H
#ifdef __APPLE__
/* the layer, or NULL; 'fullscreen': without a title, over the menu bar */
void *mc_window_open(int width, int height, int fullscreen);
void mc_window_events(void);
#else /* offscreen only */
static inline void mc_window_events(void) {}
#endif
#endif
