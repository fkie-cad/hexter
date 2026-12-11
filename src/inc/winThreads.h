#pragma once

#include <windows.h>

#define WOW64_TEB32_OFFSET (0x2000) // TEB32 follows TEB64 by two pages in a WOW64 process


typedef enum _THREAD_REGION_KIND {
    THREAD_REGION_KIND_TEB = 1,
    THREAD_REGION_KIND_STACK,
    THREAD_REGION_KIND_STACK64, // native 64-bit stack of a WOW64 thread
} THREAD_REGION_KIND;

typedef struct _THREAD_REGION {
    PVOID address; // TEB: TEB address, stack: AllocationBase of the stack reservation
    DWORD thread_id;
    THREAD_REGION_KIND kind;
} THREAD_REGION;

typedef struct _THREAD_REGIONS {
    THREAD_REGION* entries;
    size_t count;
    size_t capacity;
} THREAD_REGIONS;
