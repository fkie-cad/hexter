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
