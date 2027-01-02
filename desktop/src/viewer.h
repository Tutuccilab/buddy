/* viewer.h - the image canvas: a stack of layers (images, label masks, points, shapes) shown over each other, with
   zoom, pan, a z slider, and painting in label masks. It plays the part napari played for the plugin. */
#ifndef VIEWER_H
#define VIEWER_H
#include "ui.h"
#include "json.h"
#include "image.h"

typedef enum { LAYER_IMAGE, LAYER_LABELS, LAYER_POINTS, LAYER_SHAPES } LayerKind;
typedef enum { BLEND_ADDITIVE, BLEND_TRANSLUCENT } Blend;
typedef enum { SYM_RING, SYM_DISC, SYM_CROSS, SYM_SQUARE, SYM_TEXT, SYM_DOT } Symbol;      /* SYM_DISC: a thin circle, SYM_DOT: a small filled dot */
typedef enum { SHAPE_LINE, SHAPE_ELLIPSE, SHAPE_BOX } ShapeKind;
typedef enum { COLORS_RANDOM, COLORS_BUDS } LabelColors;       /* a colour per label, or bud masks: 1 red, 3 faint white */
typedef enum { TOOL_PAN, TOOL_PAINT, TOOL_ERASE, TOOL_FILL, TOOL_PICK, TOOL_LINE } Tool;

typedef struct { float z, y, x, size; Color color; char *tip, *text; i32 cell, other; bool ring; } VPoint;       /* position of the centre, in pixels of the image; cell: the label it is about, other: a second one (0: none); ring: a mark that also has a ring at its own place, for what is in no mask */
typedef struct { ShapeKind kind; float y0, x0, y1, x1; Color edge, face; float width; double born; } VShape;    /* born: see Layer */

typedef struct Layer {
    char *name;
    LayerKind kind;
    bool visible;
    double opacity;
    bool quiet;                    /* points: the rings come up only when zoomed in or when the layer is selected (the dots of another layer mark the same places) */
    bool by_hand;                  /* opacity, contrast, colour or blending was set by hand: the automatic balance of the channels leaves this layer alone */
    Blend blend;
    char group[16], channel[48];   /* for the layer groups of the Correct images panel */
    double born, lit;              /* when it came into view: its points pop up (born), its row in the list lights up (lit). 0: long ago */
    int wanted;                    /* visibility before a group check box hid it (-1: not hidden that way) */
    /* images and labels: d planes of h x w. Images are U8, U16 or F32; labels U8 or I32 */
    Arr data, proj;                /* proj: maximum projection, made when it is first shown */
    int cmap;                      /* index in viewer_colormaps */
    double lo, hi, range_lo, range_hi, auto_lo, auto_hi;
    bool recalled;                 /* the contrast remembered for a layer of this name has been looked up */
    bool flat;                     /* an image without a z-stack to read */
    int needed;                    /* 1: Spot tuning waits for the z-stack of this projection; -1: it could not be read */
    u8 *lut;
    double lut_lo, lut_hi;
    PType file_type;               /* labels: the type the file had, used again when saving */
    LabelColors colors;
    bool contour, editable;
    i32 selected;                  /* the label that is painted */
    int brush;                     /* diameter in pixels */
    /* points */
    struct { VPoint *v; int n, cap; } points;
    Symbol symbol;
    bool has_z;                    /* false: shown on every plane */
    int z_range;                   /* shown on the planes within this distance */
    /* shapes */
    struct { VShape *v; int n, cap; } shapes;
} Layer;

typedef struct { int y0, x0, y1, x1; } Area;               /* pixels y0..y1-1, x0..x1-1 */

typedef struct Change Change;
typedef struct Viewer {
    struct { Layer **v; int n, cap; } layers;      /* the first is drawn first (at the bottom) */
    Layer *selected;
    Layer *doomed;                 /* to be removed from the view at the start of the next frame */
    int w, h, nz;                  /* size of the largest layer */
    int z;
    bool max_proj;
    double zoom, ox, oy;           /* pixel of the image at the top left corner of the canvas */
    double want_zoom, zoom_t;      /* the wheel: the zoom that is on its way, around this point of the window. 0: none */
    int zoom_mx, zoom_my;
    double go_since, go_from[3], go_to[3];      /* the view glides (0: not): log zoom and the image point in the middle, y and x */
    bool three;                    /* the 3D view is wanted (view3d.c); it is there once a z-stack is */
    double voxel_z, voxel_xy;      /* size of a voxel in nm, 0: not known */
    long looks;                    /* counts what changes the picture of the layers */
    bool fit;                      /* fit the image in the canvas at the next frame */
    int fit_w, fit_h;              /* the canvas and the view of the last fit: while the view is still that one, */
    double fit_zoom, fit_ox, fit_oy;   /* it is fitted again when the canvas changes size */
    Tool tool;
    bool areas;                    /* Spot tuning is in view: an area can be drawn, by area_wanted (the next drag) or with Shift */
    bool picking, pick_drag;       /* Shift + drag (or a click) takes cells for the plots, see viewer_picked */
    bool area_wanted, area_on, area_drag, area_new;      /* area_new: just drawn, for the panel to see */
    Area area;
    Layer *lines;                  /* the shapes layer the line tool draws in */
    long emptied;                  /* counts how often it was cleared: the same number means the same image */
    long edits;                    /* counts every change to a mask or a drawn line */
    char status[400];              /* what is under the mouse */
    /* inside */
    u32 *comp, *mip[3];
    int comp_w, comp_h;
    bool comp_all, mips_old;
    int dx0, dy0, dx1, dy1;        /* the part of comp that is out of date */
    struct { Change *v; int n, cap; } undo, redo;
    int group;
    bool projections, want_stacks;     /* opened as maximum projections of stacks that can be read; the user wants the stacks (they arrive one by one) */
    bool stroke, panning, lining;
    int grab, grab_part;           /* the drawn line being dragged (-1 = none) and by what: 0 = whole line, 1 = first end, 2 = second end */
    VShape grab_from;              /* that line before the drag, with the mouse position of the grab in grab_y, grab_x */
    double grab_y, grab_x;
    double last_y, last_x, line_y, line_x, pan_x, pan_y, press_x, press_y;
    u8 *touched;
    struct { int *v; int n, cap; } stroke_idx;
    struct { i32 *v; int n, cap; } stroke_old;
    Rect canvas;
} Viewer;

extern const char *const viewer_colormaps[];
extern const int viewer_colormap_count;
int viewer_colormap(const char *name);                     /* gray when the name is unknown */
Color viewer_colormap_color(int cmap);
Color viewer_marker_color(int cmap, bool in_cell);         /* for spot markers of a channel shown in that colormap: a light shade that
                                                              stands out on the signal of the same colour; duller outside the cells */
Json *viewer_setting(const char *key);                    /* one remembered setting, NULL when it was never set */
void viewer_setting_set(const char *key, Json *value);
void viewer_settings_save(void);                           /* writes the remembered contrast limits when they changed */
/* Optional, set by the panel that owns the layers: the box of a group in the layer list then asks group_shown for its
   state and tells group_show when clicked (list group: 0 masks and buds, 1 spots, 2 filtered, 3 raw, 4 images, 5 other),
   so that the choice can be remembered for the next image. Without them the box just shows or hides the layers. */
extern bool (*viewer_group_shown)(int list_group);
extern void (*viewer_group_show)(int list_group, bool on);
/* the same for the row of a spot channel */
extern bool (*viewer_channel_shown)(const char *channel);
extern void (*viewer_channel_show)(const char *channel, bool on);
void viewer_fold_arrow(double x, double y, Id id, bool folded);
Rect viewer_image_part(const Viewer *v);                   /* the part of the canvas that shows the image */
void viewer_draw_large(Viewer *v, u32 *px, Rect part, int k);      /* that part once more, k times as large (flat view) */
void viewer_distinct_colormaps(const char *const *wanted, int n, const char **out);   /* a colour of its own for every channel */
Color viewer_label_color(i32 label);

Viewer *viewer_new(void);
void viewer_clear(Viewer *v);                              /* removes all layers */
Layer *viewer_add_image(Viewer *v, const char *name, Arr data, const char *colormap);    /* takes the array over */
Layer *viewer_add_labels(Viewer *v, const char *name, Arr data, LabelColors colors);     /* takes the array over (converted to U8 / I32) */
Layer *viewer_add_points(Viewer *v, const char *name, Symbol symbol);
Layer *viewer_add_shapes(Viewer *v, const char *name);
void viewer_point(Layer *l, double z, double y, double x, double size, Color c, const char *tip, const char *text);
void viewer_shape(Layer *l, ShapeKind kind, double y0, double x0, double y1, double x1, Color edge, Color face, double width);
void viewer_points_clear(Layer *l);
void viewer_shapes_clear(Layer *l);
Layer *viewer_find(Viewer *v, const char *name);
void viewer_remove(Viewer *v, Layer *l);
void viewer_move_after(Viewer *v, Layer *l, Layer *below);  /* l is drawn just above `below` */
void viewer_add_from(Viewer *v, Viewer *from);             /* the layers that a background job made, on top */
void viewer_stack_arrived(Viewer *v, Layer *l, Arr stack);
void viewer_best_plane(Viewer *v);
void viewer_take(Viewer *v, Viewer *from);                /* all layers of `from` replace those of v; `from` is freed */
void viewer_changed(Viewer *v);                            /* a layer changed: draw the picture again */
void viewer_select(Viewer *v, Layer *l);
void viewer_go_to(Viewer *v, int y0, int x0, int y1, int x1);      /* glide to this part of the image */
extern void (*viewer_undone)(void);                        /* after an undo or redo that changed a mask of the cells */
i32 viewer_label_at(const Layer *l, int z, int y, int x);
/* replace the whole mask of a label layer (I32 or U8 values as the layer holds them); can be undone. Changes made
   between viewer_group_begin and _end are undone together. */
void viewer_group_begin(Viewer *v);
void viewer_group_end(Viewer *v);
void viewer_replace(Viewer *v, Layer *l, const void *values);
void viewer_undo(Viewer *v);
void viewer_redo(Viewer *v);
void viewer_forget_undo(Viewer *v);
void viewer_lines_clear(Viewer *v);                        /* removes the drawn lines (v->lines) */

extern void (*viewer_picked)(Viewer *v, Area a, bool click);   /* cells were asked for with Shift: those in this area, or the one at its corner */
extern void (*viewer_clicked)(Viewer *v, i32 label);       /* a click with the move tool: the cell under it, 0: none */

/* the parts of the window */
extern bool (*viewer_empty)(Rect r);
extern void (*viewer_over)(Viewer *v, Rect r);              /* drawn over the layers of an open image */
extern bool viewer_no_fade;                                 /* what viewer_over draws changes by itself: no fading from the last picture */
void viewer_wipe(void);                                     /* the next picture takes the place of this one from left to right */                       /* draws the canvas while no image is open; false: the card with the first steps */
void viewer_canvas(Viewer *v, Rect r);
/* for the 3D view: the images and masks of one plane in one picture (v->w x v->h, NULL: not wanted), and how the shown z-stacks are to be drawn
   (contrast, colour and balance as in 2D), from the bottom up; returns their number */
typedef struct { Layer *layer; double lo, hi, bend, opacity; Color color; bool over; } StackLook;
int viewer_flat_picture(Viewer *v, u32 *out, StackLook *stacks, int most);
void viewer_picture(Viewer *v, u32 *out, bool masks);      /* the images as they are shown now, with or without the masks: v->w x v->h pixels */
bool viewer_stack_to_come(const Viewer *v, const Layer *l);   /* a projection of a z-stack that can be read */
bool viewer_stack_missing(const Viewer *v);                /* a shown layer has a z-stack that is not read yet */
void viewer_corners(double x0, double y0, double x1, double y1, Color c, double near);     /* a box, only its corners */
Color viewer_phase_color(const char *phase);
Rect viewer_phase(double x, double y, const char *phase, double alpha);      /* the letters of a cell cycle phase, their middle there; returns their place */
void viewer_text(int x, int y, const char *s, Color c);    /* small, with a dark outline */
void viewer_dims(Viewer *v, Rect r);                       /* the z slider and "max projection" */
void viewer_layer_list(Viewer *v, Rect r);
void viewer_layer_controls(Viewer *v, Rect *col);          /* cut off the top of a column */
void viewer_keys(Viewer *v);                               /* the shortcuts */
#endif
