/* A window with a CAMetalLayer for mc_bench (macOS). */
#ifndef MC_WINDOW_H
#define MC_WINDOW_H
#ifdef __APPLE__
/* the layer, or NULL; 'fullscreen': without a title, over the menu bar */
void *mc_window_open(int width, int height, int fullscreen);
void mc_window_events(void);
void mc_window_hide(void); /* for the check's own check: the frames must then be reported as not shown */
/* What the window server says of the window and the session: one line each, to say why nothing is seen. 0 when it does not have the window on the screen. */
int mc_window_describe(void);
/* Whether the colour (0 magenta, 1 green) is in the middle of the window's own picture (`display` 0) or of the
 * display's where the window is (1): 1 yes, 0 no, -1 it cannot be read (the display's needs the Screen Recording
 * permission). */
int mc_window_shows(int display, int colour);
#else /* offscreen only */
static inline void mc_window_events(void) {}
#endif
#endif
