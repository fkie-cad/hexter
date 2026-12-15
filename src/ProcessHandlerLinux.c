#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>

#include "ProcessHandlerLinux.h"
#include "utils/common_fileio.h"
#include "utils/Converter.h"
#include "utils/Strings.h"
#include "utils/TerminalUtil.h"
#include "Globals.h"
#include "Printer.h"
#include "Finder.h"
#include "Writer.h"
#include "utils/Helper.h"

#define MAX_PROC_MAP_PATH_NAME (0x400)

typedef struct ProcMapsEntry
{
    uint64_t base;
    uint64_t address;
    uint64_t size;
    char perms[5];
    uint64_t offset;
    char dev[16];
    uint64_t inode;
    char pathname[MAX_PROC_MAP_PATH_NAME];
} ProcMapsEntry;

/**
 * Structure to hold parsed /proc/pid/stat values.
 * Only the needed ones are defined here.
 */
typedef struct ProcStat
{
    char state; // process state: R  Running, S  Sleeping in an interruptable wait, D  Waiting in uninterruptable disk sleep, Z  Zombie, T  Stopped, t  Tracing stop , W  Paging, X  Dead, x  Dead, K  Wakekill, W  Waking, P  Parked
    uint32_t ppid; // The PID of the parent of this process.
    uint32_t flags; // %u The kernel flags word of the process.  For bit meanings, see the PF_* defines in the Linux kernel source file include/linux/sched.h. Details depend on the kernel version.The format for this field was %lu before Linux 2.6.
    int32_t num_threads; // %ld Number of threads in this process (since Linux 2.6). Before kernel 2.6, this field was hard coded to 0 as a placeholder for an earlier removed field.
    uint64_t vsize; // %lu Virtual memory size in bytes.
    int32_t rss; // %ld Resident Set Size: number of pages the process has in real memory.  This is just the pages which count toward text, data, or stack space.  This does not include pages which have not been demand-loaded in, or which are swapped out.
} ProcStat;

typedef int (*MapsInfoCallback)(ProcMapsEntry* entry, uint64_t last_module_inode, size_t line_nr);

static Bool fopenProcessFile(uint32_t pid, FILE **fp, const char *type, const char* mode);
static Bool fopenProcessMemory(uint32_t pid, FILE **fp, const char* mode);
static Bool fopenProcessMaps(uint32_t pid, FILE **fp);

static Bool parseProcMapsLine(char* line, ProcMapsEntry* entry);

static void printProcessMemoryTableHeader();
static int printProcMapEntry(ProcMapsEntry* entry, uint64_t last_module_inode, size_t line_nr);

static Bool parseProcessMaps(uint32_t pid, MapsInfoCallback cb);
static void printProcessModulesTableHeader();
static int printProcModule(ProcMapsEntry* entry, size_t module_nr);

static void printProcessHeapsTableHeader();
static void printHeapLine(size_t nr, uint64_t address, uint64_t size, const char* perms, const char* info);

static Bool getProcComm(uint32_t pid, char* name, size_t name_size);
static Bool getProcExePath(uint32_t pid, char* path, size_t path_size);
static Bool getProcStat(uint32_t pid, ProcStat* proc_stat);
static const char* getStateString(char c);

static Bool isModule(ProcMapsEntry* entry);
static Bool isSameFile(const ProcMapsEntry* a, const ProcMapsEntry* b);
static Bool isReadableRegion(ProcMapsEntry *entry);

static Bool addressIsInRegionRange(uint64_t address, uint64_t base, uint64_t size);

static void printRegionInfo(ProcMapsEntry* entry, const char* file_name);
static Bool skipQuittedModuleRegions(ProcMapsEntry* entry, int print_s, uint64_t printed_module_base);
static Bool reachedNextModule(uint64_t printed_module_base, uint64_t entry_base);
static Bool queryNextRegion(FILE* fp, ProcMapsEntry* entry, char** line, size_t* line_size);
static int printRegionProcessMemory(FILE* fp, uint64_t base_addr, uint64_t base_off, uint64_t size, uint64_t found, int print_s, FIND_CFG *find_cfg);
static uint64_t findNeedleInProcessMemoryBlock(FILE* mem_fp, uint64_t base_addr, uint64_t base_size, uint64_t offset, FIND_CFG *find_cfg);

static int filter(const struct dirent *dir);
static void processdir(const struct dirent *dir);

static const uint8_t g_map_entry_col_width[6] = { 16, 5, 8, 5, 8, 8 };

static int errsv = 0;

/**
 * Open proc pid file
 *
 * @param	pid uint32_t the fp id
 * @param	fp FILE** the file descriptor
 * @param	type const char* the proc file to open
 * @param	mode const char* open file mode
 */
Bool fopenProcessFile(uint32_t pid, FILE **fp, const char *type, const char* mode)
{
    char file[64];
    snprintf(file, sizeof(file), "/proc/%u/%s", pid, type);

    errno = 0;
    *fp = fopen(file, mode);
    errsv = errno;

    return *fp != NULL;
}

/**
 * -rw------- ... mem
 */
Bool fopenProcessMemory(uint32_t pid, FILE **fp, const char* mode)
{
    return fopenProcessFile(pid, fp, "mem", mode);
}

/**
 * -r--r--r-- ... maps
 */
Bool fopenProcessMaps(uint32_t pid, FILE **fp)
{
    return fopenProcessFile(pid, fp, "maps", "r");
}

/**
 * Read out fp maps: /proc/pid/maps
 * Format: address perms offset dev inode pathname
 *
 * perms:
 * 	r = read
 * 	w = write
 * 	x = execute
 * 	s = shared
 * 	p = private (copy on write)
 */
Bool parseProcessMaps(uint32_t pid, MapsInfoCallback cb)
{
    FILE* fp = NULL;
    char *line = NULL;
    size_t line_size = 0;
    ssize_t len;
    size_t line_nr = 0;
    uint64_t last_module_inode = 0;
    ProcMapsEntry entry;

    if ( !fopenProcessMaps(pid, &fp) )
    {
        EPrint("Could not open process maps %u! (0x%x : %s)\n", pid, errsv, strerror(errsv));
        return false;
    }
    while ( ( len = getline(&line, &line_size, fp) ) != -1 )
    {
        if ( !parseProcMapsLine(line, &entry) )
            break;

        cb(&entry, last_module_inode, line_nr);

        if ( entry.inode != 0 ) 
            last_module_inode = entry.inode;
        line_nr++;
    }

    if ( line )
        free(line);
    if ( fp )
        fclose(fp);

    return true;
}

Bool parseProcMapsLine(char* line, ProcMapsEntry* entry)
{
    uint64_t start, end;
    int path_pos = 0;
    int n;
    size_t ln;
    char perms[5], dev[16];
    uint64_t offset, inode;
    
    // format: start-end perms offset dev inode [pathname]
    n = sscanf(line, "%lx-%lx %4s %lx %15s %lu %n",
               &start, &end, perms, &offset, dev, &inode, &path_pos);
    if ( n < 6 || end < start )
        return false;
    
    memcpy(entry->perms, perms, sizeof(entry->perms));
    memcpy(entry->dev, dev, sizeof(entry->dev));
    entry->offset = offset;
    entry->inode = inode;
    entry->address = start;
    entry->base = start;
    entry->size = end - start;

    // pathname is the rest of the line, may contain spaces
    snprintf(entry->pathname, sizeof(entry->pathname), "%s", (path_pos > 0) ? &line[path_pos] : "");
    ln = strlen(entry->pathname);
    if ( ln > 0 && entry->pathname[ln-1] == '\n' )
        entry->pathname[ln-1] = 0;

    return true;
}

/**
 * Make sure *start lies inside a readable region of the process.
 * If not, move it up to the start of the next readable region.
 * /proc/pid/maps is sorted ascending by address.
 *
 * @param   pid uint32_t
 * @param   start uint64_t* in/out absolute start address
 * @return  0: start ok (or 0 silently moved to first readable region),
 *          1: start moved (info printed),
 *          2: error (maps not readable, or no readable region at/above start)
 */
uint8_t makeStartHitAccessableMemory(uint32_t pid, uint64_t *start)
{
    FILE *fp = NULL;
    char* line = NULL;
    size_t line_size = 0;
    uint8_t res = 2;
    ProcMapsEntry entry;

    memset(&entry, 0, sizeof(entry));

    if ( !fopenProcessMaps(pid, &fp) )
    {
        EPrint("Could not open process maps %u! (0x%x : %s)\n", pid, errsv, strerror(errsv));
        goto clean;
    }

    while ( getline(&line, &line_size, fp) != -1 )
    {
        if ( !parseProcMapsLine(line, &entry) )
            break;

        if ( !isReadableRegion(&entry) )
            continue;

        // start lies inside this readable region => nothing to do
        if ( addressIsInRegionRange(*start, entry.address, entry.size) )
        {
            res = 0;
            goto clean;
        }

        // first readable region above start => move start up to it
        if ( *start < entry.address )
        {
            if ( *start > 0 )
            {
                printf("Info: Start offset 0x%lx does not hit a readable region!\n"
                       "Setting it to 0x%lx!\n", 
                       *start, entry.address);
                res = 1;
            }
            else
            {
                res = 0;
            }
            *start = entry.address;
            goto clean;
        }
    }

    // loop ran out: 
    // start is above every readable region (or maps empty / unparsable)
    EPrint("Start offset 0x%lx is beyond the last readable region!\n", *start);

clean:
    free(line);
    if ( fp )
        fclose(fp);

    return res;
}

static
Bool isReadableRegion(ProcMapsEntry *entry)
{
    return entry->perms[0] == 'r';
}

Bool addressIsInRegionRange(uint64_t address, uint64_t base, uint64_t size)
{
    uint64_t end = base + size;
    return base <= address && address < end;
}

/**
 * Actually gets the size of the main program process.
 */
uint64_t getSizeOfProcess(uint32_t pid)
{
    FILE *fp = NULL;
    char *line = NULL;
    size_t line_size = 0;
    char exe_path[PATH_MAX] = {0};
    ProcMapsEntry entry;
    ProcMapsEntry first;
    uint64_t end_address = 0;
    Bool started = false;

    memset(&entry, 0, sizeof(entry));
    memset(&first, 0, sizeof(first));

    if ( !getProcExePath(pid, exe_path, sizeof(exe_path)) )
    {
        EPrint("Could not resolve /proc/%u/exe: %s\n", pid, strerror(errsv));
        return 0;
    }

    if ( !fopenProcessMaps(pid, &fp) )
    {
        EPrint("Could not open /proc/%u/maps: %s\n", pid, strerror(errsv));
        return 0;
    }

    while ( getline(&line, &line_size, fp) != -1 )
    {
        if ( !parseProcMapsLine(line, &entry) )
            break;

        if ( !started )
        {
            if ( strcmp(entry.pathname, exe_path) != 0 )
                continue;
            memcpy(&first, &entry, sizeof(entry));
            started = true;
        }
        else if ( !isSameFile(&entry, &first) )
        {
            break;
        }
        end_address = entry.address + entry.size;
    }

    free(line);
    fclose(fp);

    return started ? end_address - first.address : 0;
}

/**
 * Read /proc/pid/comm (max 15 chars, always present, also for kernel threads/zombies).
 */
static Bool getProcComm(uint32_t pid, char* name, size_t name_size)
{
    FILE* fp = NULL;
    size_t ln;

    if ( !fopenProcessFile(pid, &fp, "comm", "r") )
        return false;
    if ( !fgets(name, (int)name_size, fp) )
    {
        fclose(fp);
        return false;
    }
    fclose(fp);

    ln = strlen(name);
    if ( ln > 0 && name[ln-1] == '\n' )
        name[ln-1] = 0;
    return true;
}

/**
 * Get the full path of the process executable via /proc/pid/exe.
 * Same string as the pathname column in /proc/pid/maps (incl. a possible " (deleted)").
 */
static
Bool getProcExePath(uint32_t pid, char* path, size_t path_size)
{
    char link[64];
    ssize_t n;

    snprintf(link, sizeof(link), "/proc/%u/exe", pid);
    n = readlink(link, path, path_size - 1);
    if ( n < 0 )
    {
        errsv = errno;
        return false;
    }
    path[n] = 0;
    return true;
}

/**
 * Get proc pid stats
 *
 * @param	pid uint32_t
 * @param	proc_stats ProcStat* structure to fill
 */
Bool getProcStat(uint32_t pid, ProcStat* proc_stat)
{
    Bool res = true;
    int s = 0;
    FILE* fp = NULL;
    char *line = NULL;
    size_t line_size = 0;
    ssize_t len = 0;
    const uint8_t bucket_max = 53;
    char* bucket[53]; // one more entry to mark uncommon value of comm
    size_t bucket_ln;
    char* rest = NULL;

    if ( !fopenProcessFile(pid, &fp, "stat", "r") )
    {
        res = false;
        goto clean;
    }
    len = getline(&line, &line_size, fp);
    if ( len == -1 )
    {
        res = false;
        goto clean;
    }

    rest = strrchr(line, ')'); // comm may contain ')' and spaces
    if ( rest == NULL || rest[1] == 0 )
    {
        res = false;
        goto clean;
    }
    rest += 2; // skip ") ", rest now starts at field 3 (state)
    bucket_ln = split(rest, " \n", bucket, bucket_max);
    if ( bucket_ln <= 21 )
    {
        res = false;
        goto clean;
    }

    s = parseUint32(bucket[1], &proc_stat->ppid, 10); // field 4
    if ( s != 0 )
    {
        EPrint("Parsing ppid failed! (0x%x)\n", s);
        res = false;
        goto clean;
    }
    proc_stat->state = bucket[0][0]; // field 3
    s = parseUint32(bucket[6], &proc_stat->flags, 10); // field 9
    if ( s != 0 )
    {
        EPrint("Parsing flags failed! (0x%x)\n", s);
        res = false;
        goto clean;
    }
    s = parseUint32(bucket[17], (uint32_t*)&proc_stat->num_threads, 10); // field 20
    if ( s != 0 )
    {
        EPrint("Parsing num_threads failed! (0x%x)\n", s);
        res = false;
        goto clean;
    }
    s = parseUint64(bucket[20], &proc_stat->vsize, 10); // field 23
    if ( s != 0 )
    {
        EPrint("Parsing vsize failed! (0x%x)\n", s);
        res = false;
        goto clean;
    }
    s = parseUint32(bucket[21], (uint32_t*)&proc_stat->rss, 10); // field 24
    if ( s != 0 )
    {
        EPrint("Parsing rss failed! (0x%x)\n", s);
        res = false;
        goto clean;
    }

clean:
    if ( line )
        free(line);
    if ( fp )
        fclose(fp);
    
    return res;
}

static
Bool isModule(ProcMapsEntry* entry)
{
    return entry->pathname[0] != 0 && entry->pathname[0] != '[' && entry->inode != 0;
}

static
Bool isSameFile(const ProcMapsEntry* a, const ProcMapsEntry* b)
{
    return a->inode != 0 && a->inode == b->inode && strcmp(a->dev, b->dev) == 0;
}

/**
 * List all fp modules.
 *
 * @param	pid uint32_t the target fp pid
 * @return	Bool success state
 */
Bool listProcessModules(uint32_t pid)
{
    FILE *fp = NULL;
    uint64_t module_nr = 0;
    ProcMapsEntry entry;
    ProcMapsEntry module; // first region of the current module, size accumulated
    char* line = NULL;
    size_t line_size = 0;

    memset(&entry, 0, sizeof(entry));
    memset(&module, 0, sizeof(module));

    if ( !fopenProcessMaps(pid, &fp) )
    {
        EPrint("Could not open process maps %u! (0x%x : %s)\n", pid, errsv, strerror(errsv));
        return false;
    }

    printProcessModulesTableHeader();

    while ( queryNextRegion(fp, &entry, &line, &line_size) )
    {
        if ( !isModule(&entry) )
            continue;

        if ( module_nr > 0 && isSameFile(&entry, &module) )
        {
            module.size += entry.size;
            continue;
        }

        if ( module_nr > 0 )
            printProcModule(&module, module_nr);

        memcpy(&module, &entry, sizeof(entry));
        module_nr++;
    }
    if ( module_nr > 0 )
        printProcModule(&module, module_nr);

    printf("\n");

    free(line);
    fclose(fp);

    return true;
}

void printProcessModulesTableHeader()
{
    printf("List of modules:\n");
    printf(" - %-*s | %-*s | %-*s | %*s | %*s | %*s\n",
            g_map_entry_col_width[0] + 2, "address", g_map_entry_col_width[0] + 2, "size", g_map_entry_col_width[1], "perms",
            g_map_entry_col_width[2] + 2, "offset", g_map_entry_col_width[3], "dev", g_map_entry_col_width[4], "inode");
    printf("----------------------------------------------------------------------------------\n");
}

int printProcModule(ProcMapsEntry* entry, size_t module_nr)
{
    char* name = NULL;
    getFileNameL(entry->pathname, &name);

    printf("%lu. Module: %s\n", module_nr, name);
    printf("   Path = %s\n", entry->pathname);
    printf("   0x%0*lx | 0x%0*lx | %*s | 0x%0*lx | %*s | %*lu\n",
            g_map_entry_col_width[0], entry->address, g_map_entry_col_width[0], entry->size, g_map_entry_col_width[1], entry->perms,
            g_map_entry_col_width[2], entry->offset, g_map_entry_col_width[3], entry->dev, g_map_entry_col_width[4], entry->inode);

    return 0;
}

Bool listProcessThreads(uint32_t pid)
{
    char path[64];
    DIR* dir = NULL;
    struct dirent* de;
    uint32_t tid;
    ProcStat thread_stat;
    char name[64];

    snprintf(path, sizeof(path), "/proc/%u/task", pid);
    dir = opendir(path);
    if ( !dir )
    {
        EPrint("Could not open %s: %s\n", path, strerror(errno));
        return false;
    }

    printf("List of threads:\n");
    printf("%-10s | %-8s | %s\n", "tid", "state", "name");
    printf("-----------+----------+---------------\n");

    while ( (de = readdir(dir)) != NULL )
    {
        if ( de->d_name[0] < '1' || de->d_name[0] > '9' )
            continue;
        if ( parseUint32(de->d_name, &tid, 10) != 0 )
            continue;

        name[0] = 0;
        getProcComm(tid, name, sizeof(name));
        if ( !getProcStat(tid, &thread_stat) )
            thread_stat.state = 0;

        printf("0x%08x | %-8s | %s\n", tid, getStateString(thread_stat.state), name);
    }
    printf("\n");

    closedir(dir);
    return true;
}

Bool listProcessMemory(uint32_t pid)
{
    Bool s;

    printProcessMemoryTableHeader();
    s = parseProcessMaps(pid, &printProcMapEntry);
    printf("\n");
    return s;
}

void printProcessMemoryTableHeader()
{
    printf("Memory Map:\n");
    printf("%-*s | %-*s | %-*s | %*s | %*s | %*s | %-*s\n",
        g_map_entry_col_width[0]+2, "address", g_map_entry_col_width[0]+2, "size", g_map_entry_col_width[1], "perms", g_map_entry_col_width[2]+2, "offset",
        g_map_entry_col_width[3], "dev", g_map_entry_col_width[4], "inode", g_map_entry_col_width[5], "name");
    printf("-------------------+--------------------+-------+------------+-------+----------+----------\n");
}

int printProcMapEntry(ProcMapsEntry* entry, uint64_t last_module_inode, size_t line_nr)
{
    char* name = NULL;

    if ( !isReadableRegion(entry) )
        setAnsiFormat(LIGHT_STYLE);

    printf("0x%0*lx | 0x%0*lx | %*s | 0x%0*lx | %*s | %*lu | ",
            g_map_entry_col_width[0], entry->address, g_map_entry_col_width[0], entry->size, g_map_entry_col_width[1], entry->perms,
            g_map_entry_col_width[2], entry->offset, g_map_entry_col_width[3], entry->dev, g_map_entry_col_width[4], entry->inode);

    if ( entry->pathname[0] != 0 )
    {
        getFileNameL(entry->pathname, &name);
        printf("%s", name);
    }
    printf("\n");

    if ( !isReadableRegion(entry) )
        resetAnsiFormat();

    return 0;
}

// glibc malloc, non-main arenas:
// each heap is an anonymous mapping aligned to HEAP_MAX_SIZE,
// [ rw-p : used part (mprotect_size) ][ ---p : reserved rest ],
// starting with a heap_info header.
// HEAP_MAX_SIZE = 2 * DEFAULT_MMAP_THRESHOLD_MAX = 2 * (4 MiB * sizeof(long)) = 64 MiB on 64-bit.
// (May differ if the glibc.malloc.hugetlb tunable is used.)
#define GLIBC_HEAP_MAX_SIZE (2ULL * 4 * 1024 * 1024 * sizeof(long))

// max distance of ar_ptr behind the heap start for the first heap of an arena
// (sizeof(heap_info): 32 before glibc 2.35, 48 since)
#define GLIBC_HEAP_INFO_MAX_SIZE (0x40)

// first fields of glibc's heap_info (malloc/arena.c), stable across versions
typedef struct GlibcHeapInfo
{
    uint64_t ar_ptr;        // arena (malloc_state) of this heap
    uint64_t prev;          // previous heap of the same arena, 0 for the first one
    uint64_t size;          // current size in bytes
    uint64_t mprotect_size; // size made PROT_READ|PROT_WRITE
} GlibcHeapInfo;

static Bool readGlibcHeapInfo(FILE* mem_fp, uint64_t address, GlibcHeapInfo* heap_info)
{
    if ( my_fseek(mem_fp, (int64_t)address, SEEK_SET) != 0 )
        return false;
    return fread(heap_info, sizeof(*heap_info), 1, mem_fp) == 1;
}

static Bool isGlibcHeap(const GlibcHeapInfo* heap_info, uint64_t address, uint64_t region_end, uint64_t page_size)
{
    Bool is_first_heap = heap_info->prev == 0;
    Bool arena_follows_header = heap_info->ar_ptr > address
                             && heap_info->ar_ptr - address <= GLIBC_HEAP_INFO_MAX_SIZE;

    return heap_info->mprotect_size != 0
        && ( heap_info->mprotect_size & (page_size - 1) ) == 0
        && heap_info->mprotect_size <= GLIBC_HEAP_MAX_SIZE
        && address + heap_info->mprotect_size <= region_end
        && heap_info->size != 0
        && heap_info->size <= heap_info->mprotect_size
        && is_first_heap == arena_follows_header;
}

static Bool isAnonymousRwRegion(const ProcMapsEntry* entry)
{
    return entry->inode == 0 && entry->pathname[0] == 0 && strcmp(entry->perms, "rw-p") == 0;
}

/**
 * List process heaps:
 *  - [heap]: glibc main arena (brk)
 *  - mmap'd glibc arena heaps, verified via their heap_info header in /proc/pid/mem.
 *    Without ptrace access, only unverified candidates (by address alignment) are shown.
 *
 * @param pid uint32_t
 * @param type int (Windows only)
 */
Bool listProcessHeaps(uint32_t pid, int type)
{
    FILE* fp = NULL;
    FILE* mem_fp = NULL;
    char* line = NULL;
    size_t line_size = 0;
    ProcMapsEntry entry;
    GlibcHeapInfo heap_info;
    uint64_t address;
    uint64_t region_end;
    uint64_t page_size = (uint64_t)sysconf(_SC_PAGESIZE);
    size_t heap_nr = 0;
    char info[128];

    if ( !fopenProcessMaps(pid, &fp) )
    {
        EPrint("Could not open process maps %u! (0x%x : %s)\n", pid, errsv, strerror(errsv));
        return false;
    }

    // optional: arena heaps can only be verified with ptrace access
    if ( !fopenProcessMemory(pid, &mem_fp, "r") )
        mem_fp = NULL;

    printProcessHeapsTableHeader();

    while ( queryNextRegion(fp, &entry, &line, &line_size) )
    {
        if ( strcmp(entry.pathname, "[heap]") == 0 )
        {
            printHeapLine(++heap_nr, entry.address, entry.size, entry.perms, "main arena (brk)");
            continue;
        }

        if ( !isAnonymousRwRegion(&entry) )
            continue;

        region_end = entry.address + entry.size;

        if ( mem_fp == NULL )
        {
            if ( (entry.address & (GLIBC_HEAP_MAX_SIZE - 1)) == 0 && entry.size <= GLIBC_HEAP_MAX_SIZE )
                printHeapLine(++heap_nr, entry.address, entry.size, entry.perms, "arena heap? (unverified, no ptrace access)");
            continue;
        }

        // merged VMAs may hold several heaps => check every aligned address in the region
        address = (entry.address + GLIBC_HEAP_MAX_SIZE - 1) & ~(GLIBC_HEAP_MAX_SIZE - 1);
        for ( ; address < region_end; address += GLIBC_HEAP_MAX_SIZE )
        {
            if ( !readGlibcHeapInfo(mem_fp, address, &heap_info) )
                continue;
            if ( !isGlibcHeap(&heap_info, address, region_end, page_size) )
                continue;

            snprintf(info, sizeof(info), "arena 0x%lx, used 0x%lx%s",
                     heap_info.ar_ptr, heap_info.size, (heap_info.prev == 0) ? ", first heap of arena" : "");
            printHeapLine(++heap_nr, address, heap_info.mprotect_size, entry.perms, info);
        }
    }

    if ( heap_nr == 0 )
        printf("No heap found.\n");
    printf("\n");

    free(line);
    fclose(fp);
    if ( mem_fp )
        fclose(mem_fp);

    return true;
}

void printProcessHeapsTableHeader()
{
    printf("List of heaps:\n");
    printf("%-4s | %-*s | %-*s | %-*s | %s\n", "nr",
        g_map_entry_col_width[0]+2, "address", g_map_entry_col_width[0]+2, "size", g_map_entry_col_width[1], "perms", "info");
    printf("-----+--------------------+--------------------+-------+------------------------------\n");
}

static void printHeapLine(size_t nr, uint64_t address, uint64_t size, const char* perms, const char* info)
{
    printf("%4zu | 0x%0*lx | 0x%0*lx | %*s | %s\n", nr,
        g_map_entry_col_width[0], address, g_map_entry_col_width[0], size, g_map_entry_col_width[1], perms, info);
}

/**
 * Writing is only possible with ptrace access.
 */
int writeProcessMemory(uint32_t pid, uint8_t *payload, uint32_t payload_ln, uint64_t start)
{
    FILE* fp = NULL;
    char* line = NULL;
    size_t line_size = 0;
    ProcMapsEntry entry;
    Bool mapped = false;
    FILE_INFO fi = { 0 };

    // /proc/pid/mem writes need the whole range to be mapped (perms don't matter, FOLL_FORCE)
    if ( fopenProcessMaps(pid, &fp) )
    {
        while ( getline(&line, &line_size, fp) != -1 )
        {
            if ( !parseProcMapsLine(line, &entry) )
                break;
            if ( addressIsInRegionRange(start, entry.address, entry.size) )
            {
                mapped = ( start + payload_ln <= entry.address + entry.size );
                break;
            }
        }
        free(line);
        fclose(fp);
    }
    else
    {
        EPrint("Could not open process maps %u! (0x%x : %s)\n", pid, errsv, strerror(errsv));
        return -1;
    }
    if ( !mapped )
    {
        EPrint("Address range 0x%lx - 0x%lx is not (completely) mapped in process %u!\n", 
               start, start + payload_ln, pid);
        return -1;
    }

    snprintf(fi.path, sizeof(fi.path), "/proc/%u/mem", pid);
    return overwrite(&fi, payload, payload_ln, start);
}

/**
 *
 * TODO: check out "process_vm_readv", "process_vm_writev"
 *
 * @param pid
 * @param start uint64_t absolute start offset
 * @param skip_bytes
 * @param needle
 * @param needle_ln
 * @return
 */
Bool printProcessRegions(uint32_t pid, uint64_t start, uint32_t skip_bytes, FIND_CFG *find_cfg)
{
    FILE* fp = NULL;
    FILE* mem_fp = NULL;
    ProcMapsEntry entry;
    Bool res = true;
    int print_s = 0;
    
    char* line = NULL;
    size_t line_size = 0;

    uint64_t base_off = 0;
    uint64_t found = FIND_FAILURE;

    char* file_name = NULL;

    ProcMapsEntry last_entry;
    memset(&last_entry, 0, sizeof(last_entry));
    uint64_t last_base = 0;
    uint64_t printed_module_base = 0;

    // keep /proc/pid/mem open for the whole run
    if ( !fopenProcessMemory(pid, &mem_fp, "r") )
    {
        EPrint("Could not open /proc/%u/mem: %s\n"
               "Reading another process needs ptrace access (same uid and kernel.yama.ptrace_scope, or CAP_SYS_PTRACE).\n",
               pid, strerror(errsv));
        res = false;
        goto clean;
    }

    if ( !fopenProcessMaps(pid, &fp) )
    {
        EPrint("Could not open process maps %u! (0x%x : %s)\n", pid, errsv, strerror(errsv));
        res = false;
        goto clean;
    }

    if ( (g_print_flags.mode&MODE_FLAG_FIND) )
    {
        int s = Finder_initFailure(find_cfg->needle, find_cfg->needle_ln, NULL);
        if ( s != 0 )
        {
            res = false;
            goto clean;
        }
    }

    while ( queryNextRegion(fp, &entry, &line, &line_size) )
    {
        DPrint("next region:\n");
        // set correct entry base
        if ( isSameFile(&entry, &last_entry) )
            entry.base = last_base;
        else
            last_base = entry.base;

        memcpy(&last_entry, &entry, sizeof(entry));

        if ( !isReadableRegion(&entry) )
            continue;

        if ( skipQuittedModuleRegions(&entry, print_s, printed_module_base) )
            continue;

        // skip until start offset is reached
        if ( start != 0 && start >= entry.address + entry.size )
        {
            continue;
        }
        else
        {
            if ( start > 0 )
            {
                base_off = (start > entry.address) ? start - entry.address : 0;
                printed_module_base = entry.base;
                print_s = 1;
            }
            start = 0;
        }

        file_name = NULL;
        getFileNameL(entry.pathname, &file_name);

        if ( reachedNextModule(printed_module_base, entry.base) )
        {
            if ( !confirmContinueWithNextRegion(file_name, entry.address) )
                break;
            else
                print_s = 1;
        }

        if ( print_s == 1 )
            printRegionInfo(&entry, file_name);

        if ( (g_print_flags.mode&MODE_FLAG_FIND) )
        {
            found = findNeedleInProcessMemoryBlock(mem_fp, entry.address, entry.size, base_off, find_cfg);
            if ( feof(mem_fp) )
            {
                EPrint("Process %u has exited.\n", pid);
                break;
            }
            if ( found == FIND_FAILURE )
            {
                printed_module_base = entry.base;
                base_off = 0;
                continue;
            }
            else
            {
                found = found - entry.address;
                base_off = normalizeOffset(found, &skip_bytes);
                Printer_setHighlightBytes(find_cfg->needle_ln);
                Printer_setHighlightWait(skip_bytes);
                skip_bytes = 0;
                print_s = 1;
            }
        }

        print_s = printRegionProcessMemory(mem_fp, entry.address, base_off, entry.size, found, print_s, find_cfg);
        if ( print_s < 0 )
            break;
        if ( feof(mem_fp) )
        {
            EPrint("Process %u has exited.\n", pid);
            break;
        }
        
        printed_module_base = entry.base;
        base_off = 0;
    }

clean:
    free(line);
    if ( fp)
        fclose(fp);
    if ( mem_fp)
        fclose(mem_fp);
    Finder_cleanUp();

    return res;
}

static Bool queryNextRegion(FILE* fp, ProcMapsEntry* entry, char** line, size_t* line_size)
{
    if ( getline(line, line_size, fp) == -1 )
        return false;
    if ( !parseProcMapsLine(*line, entry) )
    {
        EPrint("Could not parse entry!\n");
        return false;
    }
    return true;
}

void printRegionInfo(ProcMapsEntry* entry, const char* file_name)
{
    printf("%s (0x%lx - 0x%lx):\n", (file_name!=NULL)?file_name:"", entry->address, entry->address + entry->size);
}

/**
 * Check if region belongs to a quitted module (user pressed 'q').
 *
 * print_s == 1 => quit printing last entry (module) has been chosen
 * printed_module_base == entry.base => still in actual module
 */
Bool skipQuittedModuleRegions(ProcMapsEntry* entry, int print_s, uint64_t printed_module_base)
{
    return print_s == 1 && printed_module_base == entry->base;
}

Bool reachedNextModule(uint64_t printed_module_base, uint64_t entry_base)
{
    return printed_module_base != entry_base;
}

/**
 * Find needle in a process memory block.
 *
 * @param pid
 * @param base_addr
 * @param base_size
 * @param offset
 * @param needle
 * @param needle_ln
 * @return uint64_t absolute found address
 */
uint64_t
findNeedleInProcessMemoryBlock(FILE* mem_fp, uint64_t base_addr, uint64_t base_size, uint64_t offset, FIND_CFG *find_cfg)
{
    return findNeedleInFP(find_cfg->needle, find_cfg->needle_ln, base_addr+offset, mem_fp, base_addr+base_size, find_cfg->flags);
}

/**
 *
 * @param fp FILE* process handle
 * @param base_addr uint64_t module base address
 * @param base_off uint64_t base offset in module to start at printing
 * @param size uint64_t size of module
 * @param found uint64_t found offset
 * @param print_s int auto print flag
 * @return 0 if end of block is reached, 1 if forced to quit, -1 error
 */
int printRegionProcessMemory(FILE* fp, uint64_t base_addr, uint64_t base_off, uint64_t size, uint64_t found, int print_s, FIND_CFG *find_cfg)
{
    uint8_t block[BLOCK_SIZE] = {0};
    char input;
    uint32_t skip_bytes;
    int s = 0;
    uint16_t block_size = BLOCK_SIZE;
    uint64_t nr_of_parts = g_print_flags.block_length / block_size;
    if ( g_print_flags.block_length % block_size != 0 ) nr_of_parts++;
    uint64_t base_end = base_addr + size;

    DPrint("printRegionProcessMemory\n");
    DPrint(" - base_addr: 0x%lx\n", base_addr);
    DPrint(" - base_off: 0x%lx\n", base_off);
    DPrint(" - size: 0x%lx\n", size);
    DPrint(" - found: 0x%lx\n", found);
    base_off += base_addr;
    DPrint(" - base_off: 0x%lx\n", base_off);

    // prevent auto print, if next region of a module is accessed, to prevent printing two blocks at once
    if ( print_s == 1 )
        base_off = printBlock(&g_print_flags, nr_of_parts, block, fp, block_size, base_off, base_end, g_print_flags.block_length);

    if ( !(g_print_flags.mode&MODE_FLAG_CONTINUOUS_PRINTING) )
    {
        s = 1;
        goto clean;
    }
    while ( base_off != UINT64_MAX )
    {
        input = getch();

        if ( input == ENTER )
        {
            base_off = printBlock(&g_print_flags, nr_of_parts, block, fp, block_size, base_off, base_end, g_print_flags.block_length);
        }
        else if ( (g_print_flags.mode&MODE_FLAG_FIND) && input == NEXT )
        {
            found = findNeedleInProcessMemoryBlock(fp, base_addr, size, found + find_cfg->needle_ln, find_cfg);
            if ( found == FIND_FAILURE )
            {
                s = 0;
                break;
            }

            found -= base_addr;
            base_off = normalizeOffset(found, &skip_bytes);
            Printer_setHighlightBytes(find_cfg->needle_ln);
            Printer_setHighlightWait(skip_bytes);
            skip_bytes = 0;

            printf("\n");
            base_off = printBlock(&g_print_flags, nr_of_parts, block, fp, block_size, base_addr+base_off, base_end, g_print_flags.block_length);
        }
        else if ( input == QUIT )
        {
            s = 1;
            break;
        }
    }

clean:
    return s;
}

static int comparePids(const struct dirent **a, const struct dirent **b)
{
    unsigned long pid_a = strtoul((*a)->d_name, NULL, 10);
    unsigned long pid_b = strtoul((*b)->d_name, NULL, 10);
    return (pid_a > pid_b) - (pid_a < pid_b);
}

Bool listRunningProcesses()
{
    struct dirent **namelist;
    int n;

    printf("List of processes\n");
    printf("%-10s | %-10s | %8s | %-18s | %-10s | %-8s | %s\n", "pid", "ppid", "threads", "vsize", "rss(pg)", "state", "name");
    printf("-----------+------------+----------+--------------------+------------+----------+---------------\n");

    n = scandir("/proc", &namelist, filter, comparePids);
    if ( n < 0 )
        perror("listRunningProcesses: scandir failed.");
    else
    {
        for ( int i = 0; i < n; i++ )
        {
            processdir(namelist[i]);
            free(namelist[i]);
        }
        free(namelist);
    }

    printf("\n");

    return true;
}

int filter(const struct dirent *dir)
{
    static uid_t user = (uid_t)-1;
    struct stat dirinfo;
    char path[sizeof("/proc/") + NAME_MAX];

    if ( fnmatch("[1-9]*", dir->d_name, 0) != 0 )
        return 0;
    
    snprintf(path, sizeof(path), "/proc/%s", dir->d_name);
    if ( user == (uid_t)-1 )
        user = getuid();
    if ( stat(path, &dirinfo) < 0 )
        return 0; // process vanished meanwhile
    
    return user == 0 || user == dirinfo.st_uid;
}

void processdir(const struct dirent *dir)
{
    uint32_t pid;
    char exe_path[PATH_MAX] = {0};
    char comm[64] = {0};
    char* exe_name = NULL;
    const char* proc_name = "";
    ProcStat proc_stat;

    parseUint32(dir->d_name, &pid, 10);

    // name: basename of /proc/pid/exe (exact, not affected by argv rewriting),
    // fallback /proc/pid/comm (kernel threads, zombies, no access)
    if ( getProcExePath(pid, exe_path, sizeof(exe_path)) )
    {
        getFileNameL(exe_path, &exe_name);
        proc_name = exe_name;
    }
    else if ( getProcComm(pid, comm, sizeof(comm)) )
    {
        proc_name = comm;
    }
    
    if ( !getProcStat(pid, &proc_stat) )
    {
        return;
    }

    printf("0x%08x | 0x%08x | %8d | 0x%016lx | 0x%08x | %-8s | %s\n",
            pid, proc_stat.ppid, proc_stat.num_threads, proc_stat.vsize, proc_stat.rss, getStateString(proc_stat.state), proc_name);
}

Bool listProcessStackTrace(uint32_t pid)
{
    printf("listProcessStackTrace: Not implemented yet!\n");
    return false;
}

static const char* getStateString(char c)
{
    switch ( c )
    {
        case 'R': return "Running";
        case 'S': return "Sleeping";
        case 'D': return "Disk wait";
        case 'Z': return "Zombie";
        case 'T': return "Stopped";
        case 't': return "Tracing";
        case 'X':
        case 'x': return "Dead";
        case 'K': return "Wakekill";
        case 'W': return "Waking";
        case 'P': return "Parked";
        case 'I': return "Idle";      // since Linux 4.14, kernel threads
        default:  return "None";
    }
}
