// Stand-in for miniz.h, which AMD's api/internal/ffx_blob_decompress.h includes to inflate compressed shader blobs.
//
// tools/fsr3lib/build.py embeds every SPIR-V module uncompressed, so ffxDecompressShaderBlob never meets the
// compression magic and never calls mz_uncompress; this stub only has to declare what that header names. Should it
// ever be called, it reports a data error and the backend's shader module creation fails loudly.
#pragma once

typedef unsigned char mz_uint8;
typedef unsigned long mz_ulong;

#define MZ_OK 0
#define MZ_DATA_ERROR (-3)

static inline int mz_uncompress(unsigned char *dst, mz_ulong *dst_len, const unsigned char *src, mz_ulong src_len)
{
    (void)dst;
    (void)dst_len;
    (void)src;
    (void)src_len;
    return MZ_DATA_ERROR;
}
