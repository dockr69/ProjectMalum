/* What the checks share. checks.c, checks_batch.c */
#include "../mvk.h"
#include "scene.h"
extern unsigned check_failed;
void expect(bool ok, const char *what);
uint32_t filled(uint64_t size, uint8_t value); /* a buffer of this byte */
/* a 32x32 colour attachment, stored, cleared to white if 'load' says to clear */
struct mfrp_attachment attachment(uint32_t handle, uint32_t format, uint32_t pitch, uint8_t load);
bool queued(const struct mfrp_pass_desc *d, struct mfrp_ticket *ticket);
bool pixels(uint32_t handle, uint32_t value); /* all 32x32 of them */
struct mfrp_pipeline *plain_pipeline(const char *vs, const char *fs);
bool step(struct mfrp_pipeline *pl, uint32_t target, uint32_t vertices, uint32_t source, const uint32_t scissor[4],
          struct mfrp_ticket *ticket);
uint32_t colour(float r, float g, float b); /* the four vertices of v_plain */
void checks_batch(void);
void checks_frame(void); /* checks_frame.c */
void checks_direct(void); /* checks_direct.c */
void checks_lasting(void); /* checks_lasting.c */
extern const bool test_has_screen; /* a surface stands for the screen (surface_host.c) */
void checks_flight(void);  /* checks_flight.c */
void checks_screen(void); /* checks_screen.c */
void checks_stays(void); /* checks_stays.c */
void checks_ycc(void); /* checks_ycc.c */
const uint32_t *test_screen_memory(void); /* surface_host.c */
