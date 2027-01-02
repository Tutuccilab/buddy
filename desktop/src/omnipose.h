/* omnipose.h - cell and nucleus masks: the Omnipose networks and the reconstruction of masks from their output.
   Follows omnipose 1.1.4 (c) University of Washington, noncommercial licence; see LICENSES. */
#ifndef OMNIPOSE_H
#define OMNIPOSE_H
#include "nn.h"

typedef struct {
    double diameter;           /* typical object size in px; the image is scaled by diam_mean / diameter. 0 = not scaled */
    double rescale;            /* scale factor that overrides diameter; 0 = not set */
    double mask_threshold;
    double flow_threshold;     /* 0 = objects are not checked against their flow field */
    int min_size;              /* smaller objects are dropped (px) */
    bool tile;                 /* run the network on 224 px tiles */
    int niter;                 /* steps along the flow; 0 = chosen from the object size */
} OmniSettings;
OmniSettings omni_cells(void);         /* buddy's preset for S. cerevisiae: diameter 50, mask -3, flow 1, min size 10 */
OmniSettings omni_nuclei(void);        /* diameter 0, mask 0, flow 0, min size 10 */

/* The two input channels of a network. Cells (channels [1, 2] of buddy's composite): first = NULL, second = DIC.
   Nuclei (channels [0, 0]): first = DAPI maximum projection, second = NULL. NULL is an empty channel. */
typedef struct { float *v; int h, w, c; } Flows;       /* per pixel: flow y, flow x, distance (, boundary) */
Flows omnipose_flows(Net *net, const float *first, const float *second, int h, int w, const OmniSettings *s);
i32 *omnipose_masks(const Flows *f, const OmniSettings *s);                       /* h x w labels, 0 = background */
i32 *omnipose_run(Net *net, const float *first, const float *second, int h, int w, const OmniSettings *s);
double omni_scale(const OmniSettings *s);              /* the scale factor used */
#endif
