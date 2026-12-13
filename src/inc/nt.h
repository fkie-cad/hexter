#pragma once

#include <windows.h>

// ThreadBasicInformation (class 0) layout, not in the public SDK headers
typedef struct _HX_THREAD_BASIC_INFORMATION {
    LONG ExitStatus;
    PVOID TebBaseAddress;
    struct {
        HANDLE UniqueProcess;
        HANDLE UniqueThread;
    } ClientId;
    ULONG_PTR AffinityMask;
    LONG Priority;
    LONG BasePriority;
} HX_THREAD_BASIC_INFORMATION;

#define HX_THREAD_BASIC_INFORMATION_CLASS (0)

typedef LONG (NTAPI *NtQueryInformationThreadFn)(HANDLE thread, ULONG info_class, PVOID info, ULONG info_size, PULONG return_size);

// ProcessBasicInformation (class 0) layout
typedef struct _HX_PROCESS_BASIC_INFORMATION {
    LONG ExitStatus;
    PVOID PebBaseAddress;
    ULONG_PTR AffinityMask;
    LONG BasePriority;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR InheritedFromUniqueProcessId;
} HX_PROCESS_BASIC_INFORMATION;

#define HX_PROCESS_BASIC_INFORMATION_CLASS (0)
#define HX_PROCESS_WOW64_INFORMATION_CLASS (26) // returns the PEB32 address of a WOW64 process, 0 otherwise

typedef LONG (NTAPI *NtQueryInformationProcessFn)(HANDLE process, ULONG info_class, PVOID info, ULONG info_size, PULONG return_size);

// PEB heap list offsets, undocumented but stable since Windows XP
#define PEB64_NUMBER_OF_HEAPS_OFFSET (0xE8)
#define PEB64_PROCESS_HEAPS_OFFSET   (0xF0)
#define PEB32_NUMBER_OF_HEAPS_OFFSET (0x88)
#define PEB32_PROCESS_HEAPS_OFFSET   (0x90)

#ifdef _WIN64
#define PEB_NUMBER_OF_HEAPS_OFFSET PEB64_NUMBER_OF_HEAPS_OFFSET
#define PEB_PROCESS_HEAPS_OFFSET   PEB64_PROCESS_HEAPS_OFFSET
#else
#define PEB_NUMBER_OF_HEAPS_OFFSET PEB32_NUMBER_OF_HEAPS_OFFSET
#define PEB_PROCESS_HEAPS_OFFSET   PEB32_PROCESS_HEAPS_OFFSET
#endif
