#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <tlhelp32.h>
#include <conio.h>
#include <intsafe.h>
#include <psapi.h>
#include <dbghelp.h>

#include "inc/nt.h"
#include "inc/winThreads.h"
#include "ProcessHandlerWin.h"
#include "Printer.h"
#include "Finder.h"
#include "utils/Helper.h"
#include "utils/Strings.h"

//#include "utils/win/processes.h"

#define PAGE_R_W_E ((PAGE_READONLY|PAGE_READWRITE|PAGE_WRITECOPY|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))

typedef int (MemInfoCallback)(HANDLE, MEMORY_BASIC_INFORMATION*, void*);
typedef MemInfoCallback *PMemInfoCallback;

size_t getAllocationSize(HANDLE process, const MEMORY_BASIC_INFORMATION* info);
size_t readProcessBlock(BYTE* base_addr, size_t base_off, size_t region_size, size_t n_size, HANDLE process,
                        uint8_t* block);
BOOL getNextPrintableRegion(HANDLE process, MEMORY_BASIC_INFORMATION* info, uint8_t** p, char* file_name, int print_s, PVOID last_base);
BOOL queryNextRegion(HANDLE process, uint8_t** p, MEMORY_BASIC_INFORMATION* info);
BOOL queryNextAccessibleRegion(HANDLE process, uint8_t** p, MEMORY_BASIC_INFORMATION* info);
BOOL queryNextAccessibleBaseRegion(HANDLE process, uint8_t** p, MEMORY_BASIC_INFORMATION* info);
size_t printMemoryBlock(HANDLE process, BYTE* base_addr, size_t base_off, size_t region_size, uint8_t* buffer);
size_t findNeedleInProcessMemoryBlock(BYTE* base_addr, size_t base_size, size_t offset, HANDLE process, FIND_CFG *find_cfg);
BOOL openSnapAndME(HANDLE* snap, MODULEENTRY32* me32, uint32_t pid, DWORD dwFlags);
BOOL openSnap(HANDLE* snap, uint32_t pid, DWORD dwFlags);
BOOL openME(HANDLE* snap, MODULEENTRY32* me32);
BOOL openProcessAndSnapAndME(HANDLE* process, HANDLE* snap, MODULEENTRY32* me32, uint32_t pid, DWORD dwFlags);
void initME32(MODULEENTRY32* me32);
BOOL addressIsInRegionRange(size_t address, size_t base, size_t size);
void ProcessHandler_cleanUp(HANDLE snap, HANDLE process);
BOOL openProcess(HANDLE* process, uint32_t pid);
Bool getProcessHeapListSnapshot(HANDLE* hHeapSnap, HEAPLIST32* hl, DWORD pid);
void listProcessHeapBlocks(uint32_t pid, ULONG_PTR base);
const char* getHEFlagString(DWORD flag);
const char* getHLFlagString(DWORD flag);
BOOL isKnownProtection(DWORD protect);
const char* getProtectString(DWORD protect);
MemInfoCallback printMemoryInfo;
int iterateProcessMemory(HANDLE process, MEMORY_BASIC_INFORMATION* info, PMemInfoCallback cb, void* ctx);
const char* getMemoryStateString(DWORD state);
const char* getMemoryTypeString(DWORD type);
int printRegionProcessMemory(HANDLE process, BYTE* base_addr, size_t base_off, SIZE_T region_size, size_t found, FIND_CFG *find_cfg);
BOOL getRegion(size_t address, HANDLE process, MEMORY_BASIC_INFORMATION* info, uint8_t** info_p);
BOOL getRegionName(HANDLE process, PVOID base, char* file_name);
BOOL isAccessibleRegion(MEMORY_BASIC_INFORMATION* info);
void printModuleRegionInfo(MEMORY_BASIC_INFORMATION* info, const char* file_name, HANDLE process);
void printRunningProcessInfo(PROCESSENTRY32* pe32);

static WORD wOldColorAttrs;
static HANDLE hStdout;
static CONSOLE_SCREEN_BUFFER_INFO csbiInfo;

size_t getSizeOfProcess(uint32_t pid)
{
    size_t p_size = 0;
    HANDLE snap = INVALID_HANDLE_VALUE;
    MODULEENTRY32 me32;

    if ( !openSnapAndME(&snap, &me32, pid, TH32CS_SNAPMODULE) )
        return 0;

    p_size = me32.modBaseSize;

    CloseHandle(snap);

    return p_size;
}

/**
 * Try to hit accessible memory with start offset.
 * If not hit, set start to first accessible region.
 * Check if length fits in region, otherwise crop it to fit.
 *
 * @param pid uint32_t
 * @param start size_t*
 * @return uint8_t if there has been error output, flags a line break
 */
uint8_t makeStartHitAccessableMemory(uint32_t pid, size_t* start)
{
    uint8_t *p = NULL;
    MEMORY_BASIC_INFORMATION info;
    HANDLE process = NULL;
    PVOID base_addr;

    uint8_t info_line_break = 0;

    if ( !openProcess(&process, pid) )
        return 2;
    
    for ( p = NULL;
          VirtualQueryEx(process, p, &info, sizeof(info)) == sizeof(info);
          p += info.RegionSize )
    {
        if ( !isAccessibleRegion(&info) )
            continue;
        
        base_addr = info.BaseAddress;
        if ( *start < (size_t) base_addr )
            break;

        if ( addressIsInRegionRange(*start, (size_t) base_addr, info.RegionSize) )
        {
//            info_line_break = keepLengthInModule(p, &info, process, *start, &g_print_flags.block_length);
            CloseHandle(process);
            return info_line_break;
        }
    }

    if ( p == NULL )
    {
        CloseHandle(process);
        return 2;
    }

    if ( VirtualQueryEx(process, p, &info, sizeof(info)) != sizeof(info) )
    {
        CloseHandle(process);
        return 3;
    }

    if ( (*start) > 0 )
    {
        printf("Info: Start offset 0x%zx does not hit a module!\nSetting it to 0x%p!\n", (*start), info.BaseAddress);
        info_line_break = 1;
    }
    (*start) = (size_t) info.BaseAddress;

    CloseHandle(process);
    
    return info_line_break;
}

/**
 * Calculate the size of the allocation that contains info->BaseAddress.
 * An allocation is the contiguous run of regions sharing info->AllocationBase,
 * including reserved, guard and no-access regions (e.g. section gaps, stack reserve).
 * For a MEM_IMAGE allocation this equals the image's SizeOfImage.
 *
 * @param process HANDLE
 * @param info MEMORY_BASIC_INFORMATION* any region of the allocation
 * @return size_t allocation size in bytes, 0 for free memory
 */
size_t getAllocationSize(HANDLE process, const MEMORY_BASIC_INFORMATION* info)
{
    MEMORY_BASIC_INFORMATION region;
    uint8_t* allocation_base = (uint8_t*) info->AllocationBase;
    uint8_t* p = allocation_base;

    if ( info->State == MEM_FREE )
        return 0;

    while ( VirtualQueryEx(process, p, &region, sizeof(region)) == sizeof(region) )
    {
        if ( region.State == MEM_FREE || region.AllocationBase != info->AllocationBase )
            break;
        p = (uint8_t*) region.BaseAddress + region.RegionSize;
    }

    return (size_t) (p - allocation_base);
}

BOOL listProcessModules(uint32_t pid)
{
    uint16_t i = 0;
    HANDLE snap = INVALID_HANDLE_VALUE;
    MODULEENTRY32 me32;

    if ( !openSnapAndME(&snap, &me32, pid, TH32CS_SNAPMODULE))
        return FALSE;

    printf("List of modules:\n");
    printf("[Process ID | g count | p count | Base address | Base size]\n");
    do
    {
        i++;

        printf("%2u. Module: %s\n", i, me32.szModule);
        printf("    - Path = %s\n", me32.szExePath);
        printf("    - 0x%08lX |", me32.th32ProcessID);
        printf(" 0x%04lX |", me32.GlblcntUsage);
        printf(" 0x%04lX |", me32.ProccntUsage);
        printf(" 0x%p |", me32.modBaseAddr);
        printf(" 0x%lx\n", me32.modBaseSize);
    }
    while ( Module32Next(snap, &me32) );
    printf("\n");

    CloseHandle(snap);

    return TRUE;
}

BOOL listProcessThreads(size_t pid)
{
    HANDLE snap = INVALID_HANDLE_VALUE;
    THREADENTRY32 te32;
    uint16_t i = 0;

    if ( !openSnap(&snap, (uint32_t)pid, TH32CS_SNAPTHREAD) )
        return FALSE;

    memset(&te32, 0, sizeof(THREADENTRY32));
    te32.dwSize = sizeof(THREADENTRY32);

    if ( !Thread32First(snap, &te32) )
    {
        printf("Error: Thread32First\n");
        CloseHandle(snap);
        return FALSE;
    }

    printf("List of threads:\n");
    printf("nr | ThreadID   | OwnerProcessID | BasePri\n");
    printf("------------------------------------------\n");
    do
    {
        if ( te32.th32OwnerProcessID == pid )
        {
            i++;
            printf("%2u | 0x%-8lx | %14lu | %7lu\n",
                    i, te32.th32ThreadID, te32.th32OwnerProcessID, te32.tpBasePri);
        }
    }
    while ( Thread32Next(snap, &te32) );
    printf("\n");

    CloseHandle(snap);
    return TRUE;
}

int writeProcessMemory(uint32_t pid, uint8_t* payload, uint32_t payload_ln, size_t start)
{
    HANDLE process;
    MEMORY_BASIC_INFORMATION info;
    uint8_t* info_p = NULL;

    PVOID base_addr = (PVOID) start;
    BOOL s;
    SIZE_T bytes_written = 0;
    DWORD old_protect = 0;
    int ret = 0;

    if ( !openProcess(&process, pid) )
        return 1;

    s = getRegion(start, process, &info, &info_p);
    if ( !s )
    {
        printf("Error: No region hit for writing\n");
        CloseHandle(process);
        return 2;
    }

    BOOL protect_changed = VirtualProtectEx(process, base_addr, payload_ln, PAGE_EXECUTE_READWRITE, &old_protect);
    if ( !protect_changed )
    {
        EPrint(" - VirtualProtect at 0x%p! (0x%lx)\n", base_addr, GetLastError());
    }

    s = WriteProcessMemory(process, base_addr, payload, payload_ln, &bytes_written);
    if ( !s || bytes_written != payload_ln )
    {
        EPrint(" - WriteProcessMemory %zu/%u bytes at 0x%p! (0x%lx)\n", bytes_written, payload_ln, base_addr, GetLastError());
        ret = 3;
    }
    
    if ( protect_changed && !VirtualProtectEx(process, base_addr, payload_ln, old_protect, &old_protect) )
    {
        EPrint(" - VirtualProtect at 0x%p! (0x%lx)\n", base_addr, GetLastError());
    }

    CloseHandle(process);

    return ret;
}

/**
 *
 * @param pid
 * @param start size_t absolute start offset
 * @param skip_bytes
 * @param needle
 * @param needle_ln
 * @return
 */
BOOL printProcessRegions(uint32_t pid, size_t start, uint32_t skip_bytes, FIND_CFG *find_cfg)
{
    HANDLE process;
    MEMORY_BASIC_INFORMATION info;
    BOOL s;
    int print_s = 0;
    uint8_t *info_p = NULL;
    PVOID last_base = 0;

    size_t base_off;
    size_t found = FIND_FAILURE;

    char file_name[PATH_MAX] = {0};
    
    //p_needle = find_cfg->needle;
    //p_needle_ln = find_cfg->needle_ln;

    if ( !openProcess(&process, pid) )
        return FALSE;

    s = getRegion(start, process, &info, &info_p);
    if ( !s )
    {
        printf("ERROR: No region hit!\n");
        CloseHandle(process);
        return FALSE;
    }

    if ( g_print_flags.mode & MODE_FLAG_FIND )
    {
        if ( Finder_initFailure(find_cfg->needle, find_cfg->needle_ln, NULL) != 0 )
        {
            CloseHandle(process);
            return FALSE;
        }
    }

    getRegionName(process, info.AllocationBase, file_name);
    info_p = info.BaseAddress;
    last_base = info.AllocationBase;
//  base_off = start - (size_t) info.AllocationBase; // ?? why not info.BaseAddress ??
    base_off = start - (size_t) info.BaseAddress; //
    printModuleRegionInfo(&info, file_name, process);

    while ( s )
    {
        if ( (g_print_flags.mode&MODE_FLAG_FIND) )
        {
            found = findNeedleInProcessMemoryBlock(info.BaseAddress, info.RegionSize, base_off, process, find_cfg);
            if ( found == FIND_FAILURE )
            {
                if ( !getNextPrintableRegion(process, &info, &info_p, file_name, print_s, last_base) )
                    break;

                last_base = info.AllocationBase;
                base_off = 0;
                continue;
            }
            else
            {
                found = found - (uintptr_t) info.BaseAddress;
                base_off = normalizeOffset(found, &skip_bytes);
                Printer_setHighlightBytes(find_cfg->needle_ln);
                Printer_setHighlightWait(skip_bytes);
                skip_bytes = 0;
            }
        }

//        Printer_setSkipBytes(skip_bytes);
        print_s = printRegionProcessMemory(process, info.BaseAddress, base_off, info.RegionSize, found, find_cfg);

        if ( !getNextPrintableRegion(process, &info, &info_p, file_name, print_s, last_base) )
            break;

        if ( print_s == 1 )
            printModuleRegionInfo(&info, file_name, process);
        last_base = info.AllocationBase;
        base_off = 0;
    }

    CloseHandle(process);
    Finder_cleanUp();

    return TRUE;
}

void printModuleRegionInfo(MEMORY_BASIC_INFORMATION* info, const char* file_name, HANDLE process)
{
    uint8_t* allocation_base = (uint8_t*) info->AllocationBase;
    size_t allocation_size = getAllocationSize(process, info);
    const char* name = ( file_name[0] != 0 ) ? file_name : getMemoryTypeString(info->Type);

    printf("%s (0x%p - 0x%p):\n", name, allocation_base, allocation_base + allocation_size);
}

BOOL getNextPrintableRegion(HANDLE process, MEMORY_BASIC_INFORMATION* info, uint8_t** p, char* file_name,
                            int print_s, PVOID last_base)
{
    BOOL s;

    if ( print_s == 0 )
        s = queryNextAccessibleRegion(process, p, info);
    else
        s = queryNextAccessibleBaseRegion(process, p, info);

    if ( !s )
        return FALSE;

    getRegionName(process, info->AllocationBase, file_name);
    if ( last_base != info->AllocationBase )
    {
        if ( !confirmContinueWithNextRegion(file_name, (uintptr_t) info->AllocationBase) )
            return FALSE;
    }
    return TRUE;
}

BOOL queryNextAccessibleRegion(HANDLE process, uint8_t** p, MEMORY_BASIC_INFORMATION* info)
{
    BOOL s;
    s = queryNextRegion(process, p, info);

    while ( s )
    {
        if ( !isAccessibleRegion(info) )
            s = queryNextRegion(process, p, info);
        else
            break;
    }
    return s;
}

BOOL queryNextAccessibleBaseRegion(HANDLE process, uint8_t** p, MEMORY_BASIC_INFORMATION* info)
{
    BOOL s;
    PVOID old_base;

    old_base = info->AllocationBase;
    s = queryNextRegion(process, p, info);

    while ( s )
    {
        if ( old_base == info->AllocationBase || !isAccessibleRegion(info) )
            s = queryNextRegion(process, p, info);
        else
            break;
    }
    return s;
}

BOOL queryNextRegion(HANDLE process, uint8_t** p, MEMORY_BASIC_INFORMATION* info)
{
    SIZE_T query_size = 0;

    *p += info->RegionSize;
    query_size = VirtualQueryEx(process, *p, info, sizeof(*info));

    if ( query_size != sizeof(*info) )
        return FALSE;

    return TRUE;
}

BOOL getRegionName(HANDLE process, PVOID base, char* file_name)
{
    const DWORD f_path_size = PATH_MAX;
    char f_path[PATH_MAX] = {0};
    DWORD s;

//    GetModuleBaseNameA(process, base, f_path, f_path_size); // sometimes not valid
    s = GetMappedFileNameA(process, base, f_path, f_path_size);
    if ( s == 0 )
    {
        file_name[0] = 0;
        return FALSE;
    }
    f_path[f_path_size-1] = 0;
    getFileName(f_path, file_name);

    return TRUE;
}

/**
 *
 * @param process
 * @param base_addr BYTE* base of module
 * @param base_off uint32_t base offset in module to start printing at
 * @param region_size SIZE_T size of region in module
 * @param found size_t if something has been searched, the found offset.
 * @return int 0 if end of block is reached, 1 if forced to quit
 */
int printRegionProcessMemory(HANDLE process, BYTE* base_addr, size_t base_off, SIZE_T region_size, size_t found, FIND_CFG *find_cfg)
{
    size_t n_size = 0;
    uint8_t buffer[BLOCK_SIZE] = {0};
    char input;
    uint32_t skip_bytes;
    int s = 0;

    n_size = printMemoryBlock(process, base_addr, base_off, region_size, buffer);
    base_off += n_size;

    if ( !(g_print_flags.mode&MODE_FLAG_CONTINUOUS_PRINTING) )
        return 1;

    if ( base_off == region_size )
        return 0;

    while ( n_size > 0 && n_size == g_print_flags.block_length )
    {
        input = (char)_getch();

        if ( input == ENTER )
            n_size = printMemoryBlock(process, base_addr, base_off, region_size, buffer);
        else if ( (g_print_flags.mode&MODE_FLAG_FIND) && input == NEXT )
        {
            found = findNeedleInProcessMemoryBlock(base_addr, region_size, found + find_cfg->needle_ln, process, find_cfg);
            if ( found == FIND_FAILURE )
            {
                s = 0;
                break;
            }
            found -= (uintptr_t) base_addr;
            base_off = normalizeOffset(found, &skip_bytes);
            Printer_setHighlightBytes(find_cfg->needle_ln);
            Printer_setHighlightWait(skip_bytes);
            skip_bytes = 0;

            printf("\n");
//            SetConsoleTitle();
            n_size = printMemoryBlock(process, base_addr, base_off, region_size, buffer);
        }
        else if ( input == QUIT )
        {
            s = 1;
            break;
        }
        else if ( input != ENTER )
            continue;
        
        base_off += n_size;

        if ( base_off == region_size )
        {
            s = 0;
            break;
        }
    }

    return s;
}

/**
 *
 * @param process HANDLE
 * @param base_addr BYTE*
 * @param base_off size_t
 * @param region_size DWORD
 * @param buffer uint8_t*
 * @return
 */
size_t
printMemoryBlock(HANDLE process, BYTE* base_addr, size_t base_off, size_t region_size, uint8_t* buffer)
{
//    size_t n_size = 0;
    size_t n_read = 0;
    size_t read_size = 0;
    size_t block_start = base_off;
    size_t end = block_start + g_print_flags.block_length;
    size_t p;
    size_t nr_of_parts = g_print_flags.block_length / BLOCK_SIZE;
    if ( g_print_flags.block_length % BLOCK_SIZE != 0 )
        nr_of_parts++;
    
    for ( p = 0; p < nr_of_parts; p++ )
    {
        DPrint("%zu / %zu\n", (p + 1), nr_of_parts);
        read_size = BLOCK_SIZE;
        if ( block_start + read_size > end )
            read_size = end - block_start;
        
        DPrint(" - read_size: %zu\n", read_size);

        memset(buffer, 0, BLOCK_SIZE);
    
        n_read = readProcessBlock(base_addr, block_start, region_size, read_size, process, buffer);
        uint8_t offset_col_width = countHexWidth64((size_t) base_addr + region_size);
        if ( n_read )
            printPart(&g_print_flags, buffer, (size_t) base_addr + block_start, n_read, offset_col_width);
        
//        n_size += n_read;
        block_start += n_read;
    }
    return block_start - base_off;
}

/**
 * Read process memory bytes at base + offset into block.
 *
 * @param    base_addr BYTE* base address of module region
 * @param    base_off size_t offset into base of module region
 * @param    region_size DWORD size of module region
 * @param    n_size size_t number of bytes to read
 * @param    process HANDLE target process
 * @param    block uint8_t* pre-allocated block to store read bytes in
 * @return size_t number of read bytes
 */
size_t readProcessBlock(BYTE* base_addr, size_t base_off, size_t region_size, size_t n_size, HANDLE process,
                        uint8_t* block)
{
    SIZE_T bytes_read = 0;
    BOOL s;

    // adjust read size if it exceeds region size
    if ( base_off >= region_size )
        return 0;
    if ( base_off + n_size > region_size )
        n_size = region_size - base_off;

    s = ReadProcessMemory(process, (LPCVOID) (base_addr + base_off), block, n_size, &bytes_read);

    if ( !s )
    {
        printf(" - Error (0x%lx): ReadProcessMemory 0x%zx of 0x%zx bytes at 0x%zx\n", 
                GetLastError(), bytes_read, n_size, (uintptr_t)base_addr + base_off);
        return 0;
    }

    return n_size;
}

/**
 * Get accessible region hit by given address.
 *
 * @param address
 * @param process HANDLE
 * @param info MEMORY_BASIC_INFORMATION*
 * @return BOOL
 */
BOOL getRegion(size_t address, HANDLE process, MEMORY_BASIC_INFORMATION* info, uint8_t** info_p)
{
    for ( (*info_p) = NULL;
          VirtualQueryEx(process, (*info_p), info, sizeof(*info)) == sizeof(*info);
          (*info_p) += info->RegionSize )
    {
//        printf(" - check: 0x%p, 0x%p, \n", info->BaseAddress, info->RegionSize);
        if ( !isAccessibleRegion(info) )
            continue;

//        printf(" - - is accessable: 0x%p, 0x%p, 0x%p, \n", address, info->BaseAddress, info->RegionSize);
        if ( address < (uintptr_t)info->BaseAddress )
            return FALSE;
        if ( addressIsInRegionRange(address, (size_t) info->BaseAddress, info->RegionSize) )
            return TRUE;
    }
    return FALSE;
}

///**
// * Get module hit by address.
// *
// * @param address
// * @param snap
// * @param me32
// * @return
// */
//BOOL getModule(size_t address, HANDLE snap, MODULEENTRY32* me32)
//{
//    do
//    {
//        if ( addressIsInRegionRange(address, (size_t) me32->modBaseAddr, me32->modBaseSize))
//            return TRUE;
//    }
//    while ( Module32Next(snap, me32) );
//    return FALSE;
//}

BOOL addressIsInRegionRange(size_t address, size_t base, size_t size)
{
    size_t end = base + size;
//    printf(" - - - addressIsInRegionRange: 0x%p, 0x%p, 0x%p, \n", address, base, end);
    return base <= address && address < end;
}

/**
 * Find needle in a process memory block.
 *
 * @param me32
 * @param process
 * @param needle
 * @param needle_ln
 * @param offset
 * @return size_t absolute found address
 */
size_t
findNeedleInProcessMemoryBlock(BYTE* base_addr, size_t base_size, size_t offset, HANDLE process, FIND_CFG *find_cfg)
{
    size_t found = FIND_FAILURE;
    size_t block_i;
    size_t j = 0;
    size_t base_off = offset;
    size_t n_size = BLOCK_SIZE;
    uint8_t find_buf[BLOCK_SIZE] = {0};
    
    DPrint("Find: ");
    for ( block_i = 0; block_i < find_cfg->needle_ln; block_i++ )
        DPrint("%02x", find_cfg->needle[block_i]);
    DPrint("\n");

    while ( n_size && n_size == BLOCK_SIZE )
    {
        n_size = readProcessBlock(base_addr, base_off, base_size, BLOCK_SIZE, process, find_buf);
        
        if ( find_cfg->flags & FIND_FLAG_CASE_INSENSITIVE )
        {
            toUpperCaseA((char*)find_buf, n_size);
        };

        block_i = findNeedleInBlock(find_cfg->needle, find_cfg->needle_ln, find_buf, &j, n_size);

        if ( j == find_cfg->needle_ln )
        {
            found = (uintptr_t) base_addr + base_off + block_i - find_cfg->needle_ln + 1;
            break;
        }

        base_off += block_i;
    }

    return found;
}

BOOL openSnapAndME(HANDLE* snap, MODULEENTRY32* me32, uint32_t pid, DWORD dwFlags)
{
    if ( !openSnap(snap, pid, dwFlags))
        return FALSE;

    if ( !openME(snap, me32) )
    {
        CloseHandle((*snap));
        return FALSE;
    }

    return TRUE;
}

BOOL openProcessAndSnapAndME(HANDLE* process, HANDLE* snap, MODULEENTRY32* me32, uint32_t pid, DWORD dwFlags)
{
    if ( !openProcess(process, pid) )
        return FALSE;

    if ( !openSnap(snap, pid, dwFlags))
    {
        CloseHandle((*process));
        return FALSE;
    }

    if ( !openME(snap, me32) )
    {
        ProcessHandler_cleanUp((*snap), (*process));
        return FALSE;
    }

    return TRUE;
}

BOOL openProcess(HANDLE* process, uint32_t pid)
{
//    uint32_t lpExitCode = 0;

    uint32_t access = PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION;
    //uint32_t access = PROCESS_ALL_ACCESS;

    (*process) = OpenProcess(access, FALSE, pid);
    if ((*process) == NULL)
    {
        printf("ERROR (0x%lx): OpenProcess %u failed\n", GetLastError(), pid);
        return FALSE;
    }
//    GetExitCodeProcess(process, &lpExitCode);
//    if ( lpExitCode != STILL_ACTIVE )
//    {
//        printf("Process %u not running.\n", pid);
//        return FALSE;
//    }
    return TRUE;
}

BOOL openSnap(HANDLE* snap, uint32_t pid, DWORD dwFlags)
{
    (*snap) = CreateToolhelp32Snapshot(dwFlags, pid);
    if ( (*snap) == INVALID_HANDLE_VALUE)
    {
        EPrint("CreateToolhelp32Snapshot(0x%lx, 0x%x) failed! (0x%lx)\n", dwFlags, pid, GetLastError());
        return FALSE;
    }
    return TRUE;
}

BOOL openME(HANDLE* snap, MODULEENTRY32* me32)
{
    DWORD last_error = 0;
    initME32(me32);
    if ( !Module32First((*snap), me32))
    {
        last_error = GetLastError();
        EPrint("Module32First failed! (0x%lx)\n", last_error);
        return FALSE;
    }
    return TRUE;
}

void initME32(MODULEENTRY32* me32)
{
    memset(me32, 0, sizeof(MODULEENTRY32));
    me32->dwSize = sizeof(MODULEENTRY32);
}

void ProcessHandler_cleanUp(HANDLE snap, HANDLE process)
{
    if ( snap != INVALID_HANDLE_VALUE )
        CloseHandle(snap);
    if ( process )
        CloseHandle(process);
}

int iterateProcessMemory(HANDLE process, MEMORY_BASIC_INFORMATION* info, PMemInfoCallback cb, void* ctx)
{
    uint8_t *p = NULL;
    int s = 0;

    for ( p = NULL;
          VirtualQueryEx(process, p, info, sizeof(*info)) == sizeof(*info);
          p += info->RegionSize )
    {
        s = cb(process, info, ctx);
        if ( s != 0 )
            return s;
    }

    return 0;
}

static Bool addThreadRegion(THREAD_REGIONS* regions, PVOID address, DWORD id, THREAD_REGION_KIND kind)
{
    THREAD_REGION* new_entries;
    size_t new_capacity;

    if ( regions->count == regions->capacity )
    {
        new_capacity = ( regions->capacity == 0 ) ? 16 : regions->capacity * 2;
        new_entries = (THREAD_REGION*) realloc(regions->entries, new_capacity * sizeof(THREAD_REGION));
        if ( new_entries == NULL )
            return false;
        regions->entries = new_entries;
        regions->capacity = new_capacity;
    }

    regions->entries[regions->count].address = address;
    regions->entries[regions->count].id = id;
    regions->entries[regions->count].kind = kind;
    regions->count++;

    return true;
}

/**
 * Add the stack reservation of a thread.
 * StackBase is the exclusive upper end, so the region just below it belongs to the stack.
 * Its AllocationBase identifies the whole reservation (reserved part, guard page, committed part).
 */
static void addThreadStack(HANDLE process, THREAD_REGIONS* regions, ULONG_PTR stack_base, DWORD thread_id, THREAD_REGION_KIND kind)
{
    MEMORY_BASIC_INFORMATION stack_info;

    if ( stack_base == 0 )
        return;
    if ( VirtualQueryEx(process, (PVOID) (stack_base - 1), &stack_info, sizeof(stack_info)) != sizeof(stack_info) )
        return;

    addThreadRegion(regions, stack_info.AllocationBase, thread_id, kind);
}

/**
 * Collect TEB and stack locations of all threads of a process.
 * Threads that can't be opened or queried are skipped.
 */
static void collectThreadRegions(HANDLE process, uint32_t pid, THREAD_REGIONS* regions)
{
    HANDLE snap = INVALID_HANDLE_VALUE;
    HANDLE thread = NULL;
    THREADENTRY32 te32;
    HX_THREAD_BASIC_INFORMATION tbi;
    NT_TIB tib;
    BOOL target_is_wow64 = FALSE;
    SIZE_T bytes_read = 0;
    NtQueryInformationThreadFn query_thread;

    query_thread = (NtQueryInformationThreadFn) GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");
    if ( query_thread == NULL )
        return;

#ifdef _WIN64
    // a 32-bit hexter sees the TEB32 of a WOW64 thread directly, so only a 64-bit hexter needs the extra lookup
    IsWow64Process(process, &target_is_wow64);
#endif

    if ( !openSnap(&snap, pid, TH32CS_SNAPTHREAD) )
        return;

    memset(&te32, 0, sizeof(te32));
    te32.dwSize = sizeof(te32);

    if ( Thread32First(snap, &te32) )
    {
        do
        {
            if ( te32.th32OwnerProcessID != pid )
                continue;

            thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te32.th32ThreadID);
            if ( thread == NULL )
                continue;

            memset(&tbi, 0, sizeof(tbi));
            if ( query_thread(thread, HX_THREAD_BASIC_INFORMATION_CLASS, &tbi, sizeof(tbi), NULL) == 0 && tbi.TebBaseAddress != NULL )
            {
                addThreadRegion(regions, tbi.TebBaseAddress, te32.th32ThreadID, THREAD_REGION_KIND_TEB);

                if ( ReadProcessMemory(process, tbi.TebBaseAddress, &tib, sizeof(tib), &bytes_read) )
                    addThreadStack(process, regions, (ULONG_PTR) tib.StackBase, te32.th32ThreadID,
                                   target_is_wow64 ? THREAD_REGION_KIND_STACK64 : THREAD_REGION_KIND_STACK);

                if ( target_is_wow64 )
                {
                    NT_TIB32 tib32;
                    PVOID teb32 = (uint8_t*) tbi.TebBaseAddress + WOW64_TEB32_OFFSET;

                    if ( ReadProcessMemory(process, teb32, &tib32, sizeof(tib32), &bytes_read) )
                        addThreadStack(process, regions, (ULONG_PTR) tib32.StackBase, te32.th32ThreadID, THREAD_REGION_KIND_STACK);
                }
            }

            CloseHandle(thread);
        }
        while ( Thread32Next(snap, &te32) );
    }

    CloseHandle(snap);
}

#define MAX_PEB_HEAPS (0x400) // sanity limit for a corrupt or hostile PEB

/**
 * Read a pointer of the target process: 4 bytes from a PEB32, else native size.
 */
static Bool readRemotePointer(HANDLE process, ULONG_PTR address, BOOL is_32bit, ULONG_PTR* value)
{
    SIZE_T bytes_read = 0;
    size_t size = is_32bit ? sizeof(ULONG) : sizeof(ULONG_PTR);

    *value = 0;
    return ReadProcessMemory(process, (LPCVOID) address, value, size, &bytes_read) && bytes_read == size;
}

/**
 * Add the heaps listed in PEB.ProcessHeaps. Index 0 is the default process heap.
 *
 * @param peb ULONG_PTR address of the PEB
 * @param is_peb32 BOOL TRUE for the PEB32 of a WOW64 process seen from a 64-bit hexter
 */
static void addPebHeaps(HANDLE process, THREAD_REGIONS* regions, ULONG_PTR peb, BOOL is_peb32, THREAD_REGION_KIND kind)
{
    ULONG number_of_heaps = 0;
    ULONG_PTR heaps_array = 0;
    ULONG_PTR heap = 0;
    ULONG i;
    SIZE_T bytes_read = 0;
    size_t pointer_size = is_peb32 ? sizeof(ULONG) : sizeof(ULONG_PTR);
    size_t number_of_heaps_offset = is_peb32 ? PEB32_NUMBER_OF_HEAPS_OFFSET : PEB_NUMBER_OF_HEAPS_OFFSET;
    size_t process_heaps_offset = is_peb32 ? PEB32_PROCESS_HEAPS_OFFSET : PEB_PROCESS_HEAPS_OFFSET;

    if ( !ReadProcessMemory(process, (LPCVOID) (peb + number_of_heaps_offset), &number_of_heaps, sizeof(number_of_heaps), &bytes_read) )
        return;
    if ( !readRemotePointer(process, peb + process_heaps_offset, is_peb32, &heaps_array) || heaps_array == 0 )
        return;
    if ( number_of_heaps > MAX_PEB_HEAPS )
        number_of_heaps = MAX_PEB_HEAPS;

    for ( i = 0; i < number_of_heaps; i++ )
    {
        if ( !readRemotePointer(process, heaps_array + i * pointer_size, is_peb32, &heap) )
            break;
        if ( heap != 0 )
            addThreadRegion(regions, (PVOID) heap, i, kind);
    }
}

/**
 * Collect PEB and heap locations of a process.
 * Only the first segment of each heap is found:
 * further segments and large blocks the heap allocates directly are separate allocations and stay unlabeled.
 */
static void collectHeapRegions(HANDLE process, THREAD_REGIONS* regions)
{
    HX_PROCESS_BASIC_INFORMATION pbi;
    NtQueryInformationProcessFn query_process;
    ULONG_PTR peb32 = 0;

    query_process = (NtQueryInformationProcessFn) GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationProcess");
    if ( query_process == NULL )
        return;

    memset(&pbi, 0, sizeof(pbi));
    if ( query_process(process, HX_PROCESS_BASIC_INFORMATION_CLASS, &pbi, sizeof(pbi), NULL) != 0 || pbi.PebBaseAddress == NULL )
        return;

#ifdef _WIN64
    // only a 64-bit hexter sees two PEBs in a WOW64 process
    if ( query_process(process, HX_PROCESS_WOW64_INFORMATION_CLASS, &peb32, sizeof(peb32), NULL) != 0 )
        peb32 = 0;
#endif

    addThreadRegion(regions, pbi.PebBaseAddress, 0, THREAD_REGION_KIND_PEB);
    addPebHeaps(process, regions, (ULONG_PTR) pbi.PebBaseAddress, FALSE,
                ( peb32 != 0 ) ? THREAD_REGION_KIND_HEAP64 : THREAD_REGION_KIND_HEAP);

    if ( peb32 != 0 )
    {
        addThreadRegion(regions, (PVOID) peb32, 0, THREAD_REGION_KIND_PEB32);
        addPebHeaps(process, regions, peb32, TRUE, THREAD_REGION_KIND_HEAP);
    }
}

static const char* getThreadRegionKindString(THREAD_REGION_KIND kind)
{
    switch ( kind )
    {
        case THREAD_REGION_KIND_TEB:
            return "TEB";
        case THREAD_REGION_KIND_STACK:
            return "stack";
        case THREAD_REGION_KIND_STACK64:
            return "stack64";
        case THREAD_REGION_KIND_PEB:
            return "PEB";
        case THREAD_REGION_KIND_PEB32:
            return "PEB32";
        case THREAD_REGION_KIND_HEAP:
            return "heap";
        case THREAD_REGION_KIND_HEAP64:
            return "heap64";
        default:
            return "?";
    }
}

/**
 * Print the label of a region in the Name column.
 * TEB / stack: [kind <thread id>], heap: [kind <index in PEB.ProcessHeaps>], PEB: [kind].
 */
static void printRegionLabel(const THREAD_REGION* region)
{
    switch ( region->kind )
    {
        case THREAD_REGION_KIND_HEAP:
        case THREAD_REGION_KIND_HEAP64:
            printf("[%s %lu%s]", getThreadRegionKindString(region->kind), region->id, ( region->id == 0 ) ? " default" : "");
            break;
        case THREAD_REGION_KIND_PEB:
        case THREAD_REGION_KIND_PEB32:
            printf("[%s]", getThreadRegionKindString(region->kind));
            break;
        default:
            printf("[%s 0x%lx]", getThreadRegionKindString(region->kind), region->id);
            break;
    }
}

/**
 * Find the thread region a memory region belongs to.
 * A TEB / PEB matches the region containing its address, a stack / heap matches every region of its reservation.
 *
 * @return const THREAD_REGION* or NULL
 */
static const THREAD_REGION* findThreadRegion(const THREAD_REGIONS* regions, const MEMORY_BASIC_INFORMATION* info)
{
    size_t i;
    const THREAD_REGION* entry;
    uint8_t* region_start = (uint8_t*) info->BaseAddress;
    uint8_t* region_end = region_start + info->RegionSize;

    if ( regions == NULL || info->State == MEM_FREE )
        return NULL;

    for ( i = 0; i < regions->count; i++ )
    {
        entry = &regions->entries[i];
        if ( entry->kind == THREAD_REGION_KIND_TEB 
          || entry->kind == THREAD_REGION_KIND_PEB 
          || entry->kind == THREAD_REGION_KIND_PEB32 )
        {
            if ( (uint8_t*) entry->address >= region_start && (uint8_t*) entry->address < region_end )
                return entry;
        }
        else if ( entry->address == info->AllocationBase )
        {
            return entry;
        }
    }

    return NULL;
}

/**
 * List process memory layout.
 * Stack, TEB, PEB and heap regions are labeled.
 * Heaps: only the first segment of each heap, see collectHeapRegions.
 * 
 * @param pid 
 * @return 
 */
Bool listProcessMemory(uint32_t pid)
{
    HANDLE process = NULL;
    MEMORY_BASIC_INFORMATION info;
    THREAD_REGIONS thread_regions = { NULL, 0, 0 };
    int w_rs = (sizeof(size_t) * 2) + 2;

    if ( !openProcess(&process, pid) )
        return false;

    collectThreadRegions(process, pid, &thread_regions);
    collectHeapRegions(process, &thread_regions);
    
    hStdout = GetStdHandle(STD_OUTPUT_HANDLE);
    GetConsoleScreenBufferInfo(hStdout, &csbiInfo);
    wOldColorAttrs = csbiInfo.wAttributes;

    printf("%-*s | %-*s | %*s | %-9s | %-11s | %-18s | %-18s | %s [| %s]\n",
           w_rs, "Address", w_rs, "Base", w_rs, "Size", "State", "Type", "Protect", "AllocationProtect", "Name", "info");
    printf("----------------------------------------------------------------------------------------------------------------------------------------\n");
    iterateProcessMemory(process, &info, &printMemoryInfo, &thread_regions);
    printf("\n");

    free(thread_regions.entries);
    CloseHandle(process);
    return true;
}

int printMemoryInfo(HANDLE process, MEMORY_BASIC_INFORMATION* info, void* ctx)
{
//    size_t usage = 0;
    char f_path[PATH_MAX+1];
    char* file_name;
    DWORD f_path_size = PATH_MAX;
    const char* SEPARATOR = " | ";
    int guard = 0, nocache = 0;
    int w_rs = sizeof(size_t) * 2;
    const THREAD_REGION* thread_region = NULL;
    
    if ( !isAccessibleRegion(info) )
        SetConsoleTextAttribute(hStdout, FOREGROUND_INTENSITY);

    printf("0x%p | 0x%p | 0x%*zx | ", info->BaseAddress, info->AllocationBase, w_rs, info->RegionSize);
    
    printf("%-9s%s", getMemoryStateString(info->State), SEPARATOR);

    printf("%-11s%s" , getMemoryTypeString(info->Type), SEPARATOR);

//    if ((info->State == MEM_COMMIT) && (info->Type == MEM_PRIVATE))
//        usage +=info->RegionSize;

    guard = 0;
    nocache = 0;
    if ( info->Protect & PAGE_NOCACHE )
        nocache = 1;
    if ( info->Protect & PAGE_GUARD )
        guard = 1;

    if ( isKnownProtection(info->Protect) )
        printf("%-18s%s", getProtectString(info->Protect), SEPARATOR);
    else
        printf("0x%-16lx%s", info->Protect, SEPARATOR);

    info->AllocationProtect &= ~(PAGE_GUARD | PAGE_NOCACHE);
    if ( isKnownProtection(info->AllocationProtect) )
        printf("%-18s%s", getProtectString(info->AllocationProtect), SEPARATOR);
    else
        printf("0x%-16lx%s", info->AllocationProtect, SEPARATOR);
    
    memset(f_path, 0, sizeof(f_path));
    if ( GetMappedFileNameA(process, info->AllocationBase, f_path, f_path_size) )
    {
        f_path[PATH_MAX] = 0;
        getFileNameL(f_path, &file_name);
        printf("%s", file_name);
    }
    else
    {
        thread_region = findThreadRegion((const THREAD_REGIONS*) ctx, info);
        if ( thread_region != NULL )
            printRegionLabel(thread_region);
    }
    
    if ( guard )
        printf("%sguard page", SEPARATOR);
    if ( nocache )
        printf("%snon-cachable", SEPARATOR);

    printf("\n");

    if ( !isAccessibleRegion(info) )
        SetConsoleTextAttribute(hStdout, wOldColorAttrs);

    return 0;
}

BOOL isAccessibleRegion(MEMORY_BASIC_INFORMATION* mbi)
{
    if ( mbi->Protect & (PAGE_GUARD|PAGE_NOACCESS) )
        return FALSE;

    return (mbi->Protect & PAGE_R_W_E) > 0;
    
//    return    !( mbi->State == MEM_FREE && mbi->Protect == PAGE_NOACCESS )
//    return    mbi->Protect != PAGE_NOACCESS
//            &&
//            !( mbi->State == MEM_RESERVE && (mbi->Type == MEM_PRIVATE||mbi->Type == MEM_MAPPED) && mbi->Protect == 0 )
//            &&
//            !( mbi->State == MEM_RESERVE && mbi->Type == MEM_MAPPED && mbi->Protect == 0 )
//            ;
}

const char* getMemoryStateString(DWORD state)
{
    switch (state) {
        case 0:
            return("None");
        case MEM_COMMIT:
            return("Committed");
        case MEM_RESERVE:
            return("Reserved");
        case MEM_FREE:
            return("Free");
        default:
            return("Other");
    }
}

const char* getMemoryTypeString(DWORD type)
{
    switch (type) {
        case 0:
            return("None");
        case MEM_IMAGE:
            return("Code Module");
        case MEM_MAPPED:
            return("Mapped");
        case MEM_PRIVATE:
            return("Private");
        default:
            return("Other");
    }
}

BOOL isKnownProtection(DWORD protect)
{
    return ( protect == 0 ||
            protect == PAGE_NOACCESS ||
            protect == PAGE_READONLY ||
            protect == PAGE_READWRITE ||
            protect == PAGE_WRITECOPY ||
            protect == PAGE_EXECUTE ||
            protect == PAGE_EXECUTE_READ ||
            protect == PAGE_EXECUTE_READWRITE ||
            protect == PAGE_EXECUTE_WRITECOPY ||
            protect == PAGE_TARGETS_INVALID ||
            protect == (PAGE_GUARD | PAGE_EXECUTE) ||
            protect == (PAGE_GUARD | PAGE_EXECUTE_READ) ||
            protect == (PAGE_GUARD | PAGE_EXECUTE_READWRITE) ||
            protect == (PAGE_GUARD | PAGE_EXECUTE_WRITECOPY) ||
            protect == (PAGE_GUARD | PAGE_NOACCESS) ||
            protect == (PAGE_GUARD | PAGE_READONLY) ||
            protect == (PAGE_GUARD | PAGE_READWRITE) ||
            protect == (PAGE_GUARD | PAGE_WRITECOPY)
    );
}

const char* getProtectString(DWORD protect)
{
    switch ( protect )
    {
        case 0:
            return("None");
        case PAGE_NOACCESS:
//            return("No Access");
            return(" ---");
        case PAGE_READONLY:
//            return("Read Only");
            return(" r--");
        case PAGE_READWRITE:
//            return("Read/Write");
            return(" rw-");
        case PAGE_WRITECOPY:
//            return("Copy on Write");
            return(" rc-");
        case PAGE_EXECUTE:
//            return("Execute only");
            return(" --x");
        case PAGE_EXECUTE_READ:
//            return("Execute/Read");
            return(" r-x");
        case PAGE_EXECUTE_READWRITE:
//            return("Execute/Read/Write");
            return(" rwx");
        case PAGE_EXECUTE_WRITECOPY:
//            return("COW Executable");
            return(" rcx");
        case PAGE_TARGETS_INVALID:
//        case PAGE_TARGETS_NO_UPDATE:
            return("invd");
            //return("NO_UPDATE/INVALID");
        case PAGE_GUARD | PAGE_EXECUTE:
            return("g--x");
        case PAGE_GUARD | PAGE_EXECUTE_READ:
            return("gr-x");
        case PAGE_GUARD | PAGE_EXECUTE_READWRITE:
            return("grwx");
        case PAGE_GUARD | PAGE_EXECUTE_WRITECOPY:
            return("grcx");
        case PAGE_GUARD | PAGE_NOACCESS:
            return("g---");
        case PAGE_GUARD | PAGE_READONLY:
            return("gr--");
        case PAGE_GUARD | PAGE_READWRITE:
            return("grw-");
        case PAGE_GUARD | PAGE_WRITECOPY:
            return("grc-");
        default:
            return("Other");
    }
}

/**
 * List process heaps
 * 
 * @param pid uint32_t
 * @param type int 1: list heaps, 2: list heaps and its internal blocks.
 */
Bool listProcessHeaps(uint32_t pid, int type)
{
    HEAPLIST32 hl = { 0 };
    HANDLE hHeapSnap = INVALID_HANDLE_VALUE;

    if( !getProcessHeapListSnapshot(&hHeapSnap, &hl, pid) )
    {
        return false;
    }
    
    printf("List of Heaps:\n");
    printf("%-13s | %-*s | %-s\n",  "flags", (int)(sizeof(SIZE_T)*2+2), "heap id", "pid");
    printf("------------------------------------------------\n");
    do
    {
        printf("%-13s | 0x%p | %lu\n", getHLFlagString(hl.dwFlags), (void*)hl.th32HeapID, hl.th32ProcessID);

        if ( type == 2 )
            listProcessHeapBlocks(pid, hl.th32HeapID);

        hl.dwSize = sizeof(HEAPLIST32);
    }
    while (Heap32ListNext(hHeapSnap, &hl));

    printf("\n");

    CloseHandle(hHeapSnap);

    return true;
}

Bool getProcessHeapListSnapshot(HANDLE* hHeapSnap, HEAPLIST32* hl, DWORD pid)
{
    if ( !openSnap(hHeapSnap, pid, TH32CS_SNAPHEAPLIST) )
        return false;

    hl->dwSize = sizeof(HEAPLIST32);

    if( !Heap32ListFirst((*hHeapSnap), hl) )
    {
        printf("ERROR (0x%lx): Cannot list first heap.\n", GetLastError());
        CloseHandle(*hHeapSnap);
        *hHeapSnap = INVALID_HANDLE_VALUE;
        return false;
    }
    return true;
}

void listProcessHeapBlocks(uint32_t pid, ULONG_PTR base)
{
    uint64_t heap_size = 0;
    HEAPENTRY32 he;
    ZeroMemory(&he, sizeof(HEAPENTRY32));
    he.dwSize = sizeof(HEAPENTRY32);
    int ptr_c_size = sizeof(PVOID) * 2;

    if ( Heap32First(&he, pid, base) )
    {
        printf("    %*s | %-*s | %9s | %8s | %s | %s | %9s | %-18s\n",
            ptr_c_size+1, "Handle", ptr_c_size + 2, "Address", "BlockSize", "Flags", "#locks", "Resvd", "processId", "HeapId");
        do
        {
            heap_size += he.dwBlockSize;
            printf(" - 0x%p | 0x%0*zx | %#9zx | %8s |  %5lu |  %4lu |  %#8lx | 0x%zx \n",
                   he.hHandle, ptr_c_size, he.dwAddress, he.dwBlockSize, getHEFlagString(he.dwFlags), he.dwLockCount, he.dwResvd,
                   he.th32ProcessID, he.th32HeapID);

            he.dwSize = sizeof(HEAPENTRY32);
        } while ( Heap32Next(&he) );
        printf(" - - heap_size: 0x%llx (%llu)\n\n", heap_size, heap_size);
    }
}

#define MAX_STACK_FRAMES (64)

static void printStackFrame(HANDLE process, DWORD frame_nr, DWORD64 address)
{
    ULONG64 symbol_buffer[(sizeof(SYMBOL_INFO) + MAX_SYM_NAME * sizeof(CHAR) + sizeof(ULONG64) - 1) / sizeof(ULONG64)];
    SYMBOL_INFO* symbol = (SYMBOL_INFO*) symbol_buffer;
    IMAGEHLP_MODULE64 module_info;
    DWORD64 symbol_displacement = 0;
    const char* module_name = "?";

    memset(symbol_buffer, 0, sizeof(symbol_buffer));
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = MAX_SYM_NAME;

    memset(&module_info, 0, sizeof(module_info));
    module_info.SizeOfStruct = sizeof(module_info);
    if ( SymGetModuleInfo64(process, address, &module_info) )
        module_name = module_info.ModuleName;

    if ( SymFromAddr(process, address, &symbol_displacement, symbol) )
        printf("  #%2lu 0x%016llx %s!%s+0x%llx\n", frame_nr, address, module_name, symbol->Name, symbol_displacement);
    else
        printf("  #%2lu 0x%016llx %s+0x%llx\n", frame_nr, address, module_name, address - module_info.BaseOfImage);
}

static void walkThreadStack(HANDLE process, HANDLE thread, BOOL use_wow64)
{
    STACKFRAME64 frame;
    CONTEXT context;
#ifdef _WIN64
    WOW64_CONTEXT wow64_context;
#endif
    PVOID context_record = NULL;
    DWORD machine = 0;
    DWORD frame_nr;

    memset(&frame, 0, sizeof(frame));

#ifdef _WIN64
    if ( use_wow64 )
    {
        memset(&wow64_context, 0, sizeof(wow64_context));
        wow64_context.ContextFlags = WOW64_CONTEXT_FULL;
        if ( !Wow64GetThreadContext(thread, &wow64_context) )
        {
            printf("  ERROR (0x%lx): Wow64GetThreadContext\n", GetLastError());
            return;
        }
        machine = IMAGE_FILE_MACHINE_I386;
        frame.AddrPC.Offset = wow64_context.Eip;
        frame.AddrFrame.Offset = wow64_context.Ebp;
        frame.AddrStack.Offset = wow64_context.Esp;
        context_record = &wow64_context;
    }
    else
#else
    (void) use_wow64;
#endif
    {
        memset(&context, 0, sizeof(context));
        context.ContextFlags = CONTEXT_FULL;
        if ( !GetThreadContext(thread, &context) )
        {
            printf("  ERROR (0x%lx): GetThreadContext\n", GetLastError());
            return;
        }
#if defined(_M_X64)
        machine = IMAGE_FILE_MACHINE_AMD64;
        frame.AddrPC.Offset = context.Rip;
        frame.AddrFrame.Offset = context.Rbp;
        frame.AddrStack.Offset = context.Rsp;
#elif defined(_M_IX86)
        machine = IMAGE_FILE_MACHINE_I386;
        frame.AddrPC.Offset = context.Eip;
        frame.AddrFrame.Offset = context.Ebp;
        frame.AddrStack.Offset = context.Esp;
#elif defined(_M_ARM64)
        machine = IMAGE_FILE_MACHINE_ARM64;
        frame.AddrPC.Offset = context.Pc;
        frame.AddrFrame.Offset = context.Fp;
        frame.AddrStack.Offset = context.Sp;
#else
#error "stackTrace: unsupported architecture"
#endif
        context_record = &context;
    }
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Mode = AddrModeFlat;

    for ( frame_nr = 0; frame_nr < MAX_STACK_FRAMES; frame_nr++ )
    {
        if ( !StackWalk64(machine, process, thread, &frame, context_record, NULL,
                          SymFunctionTableAccess64, SymGetModuleBase64, NULL) )
            break;
        if ( frame.AddrPC.Offset == 0 )
            break;
        printStackFrame(process, frame_nr, frame.AddrPC.Offset);
    }
}

Bool listProcessStackTrace(uint32_t pid)
{
    HANDLE process = NULL;
    HANDLE snap = INVALID_HANDLE_VALUE;
    HANDLE thread = NULL;
    THREADENTRY32 te32;
    BOOL target_is_wow64 = FALSE;
    BOOL use_wow64 = FALSE;
    DWORD suspend_count;

    if ( pid == GetCurrentProcessId() )
    {
        printf("ERROR: Can't trace own process.\n");
        return FALSE;
    }

    if ( !openProcess(&process, pid) )
        return FALSE;

    IsWow64Process(process, &target_is_wow64);
#ifdef _WIN64
    use_wow64 = target_is_wow64;
#else
    {
        BOOL self_is_wow64 = FALSE;
        IsWow64Process(GetCurrentProcess(), &self_is_wow64);
        if ( self_is_wow64 && !target_is_wow64 )
        {
            printf("ERROR: A 32-bit hexter can't trace a 64-bit process.\n");
            CloseHandle(process);
            return FALSE;
        }
    }
#endif

    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    if ( !SymInitialize(process, NULL, TRUE) )
    {
        printf("ERROR (0x%lx): SymInitialize\n", GetLastError());
        CloseHandle(process);
        return FALSE;
    }

    if ( !openSnap(&snap, pid, TH32CS_SNAPTHREAD) )
    {
        SymCleanup(process);
        CloseHandle(process);
        return FALSE;
    }

    memset(&te32, 0, sizeof(te32));
    te32.dwSize = sizeof(te32);

    if ( Thread32First(snap, &te32) )
    {
        do
        {
            if ( te32.th32OwnerProcessID != pid )
                continue;

            printf("Thread 0x%lx:\n", te32.th32ThreadID);

            thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te32.th32ThreadID);
            if ( thread == NULL )
            {
                printf("  ERROR (0x%lx): OpenThread\n", GetLastError());
                continue;
            }

#ifdef _WIN64
            suspend_count = use_wow64 ? Wow64SuspendThread(thread) : SuspendThread(thread);
#else
            suspend_count = SuspendThread(thread);
#endif
            if ( suspend_count == (DWORD) -1 )
            {
                printf("  ERROR (0x%lx): SuspendThread\n", GetLastError());
            }
            else
            {
                walkThreadStack(process, thread, use_wow64);
                ResumeThread(thread);
            }

            CloseHandle(thread);
            printf("\n");
        }
        while ( Thread32Next(snap, &te32) );
    }

    CloseHandle(snap);
    SymCleanup(process);
    CloseHandle(process);

    return TRUE;
}

const char* getHLFlagString(DWORD flag)
{
    if ( flag == HF32_DEFAULT )
        return "HF32_DEFAULT";
    else
        return "HF32_NONE";
}

const char* getHEFlagString(DWORD flag)
{
    switch ( flag )
    {
        case LF32_FIXED:
            return "FIXED";
        case LF32_FREE:
            return "FREE";
        case LF32_MOVEABLE:
            return "MOVEABLE";
        default:
            return "NONE";
    }
}

Bool listRunningProcesses()
{
    HANDLE snap;
    PROCESSENTRY32 pe32;

    if ( !openSnap(&snap, 0, TH32CS_SNAPPROCESS) )
        return false;

    pe32.dwSize = sizeof( PROCESSENTRY32 );
    if( !Process32First(snap, &pe32))
    {
        printf("ERROR (0x%lx): Process32First\n", GetLastError());
        CloseHandle(snap);
        return false;
    }

    hStdout = GetStdHandle(STD_OUTPUT_HANDLE);
    GetConsoleScreenBufferInfo(hStdout, &csbiInfo);
    wOldColorAttrs = csbiInfo.wAttributes;

    printf("List of processes\n");
    printf("%-10s | %-10s | %s | %s | %s |  %s | %s\n", "pid", "ppid", "threads", "base priority", "priority", "readable", "name");
    printf("----------------------------------------------------------------------------------------\n");
    do
    {
        printRunningProcessInfo(&pe32);
    }
    while (Process32Next(snap, &pe32));
    printf("\n");

    CloseHandle(snap);
    return true;
}

void printRunningProcessInfo(PROCESSENTRY32* pe32)
{
    HANDLE process;
    DWORD priorityClass = 0;
    Bool readable = false;
    uint32_t access = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION;
    // uint32_t access = PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION;
    process = OpenProcess(access, FALSE, (*pe32).th32ProcessID);
    if ( process )
    {
        priorityClass = GetPriorityClass(process);
//            if ( !priorityClass )
//                printf("ERROR: GetPriorityClass\n");
        CloseHandle(process);
        readable = true;
    }

    if ( !readable )
    {
        SetConsoleTextAttribute(hStdout, FOREGROUND_INTENSITY);
    }
    printf("0x%08lx | 0x%08lx | %7lu | %13lu | %8lu | %9s | %s\n",
           (*pe32).th32ProcessID, (*pe32).th32ParentProcessID, (*pe32).cntThreads, (*pe32).pcPriClassBase,
           priorityClass, (readable) ? "true" : "false", (*pe32).szExeFile);
    if (!readable)
    {
        SetConsoleTextAttribute(hStdout, wOldColorAttrs);
    }
}
