/* liblzma's configuration for the game's archive reader: decoders only, one thread, no checks of .xz files. One file for both
 * targets: x86_64-w64-mingw32 and x86_64-linux-gnu. */
#ifndef XCX_LIBLZMA_CONFIG_H
#define XCX_LIBLZMA_CONFIG_H

#define HAVE_STDBOOL_H 1
#define HAVE__BOOL 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_LIMITS_H 1
#define HAVE___BUILTIN_EXPECT 1
#define HAVE___BUILTIN_ASSUME_ALIGNED 1
#define HAVE___BUILTIN_BSWAPXX 1
#define HAVE_IMMINTRIN_H 1
#define TUKLIB_FAST_UNALIGNED_ACCESS 1
#define SIZEOF_SIZE_T 8
#define ASSUME_RAM 128
#define NDEBUG 1
#define PACKAGE_NAME "XZ Utils"
#define PACKAGE_URL "https://tukaani.org/xz/"

#define HAVE_DECODERS 1
#define HAVE_DECODER_LZMA1 1
#define HAVE_DECODER_LZMA2 1
#define HAVE_DECODER_DELTA 1
#define HAVE_DECODER_X86 1
#define HAVE_DECODER_ARM 1
#define HAVE_DECODER_ARMTHUMB 1
#define HAVE_DECODER_ARM64 1
#define HAVE_DECODER_POWERPC 1
#define HAVE_DECODER_IA64 1
#define HAVE_DECODER_SPARC 1
#define HAVE_DECODER_RISCV 1

#ifdef _WIN32
#define LZMA_API_STATIC 1
#endif

#endif
