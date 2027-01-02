/* view3d.h - the open image turned and zoomed as the stack it is. Only for looking: the masks are corrected in the flat
   image. The place in the image and the zoom are those of the Viewer (ox, oy, zoom), so both views show the same part. */
#ifndef VIEW3D_H
#define VIEW3D_H
#include "viewer.h"

void view3d_toggle(Viewer *v);
void view3d_leave(Viewer *v, bool at_once);
bool view3d_canvas(Viewer *v, Rect r);                     /* false: not in 3D (yet), the flat image is to be drawn */
bool view3d_zoom_at(Viewer *v, double factor, int mx, int my);
double view3d_room(void);                                  /* the zoom as a share of that of the flat image (smaller, so that the corners stay in view) */
double view3d_turn(void);                                  /* changes when the stack is turned */
void view3d_button(Viewer *v, Rect r);
void view3d_controls(Viewer *v, Rect r);                   /* in the place of the z slider */
void view3d_keys(Viewer *v);
void view3d_beside_step(bool running);                     /* once a frame: a step needs the memory of the card more than we do */
bool view3d_open(void);                                    /* it can be turned: everything is there */
void view3d_swing(bool on);
void view3d_report(Buf *b);                                /* for --test-run: what draws it, how sharp it was while it moved */
/* without a window: the flat view, turned; for tests/check_view3d.c */
bool view3d_picture(Viewer *v, int w, int h, double yaw, double tilt, u32 *out, bool card, double *seconds);
void view3d_draw_large(Viewer *v, u32 *px, int k);         /* the view as it is, k times as large as the canvas */
#endif
