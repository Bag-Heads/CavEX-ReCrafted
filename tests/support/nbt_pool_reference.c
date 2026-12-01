/*
 * -----------------------------------------------------------------------------
 * "THE BEER-WARE LICENSE" (Revision 42):
 * Lukas Niederbremer <webmaster@flippeh.de> and Clark Gaebel <cg.wowus.cg@gmail.com>
 * wrote this file. As long as you retain this notice you can do whatever you
 * want with this stuff. If we meet some day, and you think this stuff is worth
 * it, you can buy us a beer in return.
 * -----------------------------------------------------------------------------
 */
#include "cNBT/nbt.h"
#include "cNBT/buffer.h"
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#define CHUNK_SIZE 4096
struct buffer nbt_pool_reference_compress(const void* mem,
                                size_t len,
                                nbt_compression_strategy strat, int level)
{
    struct buffer ret = BUFFER_INIT;

    errno = NBT_OK;

    if((mem == NULL && len != 0) || len > UINT_MAX)
        return (errno = NBT_ERR), BUFFER_INIT;

    z_stream stream = {
        .zalloc   = Z_NULL,
        .zfree    = Z_NULL,
        .opaque   = Z_NULL,
        .next_in  = (void*)mem,
        .avail_in = len
    };

    /* "The default value is 15"... */
    int windowbits = 15;

    /* ..."Add 16 to windowBits to write a simple gzip header and trailer around
     * the compressed data instead of a zlib wrapper." */
    if(strat == STRAT_GZIP)
        windowbits += 16;

    if(deflateInit2(&stream,
                    level,
                    Z_DEFLATED,
                    windowbits,
                    8,
                    Z_DEFAULT_STRATEGY
                   ) != Z_OK)
    {
        errno = NBT_EZ;
        return BUFFER_INIT;
    }

    /* CaveWii: pin the gzip header's OS byte (RFC 1952 offset 9) to 0. Without
     * a header zlib writes its compile-time OS_CODE there -- 0x0a from a Win32
     * zlib, 0x03 from the Unix/devkitPPC one -- so the same level.dat was not
     * byte-identical across PC, Linux and the Wii. Beta 1.7.3 wrote level.dat
     * through java.util.zip.GZIPOutputStream, whose writeHeader() emits the
     * fixed 10-byte header {0x1f, 0x8b, 8, 0, 0,0,0,0, 0, 0} on the Java 6/8
     * runtimes of that era: FLG 0, MTIME 0, XFL 0, OS 0. An all-zero gz_header
     * reproduces zlib's default header (FLG 0, MTIME 0, XFL from the level)
     * with only the OS byte changed. Readers ignore the byte, so saves carrying
     * 0x0a/0x03 still load; the unchanged-NBT skip in level_archive_flush
     * compares uncompressed bytes, so they are not rewritten just for this. */
    gz_header header;
    if(strat == STRAT_GZIP) {
        memset(&header, 0, sizeof(header));
        header.os = 0;
        if(deflateSetHeader(&stream, &header) != Z_OK)
        {
            errno = NBT_EZ;
            (void)deflateEnd(&stream);
            return BUFFER_INIT;
        }
    }

    assert(stream.avail_in == len); /* I'm not sure if zlib will clobber this */

    for(;;) {
        if(buffer_reserve(&ret, ret.len + CHUNK_SIZE))
        {
            errno = NBT_EMEM;
            goto compression_error;
        }

        stream.next_out  = ret.data + ret.len;
        stream.avail_out = CHUNK_SIZE;

        int zlib_ret = deflate(&stream, Z_FINISH);
        size_t produced = CHUNK_SIZE - stream.avail_out;
        ret.len += CHUNK_SIZE - stream.avail_out;

        if(zlib_ret == Z_STREAM_END)
            break;
        if(zlib_ret != Z_OK || produced == 0)
            goto compression_error;
    }

    (void)deflateEnd(&stream);
    return ret;

compression_error:
    if(errno == NBT_OK)
        errno = NBT_EZ;

    (void)deflateEnd(&stream);
    buffer_free(&ret);
    return BUFFER_INIT;
}
