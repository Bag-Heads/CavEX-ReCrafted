#include "network/save_path.h"
#include "platform/thread.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* The decision must not initialize or acquire the path gate. */
bool thread_mutex_init(struct thread_mutex* m) {
	(void)m; assert(false); return false;
}
void thread_mutex_lock(struct thread_mutex* m) { (void)m; assert(false); }
void thread_mutex_unlock(struct thread_mutex* m) { (void)m; assert(false); }

static unsigned lookups;
static const char* expected;
static bool device_exists(const char* name,size_t len) {
	lookups++;
	assert(len == strlen(expected));
	assert(memcmp(name,expected,len) == 0);
	return len == 2 && memcmp(name,"sd",2) == 0;
}

int main(void) {
	static const struct { const char *path, *device; bool known; } cases[] = {
		{"sd:/x", "sd", true},
		{"usb:/x", "usb", false},
		{"saves/x", NULL, true},
		{"sd:rel", "sd", true},
		{"a/b:c", "a/b", false},
		{"", NULL, true},
		{":/x", "", false},
	};
	for(size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		expected = cases[i].device;
		lookups = 0;
		assert(save_path_device_known(cases[i].path,device_exists) == cases[i].known);
		assert(lookups == (expected ? 1u : 0u));
	}
	puts("PASS save_path device guard: 7 cases; first-colon prefixes; no-colon bypass");
	return 0;
}
