#pragma once
#include <stdlib.h>
#include <new>
#define MALLOC_CAP_SPIRAM (1<<22)
#define MALLOC_CAP_8BIT   (1<<0)
extern "C" void* heap_caps_malloc(size_t, int);
extern "C" void  heap_caps_free(void*);
extern "C" bool   heap_caps_check_capability(void*, int);
