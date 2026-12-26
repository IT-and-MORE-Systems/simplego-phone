/**
 * SimpleGo - cut_port.h
 * Power cut test: forced into every source of the device (gcc -include).
 * stdio, the heap and the clock of these sources are the test's: files lie
 * on ESP-IDF's FatFs on a RAM disk (cut_env.c), behind a buffer as the
 * device's C library has it, so an error of the card shows at fflush or
 * fclose; the heap is given back at every restart.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef CUT_PORT_H
#define CUT_PORT_H

#define _POSIX_C_SOURCE 200809L
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <io.h>

typedef struct cut_file cut_file_t;
cut_file_t *cut_fopen(const char *path, const char *mode);
size_t cut_fread(void *b, size_t s, size_t n, cut_file_t *f);
size_t cut_fwrite(const void *b, size_t s, size_t n, cut_file_t *f);
int cut_fseek(cut_file_t *f, long o, int w);
long cut_ftell(cut_file_t *f);
int cut_fflush(cut_file_t *f);
int cut_fsync(cut_file_t *f);
int cut_fclose(cut_file_t *f);
int cut_ftruncate(cut_file_t *f, long n);
int cut_fgetc(cut_file_t *f);
int cut_fputc(int c, cut_file_t *f);
int cut_remove(const char *path);
int cut_rename(const char *a, const char *b);
int cut_stat(const char *path, struct stat *st);
int cut_mkdir(const char *path);
void *cut_malloc(size_t n);
void *cut_calloc(size_t k, size_t n);
void *cut_realloc(void *p, size_t n);
void cut_free(void *p);
time_t cut_time(time_t *t);
int cut_log(const char *lvl, const char *tag, const char *fmt, ...);

#ifndef CUT_HARNESS
#undef FILE
#undef fileno
#undef stat
#define FILE cut_file_t
#define fopen(p, m) cut_fopen(p, m)
#define fread(b, s, n, f) cut_fread(b, s, n, f)
#define fwrite(b, s, n, f) cut_fwrite(b, s, n, f)
#define fseek(f, o, w) cut_fseek(f, (long)(o), w)
#define ftell(f) cut_ftell(f)
#define fflush(f) cut_fflush(f)
#define fclose(f) cut_fclose(f)
#define fgetc(f) cut_fgetc(f)
#define fputc(c, f) cut_fputc(c, f)
#define fileno(f) (f)
#define fsync(f) cut_fsync(f)
#define ftruncate(f, n) cut_ftruncate(f, (long)(n))
#define remove(p) cut_remove(p)
#define rename(a, b) cut_rename(a, b)
#define stat(p, s) cut_stat(p, s)
#define mkdir(p, m) cut_mkdir(p)
#define malloc(n) cut_malloc(n)
#define calloc(k, n) cut_calloc(k, n)
#define realloc(p, n) cut_realloc(p, n)
#define free(p) cut_free(p)
#define time(t) cut_time(t)
/* the device is no Windows program */
#undef _WIN32
/* the file store is part of the build, also where a host build leaves it out */
#include "sdkconfig.h"
#include "sg_files.h"
#endif

#endif
