/*
* -----------------------------------------------------------------------------
* "THE BEER-WARE LICENSE" (Revision 42):
* Lukas Niederbremer <webmaster@flippeh.de> and Clark Gaebel <cg.wowus.cg@gmail.com>
* wrote this file. As long as you retain this notice you can do whatever you
* want with this stuff. If we meet some day, and you think this stuff is worth
* it, you can buy us a beer in return.
* -----------------------------------------------------------------------------
*/
#include "buffer.h"
#include "nbt_pool.h"

#include <assert.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

#if defined(PLATFORM_WII)
#include <ogc/lwp.h>
static uintptr_t rsv_self(void) { return (uintptr_t)LWP_GetSelf() + 1u; }
#elif defined(_WIN32)
__declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(void);
static uintptr_t rsv_self(void) { return (uintptr_t)GetCurrentThreadId() + 1u; }
#else
#include <pthread.h>
static uintptr_t rsv_self(void) { return (uintptr_t)pthread_self() | 1u; }
#endif

#define BUFFER_POOL_SLOTS 8u
#define BUFFER_POOL_KEEP (256u * 1024u)
#define BUFFER_POOL_LIMIT (8u * 1024u * 1024u)
static struct {
    unsigned busy;
    unsigned char* data;
    size_t cap;
} pool[BUFFER_POOL_SLOTS];

/* ---- SAVE-ON-CARVE-EMPTY: the save-owned reserve ------------------------
 * One contiguous block from the strict pool allocator (the carve on Wii),
 * managed first-fit by a small address-sorted table of live blocks. A save
 * makes a handful of allocations (dump, deflate output, record, read-back
 * image), so RSV_LIVE_MAX bounds the table, not the bytes. Buffers grow and
 * shrink in place when the neighbouring space is free, which keeps the
 * per-save peak at the bytes actually live (no realloc double). Only the
 * scope owner allocates; frees route by address (nbt_scoped_free). */
#define RSV_LIVE_MAX 32u
#define RSV_ALIGN 32u
static struct {
    unsigned char* base;
    size_t size, used, fixed, peak, scope_mark;
    unsigned n;
    struct { size_t off, len; } live[RSV_LIVE_MAX];
    unsigned scope_busy;
    uintptr_t scope_thread;
    uint32_t scopes, fallbacks, leaks;
} s_rsv;
/* The reserve's address range, published for nbt_save_reserve_owns on any
 * thread (written only at open/close, when no save can be running). */
static uintptr_t s_rsv_lo, s_rsv_len;
/* Stats for readers on other threads (the heartbeat): the scope owner
 * publishes a copy at the end of every save and at open/close, as one unit
 * under a sequence counter (odd while writing). Every field is an atomic
 * word, so a reader never races a plain store; a reader that sees the
 * counter move retries, so it never returns a torn mix of two saves. */
static struct {
    uint32_t seq;
    size_t size, used, fixed, peak;
    uint32_t scopes, fallbacks, leaks;
} s_rsv_pub;
static void rsv_publish(void) {
    uint32_t seq = __atomic_load_n(&s_rsv_pub.seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_pub.seq, seq + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&s_rsv_pub.size, s_rsv.base ? s_rsv.size : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_pub.used, s_rsv.used, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_pub.fixed, s_rsv.fixed, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_pub.peak, s_rsv.peak, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_pub.scopes, s_rsv.scopes, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_pub.fallbacks, s_rsv.fallbacks, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_pub.leaks, s_rsv.leaks, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_pub.seq, seq + 2, __ATOMIC_RELEASE);
}

static size_t rsv_round(size_t n) {
    return n ? (n + RSV_ALIGN - 1) & ~(size_t)(RSV_ALIGN - 1) : RSV_ALIGN;
}
static void rsv_note_peak(void) {
    size_t above = s_rsv.used > s_rsv.fixed ? s_rsv.used - s_rsv.fixed : 0;
    if(above > s_rsv.peak) s_rsv.peak = above;
}
void* nbt_save_reserve_alloc(size_t n) {
    if(!s_rsv.base || n > s_rsv.size || s_rsv.n >= RSV_LIVE_MAX) return NULL;
    n = rsv_round(n);
    size_t at = 0;
    unsigned i = 0;
    for(; i < s_rsv.n; i++) {
        if(s_rsv.live[i].off - at >= n) break;
        at = s_rsv.live[i].off + s_rsv.live[i].len;
    }
    if(i == s_rsv.n && s_rsv.size - at < n) return NULL;
    memmove(&s_rsv.live[i + 1], &s_rsv.live[i], (s_rsv.n - i) * sizeof s_rsv.live[0]);
    s_rsv.live[i].off = at;
    s_rsv.live[i].len = n;
    s_rsv.n++;
    s_rsv.used += n;
    rsv_note_peak();
    return s_rsv.base + at;
}
bool nbt_save_reserve_owns(const void* p) {
    /* Integer addresses (as the scratch allocator compares them): unrelated
     * pointers, NULL included, are never ordered against the block. */
    const uintptr_t lo = __atomic_load_n(&s_rsv_lo, __ATOMIC_ACQUIRE);
    const uintptr_t len = __atomic_load_n(&s_rsv_len, __ATOMIC_RELAXED);
    return lo && (uintptr_t)p - lo < len;
}
static unsigned rsv_index(const void* p) {
    size_t off = (size_t)((const unsigned char*)p - s_rsv.base);
    unsigned lo = 0, hi = s_rsv.n;
    while(lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if(s_rsv.live[mid].off < off) lo = mid + 1;
        else hi = mid;
    }
    assert(lo < s_rsv.n && s_rsv.live[lo].off == off
           && "free of a reserve address that is not a live block");
    return lo;
}
static void rsv_free(void* p) {
    unsigned i = rsv_index(p);
    s_rsv.used -= s_rsv.live[i].len;
    s_rsv.n--;
    memmove(&s_rsv.live[i], &s_rsv.live[i + 1], (s_rsv.n - i) * sizeof s_rsv.live[0]);
}
/* Grow or shrink a live block where it stands. */
static bool rsv_resize(void* p, size_t n) {
    unsigned i = rsv_index(p);
    n = rsv_round(n);
    size_t end = i + 1 < s_rsv.n ? s_rsv.live[i + 1].off : s_rsv.size;
    if(end - s_rsv.live[i].off < n) return false;
    s_rsv.used = s_rsv.used - s_rsv.live[i].len + n;
    s_rsv.live[i].len = n;
    rsv_note_peak();
    return true;
}
bool nbt_save_reserve_area_take(size_t bytes) {
    if(s_rsv.base) return true;
    unsigned char* p = nbt_pool_alloc(bytes);
    if(!p) {
        HW_MEM2_REFUSAL();
        fprintf(stderr, "[nbt] save reserve refused (%zu bytes): saving needs it, "
                        "the world will not open\n", bytes);
        return false;
    }
    s_rsv.base = p;
    s_rsv.size = bytes;
    s_rsv.used = s_rsv.fixed = s_rsv.peak = 0;
    s_rsv.n = 0;
    __atomic_store_n(&s_rsv_len, (uintptr_t)bytes, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv_lo, (uintptr_t)p, __ATOMIC_RELEASE);
    rsv_publish();
    return true;
}
void nbt_save_reserve_area_release(void) {
    if(!s_rsv.base) return;
    assert(!s_rsv.scope_busy && s_rsv.n == 0
           && "the save reserve is released with a save open or a block live");
    __atomic_store_n(&s_rsv_lo, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_rsv_len, 0, __ATOMIC_RELAXED);
    nbt_pool_free(s_rsv.base, s_rsv.size);
    s_rsv.base = NULL;
    s_rsv.size = s_rsv.used = s_rsv.fixed = s_rsv.peak = 0;
    rsv_publish();
}
/* The save codec's state: resident for the reserve's life, so it is counted
 * as `fixed` and never as a save's own bytes (zlib may allocate the inflate
 * window on the first decode rather than at open). */
void* nbt_save_reserve_alloc_fixed(size_t n) {
    const size_t peak = s_rsv.peak;
    void* p = nbt_save_reserve_alloc(n);
    s_rsv.peak = peak; /* never a save's own bytes */
    if(p) {
        size_t len = rsv_round(n);
        s_rsv.fixed += len;
        s_rsv.scope_mark += nbt_save_scope_active() ? len : 0;
    }
    return p;
}
void nbt_save_reserve_free_fixed(void* p) {
    size_t len = s_rsv.live[rsv_index(p)].len;
    rsv_free(p);
    s_rsv.fixed -= len;
    s_rsv.scope_mark -= nbt_save_scope_active() ? len : 0;
}
void nbt_save_reserve_stats_live(struct nbt_save_reserve_stats* out) {
    *out = (struct nbt_save_reserve_stats){
        .size = s_rsv.base ? s_rsv.size : 0, .used = s_rsv.used,
        .fixed = s_rsv.fixed, .scope_peak = s_rsv.peak,
        .scopes = s_rsv.scopes, .fallbacks = s_rsv.fallbacks,
        .leaks = s_rsv.leaks};
}
bool nbt_save_reserve_stats(struct nbt_save_reserve_stats* out) {
    for(unsigned tries = 0; tries < 64; tries++) {
        const uint32_t seq = __atomic_load_n(&s_rsv_pub.seq, __ATOMIC_ACQUIRE);
        if(seq & 1u) continue;
        struct nbt_save_reserve_stats v = {
            .size = __atomic_load_n(&s_rsv_pub.size, __ATOMIC_RELAXED),
            .used = __atomic_load_n(&s_rsv_pub.used, __ATOMIC_RELAXED),
            .fixed = __atomic_load_n(&s_rsv_pub.fixed, __ATOMIC_RELAXED),
            .scope_peak = __atomic_load_n(&s_rsv_pub.peak, __ATOMIC_RELAXED),
            .scopes = __atomic_load_n(&s_rsv_pub.scopes, __ATOMIC_RELAXED),
            .fallbacks = __atomic_load_n(&s_rsv_pub.fallbacks, __ATOMIC_RELAXED),
            .leaks = __atomic_load_n(&s_rsv_pub.leaks, __ATOMIC_RELAXED)};
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if(__atomic_load_n(&s_rsv_pub.seq, __ATOMIC_RELAXED) == seq) {
            *out = v;
            return true;
        }
    }
    *out = (struct nbt_save_reserve_stats){0};
    return false; /* the owner kept publishing; the caller reports nothing */
}
/* TEST SEAM: hold the publication counter odd (a publication that never
 * ends), so every reader exhausts its retry bound; release restores it. */
void nbt_save_reserve_test_hold_publication(bool hold) {
    uint32_t seq = __atomic_load_n(&s_rsv_pub.seq, __ATOMIC_RELAXED);
    if(hold != ((seq & 1u) != 0))
        __atomic_store_n(&s_rsv_pub.seq, seq + 1, __ATOMIC_RELEASE);
}
void nbt_save_reserve_stats_reset_peak(void) {
    s_rsv.peak = 0;
    rsv_publish();
}

bool nbt_save_scope_active(void) {
    return __atomic_load_n(&s_rsv.scope_busy, __ATOMIC_ACQUIRE)
        && __atomic_load_n(&s_rsv.scope_thread, __ATOMIC_RELAXED) == rsv_self();
}
/* A same-thread nested save (none exists in production) cannot take the
 * scope again; it runs inside the outer save's scope and uses the reserve. */
bool nbt_save_scope_begin(void) {
    unsigned expected = 0;
    if(!s_rsv.base || !__atomic_compare_exchange_n(&s_rsv.scope_busy, &expected,
            1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return false;
    __atomic_store_n(&s_rsv.scope_thread, rsv_self(), __ATOMIC_RELAXED);
    s_rsv.scope_mark = s_rsv.used;
    s_rsv.scopes++;
    return true;
}
void nbt_save_scope_end(void) {
    assert(nbt_save_scope_active());
    if(s_rsv.used != s_rsv.scope_mark) { /* scope_mark follows codec growth */
        s_rsv.leaks++;
        fprintf(stderr, "[nbt] save reserve: a save left %zu bytes live;"
                        " live blocks:", s_rsv.used - s_rsv.scope_mark);
        for(unsigned i = 0; i < s_rsv.n; i++)
            fprintf(stderr, " %zu@%zu", s_rsv.live[i].len, s_rsv.live[i].off);
        fputc('\n', stderr);
    }
    rsv_publish();
    __atomic_store_n(&s_rsv.scope_thread, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_rsv.scope_busy, 0, __ATOMIC_RELEASE);
}
void* nbt_scoped_alloc(size_t n) {
    if(nbt_save_scope_active()) {
        void* p = nbt_save_reserve_alloc(n);
        if(p) return p;
        s_rsv.fallbacks++; /* larger than any measured save: the carve path */
    }
    return nbt_pool_alloc(n);
}
void nbt_scoped_free(void* p, size_t n) {
    if(!p) return;
    if(nbt_save_reserve_owns(p)) rsv_free(p);
    else nbt_pool_free(p, n);
}
int buffer_unreserve(struct buffer* b) {
    if(!b->data || !nbt_save_reserve_owns(b->data)) return 0;
    size_t cap = b->len ? b->len : 1;
    unsigned char* p = nbt_pool_alloc(cap);
    if(!p) {
        HW_MEM2_REFUSAL();
        fprintf(stderr, "[nbt] record copy out of the save reserve refused (%zu bytes)\n", cap);
        return 1;
    }
    if(b->len) memcpy(p, b->data, b->len);
    rsv_free(b->data);
    *b = (struct buffer){p, b->len, cap, BUFFER_POOL_SLOTS + 1};
    return 0;
}
void buffer_trim_exact(struct buffer* b) {
    if(!b->data || !nbt_save_reserve_owns(b->data)) return;
    size_t cap = b->len ? b->len : 1;
    bool ok = rsv_resize(b->data, cap);
    assert(ok); /* shrinking always fits where it stands */
    (void)ok;
    b->cap = cap;
    b->storage = BUFFER_POOL_SLOTS + 1;
}

struct buffer buffer_pool_acquire(size_t capacity)
{
    if(nbt_save_scope_active()) {
        /* A save never borrows (or fills) a shared retained slot: its buffer
         * is exact-owned and returns to the reserve when freed. */
        struct buffer b = {NULL, 0, 0, BUFFER_POOL_SLOTS + 1};
        if(!buffer_reserve(&b, capacity ? capacity : 1024)) return b;
        return BUFFER_INIT;
    }
    for(unsigned i = 0; i < BUFFER_POOL_SLOTS; i++) {
        unsigned expected = 0;
        if(!__atomic_compare_exchange_n(&pool[i].busy, &expected, 1, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) continue;
        struct buffer b = {pool[i].data, 0, pool[i].cap, i + 1};
        if(!buffer_reserve(&b, capacity ? capacity : 1024)) return b;
        return BUFFER_INIT;
    }
    HW_MEM2_REFUSAL();
    fprintf(stderr, "[nbt] buffer pool exhausted (8 leases); operation refused\n");
    return BUFFER_INIT;
}

struct buffer buffer_clone_exact(const struct buffer* source)
{
    size_t cap = source->len ? source->len : 1;
    if(cap > BUFFER_POOL_LIMIT) {
        HW_MEM2_REFUSAL();
        fprintf(stderr, "[nbt] exact buffer bound refused (%zu bytes, limit %u)\n", cap, BUFFER_POOL_LIMIT);
        return BUFFER_INIT;
    }
    unsigned char* p = nbt_scoped_alloc(cap);
    if(!p) {
        HW_MEM2_REFUSAL();
        fprintf(stderr, "[nbt] strict owned buffer refused (%zu bytes); no heap fallback\n", cap);
        return BUFFER_INIT;
    }
    if(source->len) memcpy(p, source->data, source->len);
    return (struct buffer){p, source->len, cap, BUFFER_POOL_SLOTS + 1};
}

#ifdef __GNUC__
#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(  (x), 0)
#else
#define likely(x)   (x)
#define unlikely(x) (x)
#endif

/* Allocates the buffer's single backing store directly at `cap`, skipping
 * the default-then-grow path. Shares lazy_init's degrade-on-OOM shape: on
 * failure b->data stays NULL (b->cap/len still get written, exactly as the
 * pre-existing lazy_init behaviour already did) so a later buffer_append's
 * "if(data==NULL) lazy_init(b)" check still fires and retries at the
 * default size, same as today. */
static int buffer_init_capacity(struct buffer* b, size_t cap)
{
    assert(b->data == NULL);

    *b = (struct buffer) {
        .data = malloc(cap),
        .len  = 0,
        .cap  = cap
    };

    if(unlikely(b->data == NULL))
        return 1;

    return 0;
}

static int lazy_init(struct buffer* b)
{
    return buffer_init_capacity(b, 1024);
}

/* T1 (2026-09-01 chunk-save pre-size fix): lets a caller that already knows
 * roughly how large the buffer will grow (e.g. nbt_dump_binary_hint for a
 * full chunk's ~82KB of fixed-size byte arrays) skip lazy_init's 1KB
 * default-and-double path -- ~18 realloc+copy cycles to reach ~82KB with a
 * ~192KB MEM1 transient peak across the doublings. Only meaningful on a
 * FRESH (BUFFER_INIT) buffer, matching buffer_reserve's own "grow, don't
 * shrink" contract -- callers that resize an in-use buffer keep using
 * buffer_reserve. `initial_cap == 0` degrades to the exact prior default
 * (lazy_init), so this changes nothing for any existing caller that never
 * asks for a hint. */
int buffer_reserve_exact(struct buffer* b, size_t initial_cap)
{
    assert(b);
    assert(b->data == NULL);

    if(unlikely(initial_cap == 0))
        return lazy_init(b);

    return buffer_init_capacity(b, initial_cap);
}

void buffer_free(struct buffer* b)
{
    assert(b);

    if(b->storage == BUFFER_POOL_SLOTS + 1) {
        nbt_scoped_free(b->data, b->cap);
    } else if(b->storage) {
        unsigned i = b->storage - 1;
        if(b->cap > BUFFER_POOL_KEEP) {
            nbt_pool_free(b->data, b->cap);
            pool[i].data = NULL;
            pool[i].cap = 0;
        } else {
            pool[i].data = b->data;
            pool[i].cap = b->cap;
        }
        __atomic_store_n(&pool[i].busy, 0, __ATOMIC_RELEASE);
    } else free(b->data);

    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->storage = 0;
}

int buffer_reserve(struct buffer* b, size_t reserved_amount)
{
    assert(b);

    if(b->storage) {
        if(b->data && b->cap >= reserved_amount) return 0;
        /* Fixed 16 KiB steps, no doubling transient. */
        if(reserved_amount > BUFFER_POOL_LIMIT) goto pool_failure;
        size_t cap = (reserved_amount + 16383u) & ~(size_t)16383u;
        if(!cap) cap = 16384;
        /* Exact-owned buffers follow the save scope and grow in place inside
         * the reserve; a shared retained slot only ever holds carve memory. */
        const bool owned = b->storage == BUFFER_POOL_SLOTS + 1;
        if(owned && b->data && nbt_save_reserve_owns(b->data)
           && rsv_resize(b->data, cap)) {
            b->cap = cap;
            return 0;
        }
        unsigned char* p = owned ? nbt_scoped_alloc(cap) : nbt_pool_alloc(cap);
        if(!p) goto pool_failure;
        if(b->len) memcpy(p, b->data, b->len);
        if(owned) nbt_scoped_free(b->data, b->cap);
        else nbt_pool_free(b->data, b->cap);
        b->data = p; b->cap = cap;
        return 0;
pool_failure:
        HW_MEM2_REFUSAL();
        fprintf(stderr, "[nbt] strict buffer allocation refused (%zu bytes, limit %u)\n",
                reserved_amount, BUFFER_POOL_LIMIT);
        buffer_free(b);
        return 1;
    }

    if(unlikely(b->data == NULL) &&
       unlikely(lazy_init(b)))
        return 1;

    if(likely(b->cap >= reserved_amount))
        return 0;

    while(b->cap < reserved_amount)
        b->cap *= 2;

    unsigned char* temp = realloc(b->data, b->cap);

    if(unlikely(temp == NULL))
        return buffer_free(b), 1;

    b->data = temp;

    return 0;
}

int buffer_append(struct buffer* b, const void* data, size_t n)
{
    assert(b);

    if(unlikely(b->data == NULL) &&
       unlikely(lazy_init(b)))
        return 1;

    if(unlikely(buffer_reserve(b, b->len + n)))
        return 1;

    memcpy(b->data + b->len, data, n);
    b->len += n;

    return 0;
}
