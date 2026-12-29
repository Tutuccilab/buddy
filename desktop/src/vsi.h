/* vsi.h - Olympus .vsi images (the pixels are in _<name>_/stack1/frame_t_0.ets, uncompressed tiles). */
#ifndef VSI_H
#define VSI_H
#include "image.h"
typedef struct Vsi Vsi;
Vsi *vsi_open(const char *path);
void vsi_close(Vsi *v);
const char *vsi_series(const Vsi *v);                          /* e.g. "CY5, CY3.5 NAR, CY3, DAPI" */
StrList vsi_channels(const Vsi *v);                            /* the filter names in channel order */
Arr vsi_read(Vsi *v, int channel);                             /* z-stack */
#endif
