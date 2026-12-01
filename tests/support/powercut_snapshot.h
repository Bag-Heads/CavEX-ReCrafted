#ifndef TESTS_POWERCUT_SNAPSHOT_H
#define TESTS_POWERCUT_SNAPSHOT_H

#include "g9_save_io_rig.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#endif

/* Power-cut observation must not prevent the writer's journal publication.
 * Keep this copier local to the durability test; other rig users are unchanged. */
static inline FILE* powercut_snapshot_open(const char* path) {
#ifdef _WIN32
	/* Delete sharing permits the writer's atomic .idx_new -> .idx rename.
	 * _open_osfhandle transfers ownership to the descriptor, then _fdopen
	 * transfers it to FILE*: fclose releases both descriptor and HANDLE.
	 * https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-createfilea
	 * https://learn.microsoft.com/cpp/c-runtime-library/reference/open-osfhandle */
	HANDLE handle = CreateFileA(path, GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if(handle == INVALID_HANDLE_VALUE) {
		errno = EIO;
		return NULL;
	}
	int fd = _open_osfhandle((intptr_t)handle, _O_RDONLY | _O_BINARY);
	if(fd < 0) {
		int cause = errno;
		CloseHandle(handle);
		errno = cause;
		return NULL;
	}
	FILE* reader = _fdopen(fd, "rb");
	if(!reader) {
		int cause = errno;
		_close(fd);
		errno = cause;
	}
	return reader;
#else
	return fopen(path, "rb");
#endif
}

static inline bool powercut_snapshot_copy_file(const char* from, const char* to) {
	FILE* in = powercut_snapshot_open(from);
	if(!in)
		return false;
	FILE* out = fopen(to, "wb");
	if(!out) {
		fclose(in);
		return false;
	}
	uint8_t buf[8192];
	size_t got;
	bool ok = true;
	while((got = fread(buf, 1, sizeof buf, in)) > 0)
		ok = ok && fwrite(buf, 1, got, out) == got;
	fclose(in);
	if(fclose(out))
		ok = false;
	return ok;
}

static inline void powercut_snapshot_copy_tree(const char* from, const char* to) {
	G9IO_MKDIR(to);
	DIR* d = opendir(from);
	if(!d)
		return;
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char src[640], dst[640];
		snprintf(src, sizeof src, "%s/%s", from, e->d_name);
		snprintf(dst, sizeof dst, "%s/%s", to, e->d_name);
		struct stat st;
		if(stat(src, &st) != 0)
			continue;
		if(S_ISDIR(st.st_mode))
			powercut_snapshot_copy_tree(src, dst);
		else
			(void)powercut_snapshot_copy_file(src, dst);
	}
	closedir(d);
}

#endif
