/*
 * -----------------------------------------------------------------------------
 * "THE BEER-WARE LICENSE" (Revision 42):
 * Lukas Niederbremer <webmaster@flippeh.de> and Clark Gaebel <cg.wowus.cg@gmail.com>
 * wrote this file. As long as you retain this notice you can do whatever you
 * want with this stuff. If we meet some day, and you think this stuff is worth
 * it, you can buy us a beer in return.
 * -----------------------------------------------------------------------------
 */
#ifndef NBT_BUFFER_H
#define NBT_BUFFER_H

#include <stddef.h>

/*
 * A buffer is 'unlimited' storage for raw data. As long as buffer_append is
 * used to add data, it will automatically resize to make room. To read the
 * data, just access `data' directly.
 */
struct buffer {
    unsigned char* data; /* You can access the buffer's raw bytes through this pointer */
    size_t len;          /* Only accesses in the interval [data, data + len) are defined */
    size_t cap;          /* Internal use. The allocated size of the buffer. */
    unsigned storage;    /* 0 = libc; otherwise an exclusive reusable slab. */
};

/*
 * Initialize a buffer with this macro.
 *
 * Usage:
 *   struct buffer b = BUFFER_INIT;
 * OR
 *   struct buffer b;
 *   b = BUFFER_INIT;
 */
#define BUFFER_INIT (struct buffer) { NULL, 0, 0, 0 }

/* Eight exclusive leases, 256 KiB retained each; larger buffers (up to the
 * existing 8 MiB decode bound) are strict MEM2 and released immediately.
 * Exhaustion is reported, never silently retried on the general heap. */
struct buffer buffer_pool_acquire(size_t capacity);
/* Exact owned MEM2 copy for deferred IO/retirement; never retains a lease. */
struct buffer buffer_clone_exact(const struct buffer* source);

/*
 * Frees all memory associated with the buffer. The same buffer may be freed
 * multiple times without consequence.
 */
void buffer_free(struct buffer* b);

/*
 * Ensures there's enough room in the buffer for at least `reserved_amount'
 * bytes. Returns non-zero on failure. If such a failure occurs, the buffer
 * is deallocated and set to one which can be passed to buffer_free. Any other
 * usage is undefined.
 */
int buffer_reserve(struct buffer* b, size_t reserved_amount);

/*
 * Pre-sizes a FRESH (BUFFER_INIT) buffer's single backing allocation to
 * `initial_cap` bytes in one shot, instead of letting the first buffer_append
 * lazily start it at the small default and double its way up. `initial_cap`
 * of 0 is the exact prior default-init behaviour. Only valid on a buffer
 * whose `data` is still NULL -- use buffer_reserve to grow an in-use buffer.
 * Returns non-zero on failure (out of memory); the buffer is left usable
 * either way (a failed hint just falls back to the default-size path on the
 * next append, same recovery buffer_reserve already relies on).
 */
int buffer_reserve_exact(struct buffer* b, size_t initial_cap);

/*
 * Copies `n' bytes from `data' into the buffer. Returns non-zero if an
 * out-of-memory failure occured. If such a failure occurs, further usage of the
 * buffer results in undefined behavior.
 */
int buffer_append(struct buffer* b, const void* data, size_t n);

/*
 * SAVE-ON-CARVE-EMPTY: the save-owned reserve. One contiguous strict-MEM2
 * block, taken once before the world (and its display lists) exists, that
 * nothing but a save ever allocates from: a chunk save (region_archive) and
 * the level.dat / map save (level_archive, map_data_archive). Inside a save
 * scope -- one thread, one save at a time -- every pool buffer, retained NBT
 * image and the dedicated save codec's state come from it, so a full or
 * fragmented carve cannot fail a save. Nothing a save allocates outlives its
 * scope: what must outlive it (a retained chunk record, the level.dat
 * snapshot) is copied out to an exact strict-MEM2 block before the scope
 * ends; a deferred-I/O write copies the record (to MEM1) instead of taking it.
 * nbt_save_reserve_open/close (nbt.h) take and release it.
 */
#include <stdbool.h>
#include <stdint.h>
struct nbt_save_reserve_stats {
    size_t size;       /* bytes held; 0 = no reserve */
    size_t used;       /* live bytes now: fixed + any open save */
    size_t fixed;      /* the resident save codec state, taken at open */
    size_t scope_peak; /* largest per-save peak above `fixed` since reset */
    uint32_t scopes;   /* saves that ran inside the reserve */
    uint32_t fallbacks;/* in-scope requests the reserve could not hold (carve tried) */
    uint32_t leaks;    /* saves that ended with bytes still live (a bug) */
};
/* Any thread (the heartbeat): the copy the scope owner last published (end
 * of every save, open/close, peak reset), never torn. False = no consistent
 * copy within the retry bound (all zero). */
bool nbt_save_reserve_stats(struct nbt_save_reserve_stats* out);
/* The scope owner only (tests, the save thread between saves): live values. */
void nbt_save_reserve_stats_live(struct nbt_save_reserve_stats* out);
void nbt_save_reserve_stats_reset_peak(void);
/* Test seam only: hold publication open so nbt_save_reserve_stats fails. */
void nbt_save_reserve_test_hold_publication(bool hold);
/* True: this thread now owns the reserve until nbt_save_scope_end. False:
 * no reserve, or another thread's save holds it -- the caller runs the plain
 * carve path -- or this thread is already inside a save, whose scope (and
 * reserve) a nested save then simply shares. */
bool nbt_save_scope_begin(void);
void nbt_save_scope_end(void);
bool nbt_save_scope_active(void);
bool nbt_save_reserve_owns(const void* p);
/* Moves a reserve-backed buffer to an exact strict-MEM2 copy outside the
 * reserve (for a record that outlives its save). 0 on success or when `b`
 * is not reserve-backed; non-zero leaves `b` unchanged. */
int buffer_unreserve(struct buffer* b);
/* Reserve-backed exact-owned buffers shrink in place to their length (the
 * in-scope equivalent of buffer_clone_exact, without the copy). */
void buffer_trim_exact(struct buffer* b);

/* cNBT's strict pool allocation: the reserve inside this thread's save scope,
 * otherwise (or when the reserve is full) nbt_pool_alloc. The free routes by
 * address, so it is correct on any thread and outside any scope. */
void* nbt_scoped_alloc(size_t n);
void nbt_scoped_free(void* p, size_t n);

/* nbt_loading.c's view (the reserve area itself; not for other callers). */
bool nbt_save_reserve_area_take(size_t bytes);
void nbt_save_reserve_area_release(void);
void* nbt_save_reserve_alloc(size_t n);
void* nbt_save_reserve_alloc_fixed(size_t n);
void nbt_save_reserve_free_fixed(void* p);

#endif
