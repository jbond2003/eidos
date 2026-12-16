#ifndef EIDOS_MENU_BATCH_H
#define EIDOS_MENU_BATCH_H

/* Module-to-host wire format, three little-endian words per clipped rectangle. */
enum { MENU_CHUNK = 8192, MENU_CAPACITY = 2 * MENU_CHUNK };
#ifdef EIDOS_XSDK_UI
#include "ui.h"
typedef struct { u32 xy, end, rgba; } MenuRect;
typedef struct {
    MenuRect rect[MENU_CAPACITY];
    unsigned count;
    int blank; /* no CPU base beneath these rectangles */
    int rows;  /* CPU base is transparent below this exclusive row */
} MenuBatch;

void menu_begin(EidosUiCanvas *canvas);
void menu_flush(void);
void menu_stop(void);
int menu_empty(void);
void menu_finish(int black);
int menu_restore(u8 *pixels, int width, int height);
const MenuBatch *menu_picture(void);
#endif
#endif
