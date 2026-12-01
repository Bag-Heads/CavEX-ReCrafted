/* Failure-screen storage support snapshot; no mounting or device selection. */
#ifndef CAVEX_STORAGE_DIAG_H
#define CAVEX_STORAGE_DIAG_H

#include <stdbool.h>
#include <stddef.h>

#define STORAGE_DIAG_LINE_SIZE 1536
struct storage_diag_device {
	int startup, inserted; /* -1 until the once-per-boot interface probe */
	int mount; /* -1: no explicit fatMountSimple call; fatInitDefault is opaque */
	bool devoptab, ready;
	int ready_error;
};

struct storage_diag {
	int ios, revision;
	bool usb;
	struct storage_diag_device sd, usb_device;
	const char *root, *home, *config, *assets;
	int error[4]; /* device, home, config, assets; zero means correct type */
};

/* Returns errno from stat, or ENOTDIR/EISDIR for a successful wrong-type stat. */
int storage_diag_path_error(const char* path, bool directory);
void storage_diag_required(struct storage_diag* diag,
	int (*check)(const char*, bool), int enter_error);
void storage_diag_summary(const struct storage_diag* diag, char* out, size_t size);
void storage_diag_record(const struct storage_diag* diag, const char* build,
	char* out, size_t size);
/* Failure-screen caller only. Latches before I/O, even if every path fails;
 * at most four opens and ONE bounded line per boot, including manual Retry. */
void storage_diag_write_once(bool* attempted, const char* line,
	const char* const paths[4], bool (*append)(const char*, const char*));

#endif
