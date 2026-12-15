#ifndef COMMON_FILEIO_H
#define COMMON_FILEIO_H

#include <stdint.h>
#include <stdio.h>

int my_fseek(FILE* stream, int64_t offset, int whence);
int getFileSize(const char* path, size_t* size);
size_t readFile(FILE* fi, size_t begin, size_t size, unsigned char* data, int* errsv);

#endif
