/* pc_util.h - small helpers shared by every ParaCarve version:
 * wall-clock timer, checked allocation, memory-mapped disk image. */
#ifndef PC_UTIL_H
#define PC_UTIL_H

#include <stddef.h>
#include <stdint.h>

/* Wall-clock time in seconds (CLOCK_MONOTONIC). */
double pc_now(void);

void *pc_xmalloc(size_t n);
void *pc_xcalloc(size_t n, size_t sz);
void *pc_xrealloc(void *p, size_t n);
void pc_die(const char *fmt, ...);

/* Create a directory and any missing parents (like mkdir -p). */
int pc_mkdir_p(const char *path);

/* A read-only, memory-mapped disk image. */
typedef struct {
    const uint8_t *data;
    uint64_t size;
    int fd;
} image_t;

int  image_open(image_t *img, const char *path);
void image_close(image_t *img);

/* Growable array of uint64_t. */
typedef struct {
    uint64_t *v;
    size_t n, cap;
} u64vec_t;

void u64vec_push(u64vec_t *a, uint64_t x);
void u64vec_free(u64vec_t *a);

#endif
