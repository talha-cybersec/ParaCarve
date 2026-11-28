#include "pc_util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

double pc_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void pc_die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "paracarve: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

void *pc_xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) pc_die("out of memory (%zu bytes)", n);
    return p;
}

void *pc_xcalloc(size_t n, size_t sz)
{
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p) pc_die("out of memory (%zu x %zu bytes)", n, sz);
    return p;
}

void *pc_xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) pc_die("out of memory (%zu bytes)", n);
    return q;
}

int pc_mkdir_p(const char *path)
{
    char buf[4096];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof buf) return -1;
    memcpy(buf, path, len + 1);
    for (size_t i = 1; i <= len; i++) {
        if (buf[i] == '/' || buf[i] == '\0') {
            char saved = buf[i];
            buf[i] = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
            buf[i] = saved;
        }
    }
    return 0;
}

int image_open(image_t *img, const char *path)
{
    memset(img, 0, sizeof *img);
    img->fd = open(path, O_RDONLY);
    if (img->fd < 0) return -1;
    struct stat st;
    if (fstat(img->fd, &st) != 0 || st.st_size <= 0) {
        close(img->fd);
        return -1;
    }
    img->size = (uint64_t)st.st_size;
    void *p = mmap(NULL, (size_t)img->size, PROT_READ, MAP_PRIVATE, img->fd, 0);
    if (p == MAP_FAILED) {
        close(img->fd);
        return -1;
    }
    img->data = (const uint8_t *)p;
    return 0;
}

void image_close(image_t *img)
{
    if (img->data) munmap((void *)img->data, (size_t)img->size);
    if (img->fd >= 0) close(img->fd);
    memset(img, 0, sizeof *img);
    img->fd = -1;
}

void u64vec_push(u64vec_t *a, uint64_t x)
{
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 256;
        a->v = pc_xrealloc(a->v, a->cap * sizeof *a->v);
    }
    a->v[a->n++] = x;
}

void u64vec_free(u64vec_t *a)
{
    free(a->v);
    a->v = NULL;
    a->n = a->cap = 0;
}
