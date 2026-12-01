/* Real cached checkpoints and watched autosaves, including foreign tags,
 * failed writes and reopen, compared byte-for-byte with plain saves. */
#include <errno.h>
#include "support/g9_save_io_rig.h"

/* Retain baseline fingerprints for a before/after comparison as well as
 * the existing plain-versus-memo checks at every save step. */
static bool sp8_snap_equal(const struct g9io_snap* a,
	const struct g9io_snap* b, const char* label) {
	printf("SP8R2 bytes [%s] %016" PRIx64 "\n", label, g9io_snap_digest(a));
	return g9io_snap_equal(a, b, label);
}
static bool sp8_trace_equal(const struct g9io_trace* a,
	const struct g9io_trace* b, const char* label) {
	for(size_t k = 0; k < a->files; k++)
		printf("SP8R2 IO [%s] %s %u %016" PRIx64 "\n", label,
			a->file[k].path, a->file[k].n, a->file[k].hash);
	return g9io_trace_equal(a, b, label);
}
#define g9io_snap_equal sp8_snap_equal
#define g9io_trace_equal sp8_trace_equal
#define main sp8_readback_equiv_main
#include "test_g9_readback_memo_equiv.c"
#undef main
#undef g9io_snap_equal
#undef g9io_trace_equal

#include "tps_observer.h"

/* Observe the real eight shared leases, including transient compression
 * output. Owned buffers (storage 9) do not occupy a shared slot. */
static unsigned held_slots, compress_peak, compress_windows;
static bool compressing;
static void sample_slots(void) {
	unsigned mask = __atomic_load_n(&held_slots, __ATOMIC_ACQUIRE);
	unsigned count = 0;
	for(; mask; mask >>= 1) count += mask & 1u;
	if(compressing && count > compress_peak) compress_peak = count;
}
struct buffer __real_buffer_pool_acquire(size_t);
struct buffer __wrap_buffer_pool_acquire(size_t capacity) {
	struct buffer b = __real_buffer_pool_acquire(capacity);
	if(b.storage && b.storage <= 8) {
		unsigned bit = 1u << (b.storage - 1);
		unsigned old = __atomic_fetch_or(&held_slots, bit, __ATOMIC_ACQ_REL);
		assert(!(old & bit));
		sample_slots();
	}
	return b;
}
void __real_buffer_free(struct buffer*);
void __wrap_buffer_free(struct buffer* b) {
	if(b->storage && b->storage <= 8) {
		unsigned bit = 1u << (b->storage - 1);
		unsigned old = __atomic_fetch_and(&held_slots, ~bit, __ATOMIC_ACQ_REL);
		assert(old & bit);
	}
	__real_buffer_free(b);
}
static void compress_part(enum tps_action action, unsigned part) {
	if(part != TPS_REGION_COMPRESS) return;
	compressing = action == TPS_ENTER;
	if(compressing) { compress_windows++; sample_slots(); }
}

static unsigned retained_disk, retained_memory;
static size_t retained_bytes;
static unsigned borrowed_roots;
static size_t borrowed_max;
nbt_node* __real_nbt_parse_compressed_retained(const void*, size_t);
nbt_node* __wrap_nbt_parse_compressed_retained(const void* bytes, size_t n) {
	retained_disk++;
	return __real_nbt_parse_compressed_retained(bytes, n);
}
nbt_node* __real_nbt_parse_retained(const void*, size_t);
nbt_node* __wrap_nbt_parse_retained(const void* bytes, size_t n) {
	retained_memory++;
	retained_bytes += n;
	return __real_nbt_parse_retained(bytes, n);
}
nbt_node* __real_nbt_parse_borrowed(const void*, size_t);
nbt_node* __wrap_nbt_parse_borrowed(const void* bytes, size_t n) {
	nbt_node* tree = __real_nbt_parse_borrowed(bytes, n);
	if(tree) {
		const unsigned char* image; size_t length;
		assert(item_nbt_scope_image(tree, &image, &length));
		assert(image == bytes && length == n);
		borrowed_roots++;
		if(n > borrowed_max) borrowed_max = n;
	}
	return tree;
}

static void borrowed_lifetime(void) {
	unsigned char input[] = {10,0,0, 3,0,1,'x',0,0,0,7, 0};
	for(unsigned k = 0; k < 32; k++) {
		nbt_node* tree = __real_nbt_parse_borrowed(input, sizeof input);
		assert(tree && item_nbt_scope_writable(tree));
		nbt_node* copy = nbt_clone(tree); assert(copy);
		nbt_free(tree);
		/* Freeing the sentinel never frees the caller's source. A clone has
		 * its own parsed payloads and deliberately no borrowed root image. */
		assert(input[10] == 7 && item_nbt_scope_writable(copy));
		struct buffer compressed = nbt_dump_compressed(copy, STRAT_INFLATE);
		nbt_free(copy); assert(compressed.data);
		struct buffer image = BUFFER_INIT;
		tree = nbt_parse_compressed_borrowed(compressed.data, compressed.len, &image);
		buffer_free(&compressed);
		assert(tree && item_nbt_scope_writable(tree));
		const unsigned char* bytes; size_t length;
		assert(item_nbt_scope_image(tree, &bytes, &length));
		assert(bytes == image.data && length == image.len && length == sizeof input);
		assert(!memcmp(bytes, input, length));
		nbt_free(tree);
		assert(!memcmp(image.data, input, sizeof input));
		buffer_free(&image);
		unsigned char bad[] = {0};
		assert(!nbt_parse_compressed_borrowed(bad, sizeof bad, &image));
		assert(!image.data && !image.storage);
		buffer_free(&image);
		/* Valid zlib, invalid NBT: failure must return the decode lease. */
		compressed = nbt_compress_binary(bad, sizeof bad, STRAT_INFLATE);
		assert(compressed.data);
		assert(!nbt_parse_compressed_borrowed(compressed.data, compressed.len, &image));
		assert(!image.data && !image.storage && errno == NBT_ERR);
		buffer_free(&compressed);
	}
	/* Non-roundtrippable scopes still refuse, exactly as retained parsing. */
	unsigned char trailing[] = {10,0,0,0,1};
	nbt_node* owned = __real_nbt_parse_retained(trailing, sizeof trailing);
	nbt_node* borrowed = __real_nbt_parse_borrowed(trailing, sizeof trailing);
	assert(owned && borrowed);
	assert(item_nbt_scope_check(owned) == ITEM_NBT_SCOPE_MISMATCH);
	assert(item_nbt_scope_check(borrowed) == ITEM_NBT_SCOPE_MISMATCH);
	nbt_free(owned); nbt_free(borrowed);
}

int main(int argc, char** argv) {
	__atomic_store_n(&region_tps_observe, compress_part, __ATOMIC_RELEASE);
	int result = sp8_readback_equiv_main(argc, argv);
	__atomic_store_n(&region_tps_observe, NULL, __ATOMIC_RELEASE);
	printf("SP8R2 real save COMPRESS: windows=%u peak shared slots=%u (expected 2)\n",
		compress_windows, compress_peak);
	assert(compress_windows && compress_peak == 2
		&& "release original decode lease before compression");
	assert(!__atomic_load_n(&held_slots, __ATOMIC_ACQUIRE));
	printf("SP8RETAIN real saves: disk root copies=%u, memory root copies=%u, "
		"copied bytes=%zu\n", retained_disk, retained_memory, retained_bytes);
	assert(!retained_disk && !retained_memory
		&& "save preflight/memo must borrow the existing root image");
	assert(borrowed_roots && borrowed_max > 80u * 1024u);
	printf("SP8RETAIN borrowed real roots=%u, largest=%zu bytes; zero root copies\n",
		borrowed_roots, borrowed_max);
	borrowed_lifetime();
	puts("SP8RETAIN lifetime, decode failures, clone and strict scope: PASS");
	return result;
}
