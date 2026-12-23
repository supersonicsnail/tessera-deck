/* Native stand-in for ESP-IDF's heap_caps: plain malloc and free (PSRAM does not exist here). */
#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define MALLOC_CAP_INTERNAL 0
static inline void *heap_caps_malloc(size_t size, unsigned caps) {(void)caps;return malloc(size);}
static inline void heap_caps_free(void *ptr) {free(ptr);}
static inline size_t heap_caps_get_free_size(unsigned caps) {(void)caps;return 32u*1024*1024;}
