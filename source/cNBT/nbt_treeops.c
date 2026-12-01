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
#include "nbt_pool.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static uint32_t mem1_tree_frees;
static uint32_t mem1_tree_diag_active;
void nbt_mem1_tree_diag_enable(bool active) {
    __atomic_store_n(&mem1_tree_diag_active, active, __ATOMIC_RELAXED);
}
uint32_t nbt_mem1_tree_frees(void)
{
    return __atomic_load_n(&mem1_tree_frees, __ATOMIC_RELAXED);
}
void nbt_mem1_tree_free(void* ptr)
{
    if(!__atomic_load_n(&mem1_tree_diag_active, __ATOMIC_RELAXED)) {
        free(ptr); return;
    }
#ifdef PLATFORM_WII
    uintptr_t address = (uintptr_t)ptr;
    bool counted = address >= UINT32_C(0x80000000) && address < UINT32_C(0x81800000);
#else
    bool counted = ptr != NULL;
#endif
    if(counted)
        __atomic_fetch_add(&mem1_tree_frees, 1u, __ATOMIC_RELAXED);
    free(ptr);
}

/* Slot ownership follows the parsed TAG_BYTE_ARRAY until its data is freed.
 * Retained trees hold their slots; competing parsers use the existing heap. */
static uint8_t s_nbt_scratch[81920] __attribute__((aligned(32)));
static volatile uint8_t s_nbt_scratch_busy[4];
static struct nbt_scratch_stats s_nbt_scratch_stats;
#ifdef CAVEWII_NBT_SCRATCH_TEST
static bool s_nbt_scratch_enabled = true;
#endif

static void nbt_scratch_note_live(void)
{
    uint32_t live = __atomic_add_fetch(&s_nbt_scratch_stats.live, 1u, __ATOMIC_RELAXED);
    uint32_t peak = __atomic_load_n(&s_nbt_scratch_stats.peak_live, __ATOMIC_RELAXED);
    while(live > peak && !__atomic_compare_exchange_n(&s_nbt_scratch_stats.peak_live,
          &peak, live, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

unsigned char* nbt_scratch_claim(size_t n)
{
    if(n != 32768 && n != 16384) {
        __atomic_fetch_add(&s_nbt_scratch_stats.ineligible, 1u, __ATOMIC_RELAXED);
        return NULL;
    }
#ifdef CAVEWII_NBT_SCRATCH_TEST
    if(!s_nbt_scratch_enabled) goto busy;
#endif
    unsigned first = n == 32768 ? 0 : 1;
    unsigned end = n == 32768 ? 1 : 4;
    for(unsigned i = first; i < end; i++) {
        if(!__atomic_test_and_set(&s_nbt_scratch_busy[i], __ATOMIC_ACQUIRE)) {
            __atomic_fetch_add(&s_nbt_scratch_stats.hits, 1u, __ATOMIC_RELAXED);
            nbt_scratch_note_live();
            return s_nbt_scratch + (i == 0 ? 0 : 32768 + (i - 1) * 16384);
        }
    }
#ifdef CAVEWII_NBT_SCRATCH_TEST
busy:
#endif
    __atomic_fetch_add(&s_nbt_scratch_stats.fallback_busy, 1u, __ATOMIC_RELAXED);
    return NULL;
}

bool nbt_scratch_owns(const void* p)
{
    uintptr_t address = (uintptr_t)p, base = (uintptr_t)s_nbt_scratch;
    return address >= base && address < base + sizeof s_nbt_scratch;
}

void nbt_array_free(void* p)
{
    if(!nbt_scratch_owns(p)) {
        nbt_mem1_tree_free(p);
        return;
    }
    size_t offset = (uintptr_t)p - (uintptr_t)s_nbt_scratch;
    unsigned slot = offset < 32768 ? 0 : 1 + (offset - 32768) / 16384;
    assert(__atomic_load_n(&s_nbt_scratch_busy[slot], __ATOMIC_RELAXED));
    __atomic_fetch_sub(&s_nbt_scratch_stats.live, 1u, __ATOMIC_RELAXED);
    __atomic_clear(&s_nbt_scratch_busy[slot], __ATOMIC_RELEASE);
}

void nbt_scratch_stats(struct nbt_scratch_stats* out)
{
#define SNAPSHOT(field) out->field = __atomic_load_n(&s_nbt_scratch_stats.field, __ATOMIC_RELAXED)
    SNAPSHOT(hits);
    SNAPSHOT(fallback_busy);
    SNAPSHOT(fallback_size);
    SNAPSHOT(live);
    SNAPSHOT(peak_live);
    SNAPSHOT(ineligible);
#undef SNAPSHOT
}

#ifdef CAVEWII_NBT_SCRATCH_TEST
/* Test controls are used only while parser threads are quiescent. */
void nbt_scratch_set_enabled(bool enabled) { s_nbt_scratch_enabled = enabled; }
void nbt_scratch_test_hold(int slot, bool hold)
{
    assert(slot >= 0 && slot < 4);
    if(hold) {
        bool busy = __atomic_test_and_set(&s_nbt_scratch_busy[slot], __ATOMIC_ACQUIRE);
        assert(!busy);
        nbt_scratch_note_live();
    } else {
        nbt_array_free(s_nbt_scratch + (slot == 0 ? 0 : 32768 + (slot - 1) * 16384));
    }
}
void nbt_scratch_stats_reset(void)
{
    assert(__atomic_load_n(&s_nbt_scratch_stats.live, __ATOMIC_RELAXED) == 0);
    memset(&s_nbt_scratch_stats, 0, sizeof s_nbt_scratch_stats);
}
#endif

/* strdup isn't standard. GNU extension. */
static inline char* _nbt_strdup(const char* s)
{
    char* r = malloc(strlen(s) + 1);
    if(r == NULL) return NULL;

    strcpy(r, s);
    return r;
}

#define CHECKED_MALLOC(var, n, on_error) do { \
    if((var = malloc(n)) == NULL)             \
    {                                         \
        errno = NBT_EMEM;                     \
        on_error;                             \
    }                                         \
} while(0)

void nbt_free_scope_sentinel(nbt_node* node)
{
    if(node && node->type == TAG_RAW_COMPOUND
       && node->payload.tag_byte_array.data == (unsigned char*)(node + 1))
        nbt_scoped_free(node, sizeof(*node) + (size_t)node->payload.tag_byte_array.length);
    else nbt_mem1_tree_free(node);
}

/* SAVE-ON-CARVE-EMPTY: a retained root image parsed inside a save scope sits
 * in the save reserve; one that outlives the save (level.dat's committed
 * snapshot) moves to an exact strict-MEM2 block. Same bytes, same layout;
 * NULL (input untouched) when that block is refused. */
nbt_node* nbt_scope_sentinel_unreserve(nbt_node* node)
{
    if(!node || node->type != TAG_RAW_COMPOUND
       || node->payload.tag_byte_array.data != (unsigned char*)(node + 1)
       || !nbt_save_reserve_owns(node))
        return node;
    size_t n = sizeof(*node) + (size_t)node->payload.tag_byte_array.length;
    nbt_node* copy = nbt_pool_alloc(n);
    if(!copy) {
        HW_MEM2_REFUSAL();
        fprintf(stderr, "[nbt] retained image copy out of the save reserve refused (%zu bytes)\n", n);
        return NULL;
    }
    memcpy(copy, node, n);
    copy->payload.tag_byte_array.data = (unsigned char*)(copy + 1);
    nbt_scoped_free(node, n);
    return copy;
}

void nbt_free_list(struct nbt_list* list)
{
    if (!list)
        return;

    struct list_head* current;
    struct list_head* temp;
    list_for_each_safe(current, temp, &list->entry)
    {
        struct nbt_list* entry = list_entry(current, struct nbt_list, entry);

        nbt_free(entry->data);
        nbt_mem1_tree_free(entry);
    }

    /* Only a compound scope sentinel with its inline image uses MEM2.
     * List type sentinels and ordinary raw item nodes retain libc ownership. */
    nbt_free_scope_sentinel(list->data);
    nbt_mem1_tree_free(list);
}

void nbt_free(nbt_node* tree)
{
    if(tree == NULL) return;

    if(tree->type == TAG_LIST)
        nbt_free_list(tree->payload.tag_list);

    else if (tree->type == TAG_COMPOUND)
        nbt_free_list(tree->payload.tag_compound);

    else if(tree->type == TAG_BYTE_ARRAY)
        nbt_array_free(tree->payload.tag_byte_array.data);

    else if(tree->type == TAG_RAW_COMPOUND)
        nbt_mem1_tree_free(tree->payload.tag_byte_array.data);

    else if(tree->type == TAG_INT_ARRAY)
        nbt_mem1_tree_free(tree->payload.tag_int_array.data);

    else if(tree->type == TAG_LONG_ARRAY)
        nbt_mem1_tree_free(tree->payload.tag_long_array.data);

    else if(tree->type == TAG_STRING)
        nbt_mem1_tree_free(tree->payload.tag_string);

    nbt_mem1_tree_free(tree->name);
    nbt_mem1_tree_free(tree);
}

static struct nbt_list* clone_list(struct nbt_list* list, bool compound)
{
    /* even empty lists are valid pointers! */
    assert(list);

    struct nbt_list* ret;
    CHECKED_MALLOC(ret, sizeof *ret, goto clone_error);

    INIT_LIST_HEAD(&ret->entry);

    ret->data = NULL;

    if(list->data != NULL && !(compound && list->data->type == TAG_RAW_COMPOUND))
    {
        size_t bytes = compound && list->data->type == TAG_BYTE_ARRAY
            ? (size_t)list->data->payload.tag_byte_array.length : 0;
        CHECKED_MALLOC(ret->data, sizeof *ret->data + bytes, goto clone_error);
        memset(ret->data, 0, sizeof *ret->data + bytes);
        ret->data->type = list->data->type;
        if(bytes) {
            ret->data->payload.tag_byte_array.length = (int32_t)bytes;
            ret->data->payload.tag_byte_array.data = (unsigned char*)(ret->data + 1);
            memcpy(ret->data + 1, list->data->payload.tag_byte_array.data, bytes);
        }
    }

    struct list_head* pos;
    list_for_each(pos, &list->entry)
    {
        struct nbt_list* current = list_entry(pos, struct nbt_list, entry);
        struct nbt_list* new;

        CHECKED_MALLOC(new, sizeof *new, goto clone_error);

        new->data = nbt_clone(current->data);

        if(new->data == NULL)
        {
            nbt_mem1_tree_free(new);
            goto clone_error;
        }

        list_add_tail(&new->entry, &ret->entry);
    }

    return ret;

clone_error:
    nbt_free_list(ret);
    return NULL;
}

/* same as strdup, but handles NULL gracefully */
static inline char* safe_strdup(const char* s)
{
    return s ? _nbt_strdup(s) : NULL;
}

nbt_node* nbt_clone(nbt_node* tree)
{
    if(tree == NULL) return NULL;
    assert(tree->type != TAG_INVALID);

    nbt_node* ret = NULL;
    CHECKED_MALLOC(ret, sizeof *ret, return NULL);

    ret->type = tree->type;
    ret->name = safe_strdup(tree->name);

    if(tree->name && ret->name == NULL) goto clone_error;

    if(tree->type == TAG_STRING)
    {
        ret->payload.tag_string = _nbt_strdup(tree->payload.tag_string);
        if(ret->payload.tag_string == NULL) goto clone_error;
    }

    else if(tree->type == TAG_BYTE_ARRAY || tree->type == TAG_RAW_COMPOUND)
    {
        unsigned char* newbuf;
        CHECKED_MALLOC(newbuf, tree->payload.tag_byte_array.length, goto clone_error);

        memcpy(newbuf,
               tree->payload.tag_byte_array.data,
               tree->payload.tag_byte_array.length);

        ret->payload.tag_byte_array.data   = newbuf;
        ret->payload.tag_byte_array.length = tree->payload.tag_byte_array.length;
    }

    else if(tree->type == TAG_INT_ARRAY)
    {
        int32_t* newbuf;
        CHECKED_MALLOC(newbuf, tree->payload.tag_int_array.length * sizeof(int32_t), goto clone_error);

        memcpy(newbuf,
               tree->payload.tag_int_array.data,
               tree->payload.tag_int_array.length * sizeof(int32_t)); /* element-sized, not byte count */

        ret->payload.tag_int_array.data   = newbuf;
        ret->payload.tag_int_array.length = tree->payload.tag_int_array.length;
    }

    else if(tree->type == TAG_LONG_ARRAY)
    {
        /* deep-copy: without this branch a long array falls to the terminal `else` shallow
           copy, aliasing the heap buffer -> nbt_free(orig)+nbt_free(clone) double-frees. */
        int64_t* newbuf;
        CHECKED_MALLOC(newbuf, tree->payload.tag_long_array.length * sizeof(int64_t), goto clone_error);

        memcpy(newbuf,
               tree->payload.tag_long_array.data,
               tree->payload.tag_long_array.length * sizeof(int64_t));

        ret->payload.tag_long_array.data   = newbuf;
        ret->payload.tag_long_array.length = tree->payload.tag_long_array.length;
    }

    else if(tree->type == TAG_LIST)
    {
        ret->payload.tag_list = clone_list(tree->payload.tag_list, false);
        if(ret->payload.tag_list == NULL) goto clone_error;
    }
    else if(tree->type == TAG_COMPOUND)
    {
        ret->payload.tag_compound = clone_list(tree->payload.tag_compound, true);
        if(ret->payload.tag_compound == NULL) goto clone_error;
    }
    else
    {
        ret->payload = tree->payload;
    }

    return ret;

clone_error:
    if(ret) nbt_mem1_tree_free(ret->name);

    nbt_mem1_tree_free(ret);
    return NULL;
}

bool nbt_map(nbt_node* tree, nbt_visitor_t v, void* aux)
{
    assert(v);

    if(tree == NULL)  return true;
    if(!v(tree, aux)) return false;

    /* And if the item is a list or compound, recurse through each of their elements. */
    if(tree->type == TAG_COMPOUND)
    {
        struct list_head* pos;

        list_for_each(pos, &tree->payload.tag_compound->entry)
            if(!nbt_map(list_entry(pos, struct nbt_list, entry)->data, v, aux))
                return false;
    }
    
    if(tree->type == TAG_LIST)
    {
        struct list_head* pos;

        list_for_each(pos, &tree->payload.tag_list->entry)
            if(!nbt_map(list_entry(pos, struct nbt_list, entry)->data, v, aux))
                return false;
    }

    return true;
}

/* Only returns NULL on error. An empty list is still a valid pointer */
static struct nbt_list* filter_list(const struct nbt_list* list, nbt_predicate_t predicate, void* aux)
{
    assert(list);

    struct nbt_list* ret = NULL;
    CHECKED_MALLOC(ret, sizeof *ret, goto filter_error);

    ret->data = NULL;
    INIT_LIST_HEAD(&ret->entry);

    const struct list_head* pos;
    list_for_each(pos, &list->entry)
    {
        const struct nbt_list* p = list_entry(pos, struct nbt_list, entry);

        nbt_node* new_node = nbt_filter(p->data, predicate, aux);

        if(errno != NBT_OK)  goto filter_error;
        if(new_node == NULL) continue;

        struct nbt_list* new_entry;
        CHECKED_MALLOC(new_entry, sizeof *new_entry, goto filter_error);

        new_entry->data = new_node;
        list_add_tail(&new_entry->entry, &ret->entry);
    }

    return ret;

filter_error:
    if(errno == NBT_OK)
        errno = NBT_EMEM;

    nbt_free_list(ret);
    return NULL;
}

nbt_node* nbt_filter(const nbt_node* tree, nbt_predicate_t filter, void* aux)
{
    assert(filter);

    errno = NBT_OK;

    if(tree == NULL)       return NULL;
    if(!filter(tree, aux)) return NULL;

    nbt_node* ret = NULL;
    CHECKED_MALLOC(ret, sizeof *ret, goto filter_error);

    ret->type = tree->type;
    ret->name = safe_strdup(tree->name);

    if(tree->name && ret->name == NULL) goto filter_error;

    if(tree->type == TAG_STRING)
    {
        ret->payload.tag_string = _nbt_strdup(tree->payload.tag_string);
        if(ret->payload.tag_string == NULL) goto filter_error;
    }

    else if(tree->type == TAG_BYTE_ARRAY || tree->type == TAG_RAW_COMPOUND)
    {
        CHECKED_MALLOC(ret->payload.tag_byte_array.data,
                       tree->payload.tag_byte_array.length,
                       goto filter_error);

        memcpy(ret->payload.tag_byte_array.data,
               tree->payload.tag_byte_array.data,
               tree->payload.tag_byte_array.length);

        ret->payload.tag_byte_array.length = tree->payload.tag_byte_array.length;
    }

    else if(tree->type == TAG_INT_ARRAY)
    {
        CHECKED_MALLOC(ret->payload.tag_int_array.data,
                       tree->payload.tag_int_array.length * sizeof(int32_t),
                       goto filter_error);

        memcpy(ret->payload.tag_int_array.data,
               tree->payload.tag_int_array.data,
               tree->payload.tag_int_array.length * sizeof(int32_t)); /* element-sized, not byte count */

        ret->payload.tag_int_array.length = tree->payload.tag_int_array.length;
    }

    else if(tree->type == TAG_LONG_ARRAY)
    {
        /* deep-copy (mirror nbt_clone): the terminal `else` would alias the buffer -> double-free. */
        CHECKED_MALLOC(ret->payload.tag_long_array.data,
                       tree->payload.tag_long_array.length * sizeof(int64_t),
                       goto filter_error);

        memcpy(ret->payload.tag_long_array.data,
               tree->payload.tag_long_array.data,
               tree->payload.tag_long_array.length * sizeof(int64_t));

        ret->payload.tag_long_array.length = tree->payload.tag_long_array.length;
    }

    /* Okay, we want to keep this node, but keep traversing the tree! */
    else if(tree->type == TAG_LIST)
    {
        ret->payload.tag_list = filter_list(tree->payload.tag_list, filter, aux);
        if(ret->payload.tag_list == NULL) goto filter_error;
    }
    else if(tree->type == TAG_COMPOUND)
    {
        ret->payload.tag_compound = filter_list(tree->payload.tag_compound, filter, aux);
        if(ret->payload.tag_compound == NULL) goto filter_error;
    }
    else
    {
        ret->payload = tree->payload;
    }

    return ret;

filter_error:
    if(errno == NBT_OK)
        errno = NBT_EMEM;

    if(ret) nbt_mem1_tree_free(ret->name);

    nbt_mem1_tree_free(ret);
    return NULL;
}

nbt_node* nbt_filter_inplace(nbt_node* tree, nbt_predicate_t filter, void* aux)
{
    assert(filter);

    if(tree == NULL)               return                 NULL;
    if(!filter(tree, aux))         return nbt_free(tree), NULL;
    if(tree->type != TAG_LIST &&
       tree->type != TAG_COMPOUND) return tree;

    struct list_head* pos;
    struct list_head* n;
    struct nbt_list* list = tree->type == TAG_LIST ? tree->payload.tag_list : tree->payload.tag_compound;

    list_for_each_safe(pos, n, &list->entry)
    {
        struct nbt_list* cur = list_entry(pos, struct nbt_list, entry);

        cur->data = nbt_filter_inplace(cur->data, filter, aux);

        if(cur->data == NULL)
        {
            list_del(pos);
            nbt_mem1_tree_free(cur);
        }
    }

    return tree;
}

nbt_node* nbt_find(nbt_node* tree, nbt_predicate_t predicate, void* aux)
{
    if(tree == NULL)                  return NULL;
    if(predicate(tree, aux))          return tree;
    if(tree->type != TAG_LIST &&
       tree->type != TAG_COMPOUND)    return NULL;

    struct list_head* pos;
    struct nbt_list* list = tree->type == TAG_LIST ? tree->payload.tag_list : tree->payload.tag_compound;
    
    list_for_each(pos, &list->entry)
    {
        struct nbt_list* p = list_entry(pos, struct nbt_list, entry);
        struct nbt_node* found;

        if((found = nbt_find(p->data, predicate, aux)))
            return found;
    }

    return NULL;
}

static bool names_are_equal(const nbt_node* node, void* vname)
{
    const char* name = vname;

    assert(node);

    if(name == NULL && node->name == NULL)
        return true;

    if(name == NULL || node->name == NULL)
        return false;

    return strcmp(node->name, name) == 0;
}

nbt_node* nbt_find_by_name(nbt_node* tree, const char* name)
{
    return nbt_find(tree, &names_are_equal, (void*)name);
}

/*
 * Returns the index of the first occurence of `c' in `s', or the index of the
 * NULL-terminator. Whichever comes first.
 */
static size_t index_of(const char* s, char c)
{
    const char* p = s;

    for(; *p; p++)
        if(*p == c)
            return p - s;

    return p - s;
}

/*
 * Pretends that s1 ends after `len' bytes, and does a strcmp.
 */
static int partial_strcmp(const char* s1, size_t len, const char* s2)
{
    assert(s1);

    if(s2 == NULL) return len != 0;

    int r;
    if((r = strncmp(s1, s2, len)) != 0)
        return r;

    /* at this point, the first `len' characters match. Check for NULL. */
    return s2[len] != '\0';
}

/*
 * Format:
 *   current_name.[other shit]
 * OR
 *   current_name'\0'
 *
 * where current_name can be empty.
 */
nbt_node* nbt_find_by_path(nbt_node* tree, const char* path)
{
    assert(tree);
    assert(path);

    /* The end of the "current_name" piece. */
    size_t e = index_of(path, '.');

    bool names_match = partial_strcmp(path, e, tree->name) == 0;

    /* Names don't match. These aren't the droids you're looking for. */
    if(!names_match)                                         return NULL;

    /* We're a leaf node, and the names match. Wooo found it. */
    if(path[e] == '\0')                                     return tree;

    /*
     * Initial names match, but the string isn't at the end. We're expecting a
     * list, but haven't hit one.
     */
    if(tree->type != TAG_LIST && tree->type != TAG_COMPOUND) return NULL;

    /* At this point, the inital names match, and we're not at a leaf node. */

    struct list_head* pos;
    struct nbt_list* list = tree->type == TAG_LIST ? tree->payload.tag_list : tree->payload.tag_compound;
    list_for_each(pos, &list->entry)
    {
        struct nbt_list* elem = list_entry(pos, struct nbt_list, entry);
        nbt_node* r;

        if((r = nbt_find_by_path(elem->data, path + e + 1)) != NULL)
            return r;
    }

    /* Wasn't found in the list (or the current node isn't a list). Give up. */
    return NULL;
}

/* Gets the length of the list, plus the length of all its children. */
static inline size_t nbt_full_list_length(struct nbt_list* list)
{
    size_t accum = 0;

    struct list_head* pos;
    list_for_each(pos, &list->entry)
        accum += nbt_size(list_entry(pos, const struct nbt_list, entry)->data);

    return accum;
}

size_t nbt_size(const nbt_node* tree)
{
    if(tree == NULL)
        return 0;

    if(tree->type == TAG_LIST)
        return nbt_full_list_length(tree->payload.tag_list) + 1;
    if(tree->type == TAG_COMPOUND)
        return nbt_full_list_length(tree->payload.tag_compound) + 1;
    
    return 1;
}

nbt_node* nbt_list_item(nbt_node* list, int n) {
    if (list == NULL || (list->type != TAG_LIST && list->type != TAG_COMPOUND))
        return NULL;
    
    int i = 0;
    const struct list_head* pos;

    list_for_each(pos, &list->payload.tag_list->entry) {
        if (i++ == n)
            return list_entry(pos, struct nbt_list, entry)->data;
    }

    return NULL;
}
