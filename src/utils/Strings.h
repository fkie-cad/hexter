#ifndef HEXTER_SRC_UTILS_STRINGS_H
#define HEXTER_SRC_UTILS_STRINGS_H

#include <stdio.h>
#include <stdint.h>

#define STRIP_WHITE_SPACE_ERROR_STRING_NULL (-1)
#define STRIP_WHITE_SPACE_ERROR_TOO_BIG (-2)

typedef int (IS_1C_SEPARATOR)(char c);
typedef IS_1C_SEPARATOR *PIS_1C_SEPARATOR;

typedef int (IS_2C_SEPARATOR)(const char *c);
typedef IS_2C_SEPARATOR *PIS_2C_SEPARATOR;

int is1CSeparator(char c);
int is2CSeparator(const char *c);

int cleanBytes(char* String, uint32_t MaxSize, PIS_1C_SEPARATOR Is1CSeparator, PIS_2C_SEPARATOR Is2CSeparator);

size_t split(char* str, const char* delimiter, char** bucket, const size_t bucket_max);
size_t splitArgs(char *buffer, char *argv[], size_t argv_size);
size_t splitArgsCSM(char *buffer, char *argv[], size_t argv_size, char som, char scm);

int toUpperCaseCA(char* c);
int toUpperCaseA(char* buffer, size_t size);

int UTF8ToUTF16LE(unsigned char* outb, size_t* outlen, const unsigned char* in, size_t* inlen);
//int UTF16LEToUTF8(unsigned char* out, size_t* outlen, const unsigned char* inb, size_t* inlenb);

#endif
