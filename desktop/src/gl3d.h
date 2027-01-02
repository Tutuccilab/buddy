/* gl3d.h - draws the 3D view on the graphics card, through the OpenGL of its driver (any make of card; opengl32.dll /
   libGL.so.1 are looked up when the 3D view is first opened, nothing is linked). view3d.c says what is to be drawn, and
   draws it with the processor when there is no card. All calls from the window's thread. */
#ifndef GL3D_H
#define GL3D_H
#include "base.h"

enum { SCENE_CHANNELS = 8 };
/* World coordinates: x and y in pixels of the image (pixel 0 lies between 0 and 1), z in the same unit, 0 = under the
   first plane. A ray belongs to a point (u, v) of the canvas, in pixels of the image from its middle:
   point(t) = o + u ou + v ov + t (d + u du + v dv); t grows towards the viewer. */
typedef struct {
    int w, h;                      /* of the picture, in pixels of the window */
    double zoom;                   /* pixels of the window per pixel of the image */
    float o[3], ou[3], ov[3], d[3], du[3], dv[3];
    float box0[3], box1[3];        /* the part of the stack that is drawn */
    float size[3];                 /* the whole stack */
    float part0[3], part[3];       /* the part of the stack that the loaded volumes hold: its corner and size */
    float step;                    /* between two samples along a ray */
    float near_t, far_t, cue;      /* what lies at far_t is darker by this share */
    float wall, wall_dense, rim, wall_lod;   /* the walls of the cells: strength 0..1, share taken away per unit of length, height of the bright upper edge */
    int n;
    struct {
        int slot;                  /* which of the loaded volumes */
        float a, b, bend, rgb[3];  /* brightness = (a value + b)^bend, 0..1; value 0..1 as loaded */
        float over;                /* 0: added to what is there; > 0: drawn over it with this opacity */
    } ch[SCENE_CHANNELS];
    float ground[3], back[3];      /* the floor where there is no picture; around the stack */
} Scene;

bool gl3d_start(void);                         /* false: there is no card that can do it (gl3d_name says why) */
const char *gl3d_name(void);
int gl3d_most(void);                           /* the largest side of a volume */
double gl3d_free_bytes(void);                  /* memory of the card that is free, < 0: it does not say */
bool gl3d_volume(int slot, int d, int h, int w);           /* room for a volume of bytes; false: it does not fit */
void gl3d_plane(int slot, int z, const u8 *values);
void gl3d_volume_free(int slot);
enum { GL3D_FLOOR, GL3D_WALLS };
void gl3d_picture(int which, int w, int h, const u32 *argb);       /* the floor, and the walls (colour times cover, cover) */
bool gl3d_draw(const Scene *s, double scale, u32 *out);            /* scale < 1: made smaller and enlarged (faster) */
void gl3d_forget(void);                        /* gives the memory of the card back */
#endif
