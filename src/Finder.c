#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "utils/common_fileio.h"
#include "utils/Strings.h"
#include "Finder.h"
#include "Globals.h"

static uint16_t* g_failure = NULL;

int Finder_initFailure(const uint8_t* needle, uint32_t needle_ln, uint16_t** failure)
{
    if ( needle == NULL || needle_ln == 0 || needle_ln > FINDER_MAX_NEEDLE_LN )
    {
        EPrint("Needle length 0x%x not in [0x1, 0x%x]!\n", needle_ln, FINDER_MAX_NEEDLE_LN);
        return -1;
    }
    if ( failure == NULL )
        Finder_cleanUp();

    uint16_t* f = (uint16_t*) calloc(needle_ln, sizeof(uint16_t));
    if ( !f )
        return -1;

    computeFailure(needle, needle_ln, f);

    // TODO make param mandatory not NULL, delete global g_failure
    if ( failure )
        *failure = f;
    else
        g_failure = f;

    return 0;
}

///**
// * Find the needle in the file starting from an offset.
// *
// * @param	needle uint8_t*
// * @param	needle_ln uint32_t
// * @param	offset size_t
// * @return	size_t the offset of the found needle or FIND_FAILURE, if not found
// */
//size_t find(const char* path, const uint8_t* needle, uint32_t needle_ln, size_t offset, size_t max_offset, uint32_t flags)
//{
//    size_t found;
//
//    // locally alloc failure
//    //uint16_t* f = NULL;
//    //f = (uint16_t*) calloc(needle_ln, sizeof(uint16_t));
//    //computeFailure(needle, needle_ln, f);
//
//    found = findNeedleInFile(path, needle, needle_ln, offset, max_offset, flags);
////	uint8_t remainder = 0;
//
////	n_found = normalizeOffset(found, &remainder);
////	if ( found == FIND_FAILURE )
////		printf("Pattern not found!\n");
////	else
////		print(n_found, remainder);
//
//    //free(f);
//
//    return found;
//}

/**
 * KMPMatch
 *
 * @param needle uint8_t*
 * @param needle_ln uint32_t
 * @param offset size_t
 * @return
 */
size_t findNeedleInFile(const char* path, const uint8_t* needle, uint32_t needle_ln, size_t offset, size_t max_offset, uint32_t flags)
{
//	printf("BLOCK_SIZE: %u\n",BLOCK_SIZE);
    FILE* fi;
    size_t found;

    errno = 0;
    fi = fopen(path, "rb");
    int errsv = errno;
    if ( !fi )
    {
        EPrint("Could not open \"%s\". (0x%x)\n", path, errsv);
        return FIND_FAILURE;
    }

    found = findNeedleInFP(needle, needle_ln, offset, fi, max_offset, flags);

    fclose(fi);

    return found;
}

/**
 * Find needle with given failure and FILE*.
 *
 * @param needle
 * @param needle_ln
 * @param offset
 * @param failure
 * @param fi
 * @return size_t the found offset or FIND_FAILURE
 */
size_t findNeedleInFP(const uint8_t* needle, uint32_t needle_ln, size_t offset, FILE* fi, size_t max_offset, uint32_t flags)
{
    uint8_t buf[BLOCK_SIZE];
    const uint16_t buf_ln = BLOCK_SIZE;
    size_t n = buf_ln;
    size_t read_size = buf_ln;
    size_t block_i, j;
    size_t found = FIND_FAILURE;
    int s = 0;

    //DPrint("findNeedleInFP(0x%zx, 0x%zx)\n", offset, max_offset);
    //DPrint("  flags: 0x%x\n", flags);

    if ( !g_failure )
    {
        EPrint("g_failure not initialized!\n");
        return FIND_FAILURE;
    }

    j = 0;

    while ( n == buf_ln )
    {
//      printf("\r0x%lx", offset);
        if ( offset > max_offset )
            break;

        if ( offset + read_size > max_offset )
            read_size = max_offset - offset;

        s = my_fseek(fi, offset, SEEK_SET);
        if ( s != 0 )
            break;
        n = fread(buf, 1, read_size, fi);
        
        if ( flags & FIND_FLAG_CASE_INSENSITIVE )
        {
            // Works for -fa and -fu (utf-16le ascii): 
            // only 'a'-'z' bytes are touched, 
            // the 0x00 high bytes of ascii-range utf-16 code units are left as is.
            toUpperCaseA((char*)buf, n);
        };

        block_i = findNeedleInBlock(needle, needle_ln, buf, &j, n);

        if ( j == needle_ln )
        {
            found = offset + block_i - needle_ln + 1;
            break;
        }

        offset += block_i;
    }
    return found;
}

/**
 * Find the needle in a loaded block.
 * If the needle has been found, j==needle_ln and the found offset in the block is the returned value.
 *
 * @param needle uint8_t* the needle
 * @param needle_ln uint32_t length of the needle
 * @param buf uint8_t* haystack buffer to find the needle in
 * @param j
 * @param n
 * @return	size_t returns n if no match, otherwise the index of the last byte of the match.
 */
size_t findNeedleInBlock(const uint8_t* needle, uint32_t needle_ln, const uint8_t* buf, size_t* j, size_t n)
{
    size_t buf_i;
    size_t needle_i = *j;
    
    for ( buf_i = 0; buf_i < n; buf_i++ )
    {
        while ( needle_i > 0 && needle[needle_i] != buf[buf_i] )
        {
            needle_i = g_failure[needle_i - 1];
        }
        if ( needle[needle_i] == buf[buf_i] )
        {
            needle_i++;
        }
        if ( needle_i == needle_ln )
            break;
    }
    
    *j = needle_i;

    return buf_i;
}

/**
 * Computes the failure function using a boot-strapping process,
 * where the pattern is matched against itself.
 *
 * @param pattern uint8_t*
 * @param pattern_ln size_t
 * @param failure uint16_t
 */
void computeFailure(const uint8_t* pattern, size_t pattern_ln, uint16_t* failure_)
{
    uint32_t i = 0, j = 0;

    for ( i = 1; i < pattern_ln; i++ )
    {
        while ( j > 0 && pattern[j] != pattern[i] )
        {
            j = failure_[j - 1];
        }
        if ( pattern[j] == pattern[i] )
        {
            j++;
        }
        failure_[i] = (uint16_t)j;
    }
}

void Finder_cleanUp()
{
    if ( g_failure != NULL )
        free(g_failure);
    g_failure = NULL;
}
