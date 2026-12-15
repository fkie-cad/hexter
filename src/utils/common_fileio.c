#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <errno.h>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

#include "common_fileio.h"
#include "../print.h"

// 64-bit offset, may be negative for SEEK_CUR/SEEK_END, returns 0 or -1 with errno set.
int my_fseek(FILE* stream, int64_t offset, int whence)
{
    int s = 0;
    errno = 0;
#if defined(_WIN32)
    s = _fseeki64(stream, (__int64)offset, whence);
#else
    s = fseeko(stream, (off_t)offset, whence);
#endif

    return s;
}

#if !defined(_WIN32)
// Block devices report st_size 0, so get their size by seeking to the end.
static int getDeviceSize(const char* path, size_t* size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if ( fd < 0 )
        return errno ? errno : EIO;
    off_t end = lseek(fd, 0, SEEK_END);
    int errsv = errno;
    close(fd);
    if ( end < 0 )
        return errsv ? errsv : EIO;
    if ( (uintmax_t)end > (uintmax_t)SIZE_MAX )
        return EFBIG;
    *size = (size_t)end;
    return 0;
}
#endif


// Get the size of a regular file or block device via stat.
// Returns 0 on success and sets *size; otherwise an errno value (ENOENT, EINVAL for non-regular files, EFBIG, ...).
int getFileSize(const char* path, size_t* size)
{
    if (path == NULL || size == NULL)
        return EINVAL;

#if defined(_WIN32)
    struct _stat64 st;
    if (_stat64(path, &st) != 0)
        return errno ? errno : EIO;
    if ((st.st_mode & _S_IFMT) != _S_IFREG)
        return EINVAL; // directory, device, ...
#else
    struct stat st;
    if (stat(path, &st) != 0)
        return errno ? errno : EIO;
    if (S_ISBLK(st.st_mode))
        return getDeviceSize(path, size);
    if (!S_ISREG(st.st_mode))
        return EINVAL; // directory, char device, fifo, ...
#endif

    if ( st.st_size < 0 || (uintmax_t)st.st_size > (uintmax_t)SIZE_MAX )
        return EFBIG;

    *size = (size_t)st.st_size;
    return 0;
}

size_t readFile(FILE* fi, size_t begin, size_t size, unsigned char* data, int* errsv)
{
    size_t n = 0;
    int s = 0;

    errno = 0;
    s = my_fseek(fi, begin, SEEK_SET);
    *errsv = errno;
    if ( s != 0 )
    {
        EPrint("FSeek failed! (0x%x)\n", *errsv);
        return 0;
    }

    errno = 0;
    n = fread(data, 1, size, fi);
    *errsv = ferror(fi) ? ( errno ? errno : EIO ) : 0;

    return n;
}
