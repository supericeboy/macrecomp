/* region.h - QuickDraw's regions and rectangles.
 *
 * Regions are Mac regions in guest memory, behind handles: size, bounding box, then for
 * every row where something changes the row and the columns that switch, ending in
 * 0x7FFF. The host provides the handles. */
#ifndef MACRECOMP_REGION_H
#define MACRECOMP_REGION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- from the host's Memory Manager ---- */
uint32_t mr_handle_new(uint32_t size);                  /* 0: no memory */
int      mr_handle_resize(uint32_t handle, uint32_t size);      /* 0: no memory */
void     mr_handle_dispose(uint32_t handle);
uint32_t mr_handle_size(uint32_t handle);

/* A region taken apart. rows[i] is where the columns col[first[i]..first[i+1]) switch;
 * columns are ascending and unique within a row, and rows ascend. */
typedef struct {
    int nrows, maxrows, ncols, maxcols;
    int16_t *row;
    int *first;                     /* nrows + 1 entries */
    int16_t *col;
} Shape;

void shape_init(Shape *s);
void shape_free(Shape *s);
void shape_clear(Shape *s);
void shape_rect(Shape *s, int top, int left, int bottom, int right);
void shape_row(Shape *s, int y, const int16_t *cols, int n);    /* appends; ignores an empty one */
void shape_read(Shape *s, uint32_t region_handle);
void shape_read_at(Shape *s, uint32_t region);          /* not behind a handle */
int  shape_write(const Shape *s, uint32_t region_handle);       /* 0: no memory */
int  shape_is_empty(const Shape *s);
void shape_offset(Shape *s, int dh, int dv);

enum { SECT, UNION, DIFF, XOR };
void shape_combine(Shape *out, const Shape *a, const Shape *b, int op);     /* out is neither */

void shape_inset(Shape *out, const Shape *in, int dh, int dv);

/* Walks down a shape: the columns that are on a row, as pairs [start, end). */
typedef struct { const Shape *s; int next, n; int16_t on[2048]; } Walk;
void walk_start(Walk *w, const Shape *s);
int  walk_to(Walk *w, int y);       /* rows must ascend; returns where the columns change next */

void rg_offset(uint32_t handle, int dh, int dv);
void rg_copy(uint32_t from, uint32_t to);               /* handles */

int rg_trap(uint16_t word);         /* carries out a region or rectangle call, or returns 0 */

#ifdef __cplusplus
}
#endif
#endif
