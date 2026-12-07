#pragma once

// [env:native-windows-mui], force-included ahead of every translation unit: the POSIX/glibc
// bits MUI's dependencies take for granted and MinGW-w64 leaves out. device-ui's own gaps
// (SDL driver, mkdir/statvfs, pointer casts) are fixed in the device-ui fork.
#ifdef _WIN32

// 64-bit off_t everywhere, as on 64-bit Linux. Defined before any header fixes off_t, so
// PosixStorage.cpp's own `#define _FILE_OFFSET_BITS 64` cannot disagree with the
// `struct stat` layout a header already chose (stat64 writing 56 bytes into 48).
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif

// glibc's <sys/types.h> typedef; PNGdec's inflate.c uses it.
typedef unsigned int uint;

#endif // _WIN32
