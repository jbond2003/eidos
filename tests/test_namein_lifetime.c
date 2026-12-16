/* Exercise the actual overlay hook and UI cache without a renderer or ROM. */
#include <stdint.h>
#include <string.h>

struct PrintQueue;
struct NameinGraphicCallback;
static unsigned frame, done;
unsigned bw_input_frame_number(void) { return frame; }
int eidos_ui_enabled(void) { return 1; }
void NAMEIN_GRAPHIC_RunCallback(struct NameinGraphicCallback *p) { (void)p; }
void NAMEIN_GRAPHIC_DrawDisplay(unsigned char *p) { (void)p; }
unsigned PRINTSYS_QUE_Main(struct PrintQueue *p) { (void)p; return 0; }
void NAMEIN_GRAPHIC_FlushIconOam(unsigned char *p) { (void)p; }
unsigned NAMEIN_GRAPHIC_GetCallbackState(struct NameinGraphicCallback *p) { (void)p; return done; }
extern int NAMEIN_GRAPHIC_Main(int, int, int, unsigned char *);
extern const void *bw_ui_namein_now(void);

int main(void)
{
    /* The stub display and print queue both accept null pointers. */
    uintptr_t storage[0x300 / sizeof(uintptr_t)] = {0};
    unsigned char *work = (unsigned char *)storage;
    if (NAMEIN_GRAPHIC_Main(0, 0, 0, work) || bw_ui_namein_now() != work) return 1;
    frame++;
    done = 1;
    if (NAMEIN_GRAPHIC_Main(0, 0, 0, work) != 1) return 2;
    frame++; /* The end callback releases the grid and work on this step. */
    memset(work, 0xdd, sizeof storage);
    if (bw_ui_namein_now() != NULL) return 3;
    memset(work, 0, sizeof storage);
    done = 0;
    if (NAMEIN_GRAPHIC_Main(0, 0, 0, work) || bw_ui_namein_now() != work) return 4;
    frame += 3;
    return bw_ui_namein_now() != NULL ? 5 : 0;
}
