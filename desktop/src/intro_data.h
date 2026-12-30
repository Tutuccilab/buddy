/* intro_data.h - what tools/mkintro.py packs into intro_data.c for the start-up animation. */
#ifndef INTRO_DATA_H
#define INTRO_DATA_H
enum { CELL_P = 96, HERO_M = 120, HERO_B = 70 };           /* side of a cell picture; directions in the outlines of the chosen cell */
typedef struct {
    int cells, spots, walls, routes, numbers, raw_bytes, packed_bytes;
    float hero[2], bud[2], rot, mother_arc[2], bud_arc[2];
} IntroHeader;
/* unpacked: numbers (16 bits): cells x (x, y, nucleus dx, dy in 0.1 pixel, has a nucleus), spots x (x, y, z, channel), the two
   outlines (0.01 pixel), the lengths of all walls and routes, their points (0.1 unit). Then five planes of all cell pictures:
   red, green and blue of the FISH picture, DAPI, DIC; 0..63, as differences from the left neighbour. */
extern const IntroHeader intro_header;
extern const char intro_alphabet[86], intro_packed[];
#endif
