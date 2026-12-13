#pragma once

#include <windows.h>

#define WOW64_TEB32_OFFSET (0x2000) // TEB32 follows TEB64 by two pages in a WOW64 process


typedef enum _THREAD_REGION_KIND {
    THREAD_REGION_KIND_TEB = 1,
    THREAD_REGION_KIND_STACK,
    THREAD_REGION_KIND_STACK64, // native 64-bit stack of a WOW64 thread
    THREAD_REGION_KIND_PEB,
    THREAD_REGION_KIND_PEB32,   // PEB32 of a WOW64 process
    THREAD_REGION_KIND_HEAP,
    THREAD_REGION_KIND_HEAP64,  // native 64-bit heap of a WOW64 process
} THREAD_REGION_KIND;

typedef struct _THREAD_REGION {
    PVOID address; // TEB / PEB: its address, stack / heap: AllocationBase of the reservation
    DWORD id; // TEB / stack: thread id, heap: index in PEB.ProcessHeaps
    THREAD_REGION_KIND kind;
} THREAD_REGION;

typedef struct _THREAD_REGIONS {
    THREAD_REGION* entries;
    size_t count;
    size_t capacity;
} THREAD_REGIONS;
