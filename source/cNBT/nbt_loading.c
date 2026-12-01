/*
 * -----------------------------------------------------------------------------
 * "THE BEER-WARE LICENSE" (Revision 42):
 * Lukas Niederbremer <webmaster@flippeh.de> and Clark Gaebel <cg.wowus.cg@gmail.com>
 * wrote this file. As long as you retain this notice you can do whatever you
 * want with this stuff. If we meet some day, and you think this stuff is worth
 * it, you can buy us a beer in return.
 * -----------------------------------------------------------------------------
 */
#include "nbt.h"

#include "buffer.h"
#include "list.h"
#include "nbt_pool.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

/*
 * zlib resources:
 *
 * http://zlib.net/manual.html
 * http://zlib.net/zlib_how.html
 * http://www.gzip.org/zlib/zlib_faq.html
 */

/* The number of bytes to process at a time */
#define CHUNK_SIZE 4096

/* Save files are tiny compared with this ceiling (a chunk is normally below
 * 256 KiB uncompressed). Bound both sides so a corrupt gzip/zlib stream cannot
 * consume the Wii heap before the structural parser gets a chance to reject it. */
#define NBT_MAX_COMPRESSED_BYTES   (8u * 1024u * 1024u)
#define NBT_MAX_DECOMPRESSED_BYTES (8u * 1024u * 1024u)

/* Four active-thread-exclusive contexts. A lease covers the entire codec
 * call, including every error path. Main (level/player saves and importer),
 * server worker (region saves/loads), and async I/O consumers cannot share a
 * live z_stream. Released slots are reusable by replacement worker threads;
 * no Wii compiler TLS, permanent thread-ID registry, or libc fallback. */
#define CODEC_SLOTS 4u
#define CODEC_BUDGET (640u * 1024u)
struct codec_slot {
    unsigned busy;
    size_t bytes;
    z_stream encoder[2], decoder;
    gz_header gzip_header; /* live for the retained stream lifetime */
    bool enc_live[2], dec_live;
    int level[2];
};
static struct codec_slot codecs[CODEC_SLOTS];
/* SAVE-ON-CARVE-EMPTY: the chunk save's own codec. Its zlib state lives in the
 * save reserve (taken at world open), is used only inside a save scope, and is
 * never shared with loads, level.dat or the I/O worker. */
static struct codec_slot s_save_codec;
/* TEST SEAM (no effect unless a test arms it): the save codec's next
 * `alloc_refusals` state allocations are refused (a codec init that cannot
 * be placed), and its next `deflate_failures` deflate calls report failure
 * mid-stream. */
static unsigned s_test_save_alloc_refusals, s_test_save_deflate_failures;
void nbt_save_codec_test_faults(unsigned alloc_refusals, unsigned deflate_failures)
{
    s_test_save_alloc_refusals = alloc_refusals;
    s_test_save_deflate_failures = deflate_failures;
}
union codec_header { long double align; size_t bytes; };
static voidpf codec_alloc(voidpf opaque, uInt items, uInt size)
{
    struct codec_slot* c = opaque;
    if(size && items > (SIZE_MAX - sizeof(union codec_header)) / size) goto refused;
    size_t n = (size_t)items * size + sizeof(union codec_header);
    if(n > CODEC_BUDGET - c->bytes) goto refused;
    if(c == &s_save_codec && s_test_save_alloc_refusals) {
        s_test_save_alloc_refusals--;
        goto refused;
    }
    union codec_header* p = c == &s_save_codec ? nbt_save_reserve_alloc_fixed(n)
        : nbt_pool_alloc(n);
    if(!p) goto refused;
    p->bytes = n; c->bytes += n;
    return p + 1;
refused:
    /* inflate allocates its window lazily, outside inflateInit2. Census at
     * the allocator, so Z_MEM_ERROR on either call cannot evade the gate. */
    HW_MEM2_REFUSAL();
    fprintf(stderr, "[nbt] strict codec allocation refused (%u x %u); no heap fallback\n", items, size);
    return NULL;
}
static void codec_free(voidpf opaque, voidpf ptr)
{
    if(!ptr) return;
    struct codec_slot* c = opaque;
    union codec_header* p = (union codec_header*)ptr - 1;
    size_t n = p->bytes;
    c->bytes -= n;
    if(c == &s_save_codec) nbt_save_reserve_free_fixed(p);
    else nbt_pool_free(p, n);
}
static struct codec_slot* codec_take(void)
{
    if(nbt_save_scope_active()) {
        unsigned expected = 0;
        if(__atomic_compare_exchange_n(&s_save_codec.busy, &expected, 1, false,
                                      __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return &s_save_codec;
    }
    for(unsigned i = 0; i < CODEC_SLOTS; i++) {
        unsigned expected = 0;
        if(__atomic_compare_exchange_n(&codecs[i].busy, &expected, 1, false,
                                      __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return &codecs[i];
    }
    HW_MEM2_REFUSAL();
    fprintf(stderr, "[nbt] codec pool exhausted (4 active threads); operation refused\n");
    errno = NBT_EMEM;
    return NULL;
}
static void codec_release(struct codec_slot* c)
{
    __atomic_store_n(&c->busy, 0, __ATOMIC_RELEASE);
}

/*
 * Reads a whole file into a buffer. Returns a NULL buffer and sets errno on
 * error.
 */
static struct buffer read_file(FILE* fp)
{
    struct buffer ret = BUFFER_INIT;

    size_t bytes_read;

    do {
        if(ret.len >= NBT_MAX_COMPRESSED_BYTES)
        {
            int extra = fgetc(fp);
            if(extra == EOF && !ferror(fp)) break;
            return (errno = ferror(fp) ? NBT_EIO : NBT_EREFUSED), buffer_free(&ret), BUFFER_INIT;
        }

        size_t request = CHUNK_SIZE;
        if(request > NBT_MAX_COMPRESSED_BYTES - ret.len)
            request = NBT_MAX_COMPRESSED_BYTES - ret.len;

        if(buffer_reserve(&ret, ret.len + request))
            return (errno = NBT_EMEM), buffer_free(&ret), BUFFER_INIT;

        bytes_read = fread(ret.data + ret.len, 1, request, fp);
        ret.len += bytes_read;

        if(ferror(fp))
            return (errno = NBT_EIO), buffer_free(&ret), BUFFER_INIT;
        if(bytes_read < request && !feof(fp))
            return (errno = NBT_EIO), buffer_free(&ret), BUFFER_INIT;

    } while(!feof(fp));

    return ret;
}

static nbt_status write_file(FILE* fp, const void* data, size_t len)
{
    const char* cdata = data;
    size_t bytes_left = len;

    size_t bytes_written;

    do {
        bytes_written = fwrite(cdata, 1, bytes_left, fp);
        if(ferror(fp)) return NBT_EIO;
        if(bytes_written == 0) return NBT_EIO;

        bytes_left -= bytes_written;
        cdata      += bytes_written;

    } while(bytes_left > 0);

    return NBT_OK;
}

/*
 * Reads in uncompressed data and returns a buffer with the $(strat)-compressed
 * data within. Returns a NULL buffer on failure, and sets errno appropriately.
 */
static struct buffer __compress(const void* mem,
                                size_t len,
                                nbt_compression_strategy strat, int level)
{
    struct buffer ret = BUFFER_INIT;

    errno = NBT_OK;

    if((mem == NULL && len != 0) || len > UINT_MAX)
        return (errno = NBT_ERR), BUFFER_INIT;

    struct codec_slot* c = codec_take();
    if(!c) return BUFFER_INIT;
    unsigned k = strat == STRAT_GZIP;
    z_stream* stream = &c->encoder[k];
    if(c->enc_live[k] && c->level[k] != level) {
        deflateEnd(stream); c->enc_live[k] = false;
    }
    /* The save codec holds ONE deflate state: a level.dat (gzip) save after a
     * chunk (zlib) save ends the other wrapper's state and inits its own in
     * the same reserve bytes (zlib's memory depends on neither wrapper nor
     * level; first-fit puts the same five blocks back where they were). A
     * fresh init and a reset produce identical bytes. */
    if(c == &s_save_codec && c->enc_live[!k]) {
        deflateEnd(&c->encoder[!k]); c->enc_live[!k] = false;
    }
    int status;
    if(c->enc_live[k]) status = deflateReset(stream);
    else {
        *stream = (z_stream){.zalloc = codec_alloc, .zfree = codec_free, .opaque = c};
        status = deflateInit2(stream, level, Z_DEFLATED, k ? 31 : 15, 8, Z_DEFAULT_STRATEGY);
        c->enc_live[k] = status == Z_OK;
        c->level[k] = level;
    }
    if(status != Z_OK) {
        HW_MEM2_REFUSAL();
        fprintf(stderr, "[nbt] strict deflate initialization/reset failed (%d)\n", status);
        errno = NBT_EMEM; codec_release(c); return BUFFER_INIT;
    }
    stream->next_in = (void*)mem; stream->avail_in = (uInt)len;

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
    if(strat == STRAT_GZIP) {
        memset(&c->gzip_header, 0, sizeof(c->gzip_header));
        c->gzip_header.os = 0;
        if(deflateSetHeader(stream, &c->gzip_header) != Z_OK)
        {
            errno = NBT_EZ;
            codec_release(c);
            return BUFFER_INIT;
        }
    }

    assert(stream->avail_in == len); /* I'm not sure if zlib will clobber this */

    size_t bound = deflateBound(stream, (uLong)len);
    ret = buffer_pool_acquire(bound + CHUNK_SIZE);
    for(;;) {
        if(!ret.data || buffer_reserve(&ret, ret.len + CHUNK_SIZE))
        {
            errno = NBT_EMEM;
            goto compression_error;
        }

        stream->next_out  = ret.data + ret.len;
        stream->avail_out = CHUNK_SIZE;

        int zlib_ret = deflate(stream, Z_FINISH);
        if(c == &s_save_codec && s_test_save_deflate_failures) {
            s_test_save_deflate_failures--;
            zlib_ret = Z_STREAM_ERROR; /* the seam: a failed deflate call */
        }
        size_t produced = CHUNK_SIZE - stream->avail_out;
        ret.len += CHUNK_SIZE - stream->avail_out;

        if(zlib_ret == Z_STREAM_END)
            break;
        if(zlib_ret != Z_OK || produced == 0)
            goto compression_error;
    }

    codec_release(c);
    /* A save's output already sits in its reserve: trim it to the exact
     * record in place (same bytes, no copy). The region writer copies it out
     * before anything that outlives the save can hold it. */
    if(nbt_save_reserve_owns(ret.data)) {
        buffer_trim_exact(&ret);
        return ret;
    }
    /* Working slabs must not escape into queued IO or retiring records. */
    struct buffer owned = buffer_clone_exact(&ret);
    buffer_free(&ret);
    if(!owned.data) errno = NBT_EMEM;
    return owned;

compression_error:
    if(errno == NBT_OK)
        errno = NBT_EZ;

    codec_release(c);
    buffer_free(&ret);
    return BUFFER_INIT;
}

/*
 * Reads in zlib-compressed data, and returns a buffer with the decompressed
 * data within. Returns a NULL buffer on failure, and sets errno appropriately.
 */
static struct buffer __decompress(const void* mem, size_t len)
{
    struct buffer ret = BUFFER_INIT;

    errno = NBT_OK;

    if(mem == NULL || len == 0) return (errno = NBT_ERR), BUFFER_INIT;
    if(len > NBT_MAX_COMPRESSED_BYTES || len > UINT_MAX)
        return (errno = NBT_EREFUSED), BUFFER_INIT;

    struct codec_slot* c = codec_take();
    if(!c) return BUFFER_INIT;
    z_stream* stream = &c->decoder;
    int init_status;
    if(c->dec_live) init_status = inflateReset(stream);
    else {
        *stream = (z_stream){.zalloc = codec_alloc, .zfree = codec_free, .opaque = c};
        init_status = inflateInit2(stream, 15 + 32);
        c->dec_live = init_status == Z_OK;
    }
    if(init_status != Z_OK) {
        HW_MEM2_REFUSAL();
        fprintf(stderr, "[nbt] strict inflate initialization/reset failed (%d)\n", init_status);
        errno = NBT_EMEM; codec_release(c); return BUFFER_INIT;
    }
    stream->next_in = (void*)mem; stream->avail_in = (uInt)len;
    ret = buffer_pool_acquire(96u * 1024u);
    if(!ret.data) { errno = NBT_EMEM; codec_release(c); return BUFFER_INIT; }

    for(;;) {
        if(ret.len >= NBT_MAX_DECOMPRESSED_BYTES)
        {
            errno = NBT_EREFUSED;
            goto decompression_error;
        }

        size_t request = CHUNK_SIZE;
        if(request > NBT_MAX_DECOMPRESSED_BYTES - ret.len)
            request = NBT_MAX_DECOMPRESSED_BYTES - ret.len;

        if(buffer_reserve(&ret, ret.len + request))
        {
            errno = NBT_EMEM;
            goto decompression_error;
        }

        stream->avail_out = (uInt)request;
        stream->next_out  = (unsigned char*)ret.data + ret.len;

        int zlib_ret = inflate(stream, Z_NO_FLUSH);
        size_t produced = request - stream->avail_out;
        ret.len += produced;

        switch(zlib_ret)
        {
        case Z_MEM_ERROR:
            errno = NBT_EMEM;
            goto decompression_error;

        case Z_DATA_ERROR: case Z_NEED_DICT:
            goto decompression_error;

        case Z_STREAM_END:
            codec_release(c);
            return ret;

        case Z_OK:
            if(produced == 0 && stream->avail_in == 0)
                goto decompression_error;
            break;

        case Z_BUF_ERROR: /* Incomplete compressed content at physical EOF. */
            goto decompression_error;

        default: /* API/internal failures are not evidence about file content. */
            errno = NBT_EIO;
            goto decompression_error;
        }
    }

decompression_error:
    if(errno == NBT_OK)
        errno = NBT_EZ;

    codec_release(c);

    buffer_free(&ret);
    return BUFFER_INIT;
}

/*
 * No incremental parsing goes on. We just dump the whole compressed file into
 * memory then pass the job off to nbt_parse_chunk.
 */
nbt_node* nbt_parse_file(FILE* fp)
{
    errno = NBT_OK;

    struct buffer compressed = read_file(fp);

    if(compressed.data == NULL)
        return NULL;

    nbt_node* ret = nbt_parse_compressed_retained(compressed.data, compressed.len);

    buffer_free(&compressed);
    return ret;
}

nbt_node* nbt_parse_path(const char* filename)
{
    FILE* fp = fopen(filename, "rb");

    if(fp == NULL)
    {
        errno = errno == ENOENT ? NBT_ENOENT : NBT_EIO;
        return NULL;
    }

    nbt_node* r = nbt_parse_file(fp);
    int status = errno;
    if(fclose(fp)) {
        nbt_free(r);
        r = NULL;
        status = NBT_EIO;
    }
    errno = status;
    return r;
}

static nbt_node* parse_compressed(const void* chunk_start, size_t length, bool retain_root)
{
    struct buffer decompressed = __decompress(chunk_start, length);

    if(decompressed.data == NULL)
        return NULL;

    nbt_node* ret = retain_root
        ? nbt_parse_retained(decompressed.data, decompressed.len)
        : nbt_parse(decompressed.data, decompressed.len);

    buffer_free(&decompressed);
    return ret;
}

nbt_node* nbt_parse_compressed_borrowed(const void* chunk_start, size_t length,
                                      struct buffer* image)
{
    assert(image && !image->data && !image->storage);
    struct buffer decompressed = __decompress(chunk_start, length);
    if(!decompressed.data) return NULL;
    nbt_node* ret = nbt_parse_borrowed(decompressed.data, decompressed.len);
    if(ret) *image = decompressed;
    else {
        int status = errno;
        buffer_free(&decompressed);
        errno = status;
    }
    return ret;
}

nbt_node* nbt_parse_compressed(const void* chunk_start, size_t length)
{
    return parse_compressed(chunk_start, length, false);
}

nbt_node* nbt_parse_compressed_retained(const void* chunk_start, size_t length)
{
    return parse_compressed(chunk_start, length, true);
}

/*
 * Once again, all we're doing is handing the actual compression off to
 * nbt_dump_compressed, then dumping it into the file.
 */
nbt_status nbt_dump_file(const nbt_node* tree, FILE* fp, nbt_compression_strategy strat)
{
    struct buffer compressed = nbt_dump_compressed(tree, strat);

    if(compressed.data == NULL)
        return (nbt_status)errno;

    nbt_status ret = write_file(fp, compressed.data, compressed.len);

    buffer_free(&compressed);
    return ret;
}

struct buffer nbt_dump_compressed_hint(const nbt_node* tree,
                                       nbt_compression_strategy strat,
                                       size_t size_hint)
{
    struct buffer uncompressed = nbt_dump_binary_pooled(tree, size_hint);

    if(uncompressed.data == NULL)
        return BUFFER_INIT;

    struct buffer compressed = __compress(uncompressed.data, uncompressed.len, strat, Z_DEFAULT_COMPRESSION);

    buffer_free(&uncompressed);
    return compressed;
}

struct buffer nbt_compress_binary(const void* bytes, size_t length,
                                  nbt_compression_strategy strat)
{
    return __compress(bytes, length, strat, Z_DEFAULT_COMPRESSION);
}

struct buffer nbt_dump_compressed(const nbt_node* tree, nbt_compression_strategy strat)
{
    return nbt_dump_compressed_hint(tree, strat, 0);
}

struct buffer nbt_compress_binary_level(const void* bytes, size_t length,
    nbt_compression_strategy strat, int level)
{
    return __compress(bytes, length, strat, level);
}

/* SAVE-ON-CARVE-EMPTY: take the save reserve and place the save codec in it
 * (deflate at the default level 6, the inflate window included), so its state
 * sits at the bottom of the reserve for the reserve's whole life and a save
 * never asks the carve for codec memory. Another configured level re-inits
 * in place on the first save (zlib's memory does not depend on the level). */
bool nbt_save_reserve_open(size_t bytes)
{
    struct nbt_save_reserve_stats st;
    nbt_save_reserve_stats(&st);
    if(st.size) return true;
    if(!nbt_save_reserve_area_take(bytes)) return false;
    struct codec_slot* c = &s_save_codec;
    memset(c, 0, sizeof *c);
    z_stream* e = &c->encoder[0];
    *e = (z_stream){.zalloc = codec_alloc, .zfree = codec_free, .opaque = c};
    bool ok = deflateInit2(e, 6, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY) == Z_OK;
    c->enc_live[0] = ok;
    c->level[0] = 6;
    /* A one-byte zlib stream, decoded once, makes inflate allocate its 32 KiB
     * window now (inflate allocates it lazily on its first output). The
     * 4-byte Adler trailer goes in a second call: inflate only creates the
     * window when a call returns with output it has not yet checked, which a
     * whole stream in one call never does. */
    unsigned char probe[64], out[4];
    size_t probe_n = 0;
    if(ok) {
        static const unsigned char one = 0;
        e->next_in = (unsigned char*)&one; e->avail_in = 1;
        e->next_out = probe; e->avail_out = sizeof probe;
        ok = deflate(e, Z_FINISH) == Z_STREAM_END;
        probe_n = sizeof probe - e->avail_out;
        ok = ok && deflateReset(e) == Z_OK;
    }
    if(ok) {
        z_stream* d = &c->decoder;
        *d = (z_stream){.zalloc = codec_alloc, .zfree = codec_free, .opaque = c};
        ok = inflateInit2(d, 15 + 32) == Z_OK;
        c->dec_live = ok;
        if(ok) {
            d->next_in = probe; d->avail_in = (uInt)(probe_n - 4);
            d->next_out = out; d->avail_out = sizeof out;
            ok = probe_n > 4 && inflate(d, Z_NO_FLUSH) == Z_OK;
            d->avail_in = 4;
            ok = ok && inflate(d, Z_NO_FLUSH) == Z_STREAM_END
                && inflateReset(d) == Z_OK;
        }
    }
    if(!ok) {
        fprintf(stderr, "[nbt] save codec does not fit the %zu-byte save reserve\n", bytes);
        nbt_save_reserve_close();
        return false;
    }
    nbt_save_reserve_stats_reset_peak();
    return true;
}

void nbt_save_reserve_close(void)
{
    struct nbt_save_reserve_stats st;
    nbt_save_reserve_stats(&st);
    if(!st.size) return;
    struct codec_slot* c = &s_save_codec;
    assert(!c->busy && "the save reserve is closed while a save holds its codec");
    for(unsigned k = 0; k < 2; k++)
        if(c->enc_live[k]) (void)deflateEnd(&c->encoder[k]);
    if(c->dec_live) (void)inflateEnd(&c->decoder);
    memset(c, 0, sizeof *c);
    nbt_save_reserve_area_release();
}
