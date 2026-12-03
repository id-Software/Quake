/* Native XGL platform boundary; GPL-2.0-or-later. */
#ifndef XGL_BACKEND_H
#define XGL_BACKEND_H
#include <X11/Xlib.h>
void XGLB_Init(Display *display, Window window, int width, int height);
void XGLB_Shutdown(void);
void XGLB_Resize(int width, int height);
/* The buffer switch may be on a thread of its own (xgl_smp.h). While
 * SwitchBusy returns nonzero that thread is inside XGL and nothing else may
 * call XGL or Xlib; SwitchFinish waits until it is not. ReadInput belongs to
 * the window code: the backend calls it just before it hands a switch over,
 * to take in what X input has arrived without acting on it. */
int XGLB_SwitchBusy(void);
void XGLB_SwitchFinish(void);
void XGL_ReadInput(void);
extern unsigned char xgl_palette[768];
#endif
