#include "storage_diag.h"

#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>

int storage_diag_path_error(const char* path, bool directory) {
	struct stat st;
	int saved = errno;
	int error = stat(path, &st) != 0 ? errno :
		directory ? (S_ISDIR(st.st_mode) ? 0 : ENOTDIR) :
		(S_ISREG(st.st_mode) ? 0 : EISDIR);
	errno = saved;
	return error;
}

void storage_diag_required(struct storage_diag* d,
	int (*check)(const char*, bool), int enter_error) {
	const struct storage_diag_device* device = d->usb ? &d->usb_device : &d->sd;
	d->error[0] = device->ready ? 0 : device->ready_error;
	d->error[1] = check(d->home, true);
	if(enter_error) d->error[1] = enter_error;
	d->error[2] = check(d->config, false);
	d->error[3] = check(d->assets, true);
}

static const char* storage_diag_missing(const struct storage_diag* d) {
	const struct storage_diag_device* device = d->usb ? &d->usb_device : &d->sd;
	if(!device->ready) return "device";
	static const char* const names[] = {"device", "app folder", "config_wii.json", "assets"};
	for(unsigned i=0; i<4; i++)
		if(d->error[i]) return names[i];
	return "-";
}

void storage_diag_summary(const struct storage_diag* d, char* out, size_t size) {
	const struct storage_diag_device* device = d->usb ? &d->usb_device : &d->sd;
	snprintf(out, size, "%s: found=%s mounted=%s IOS%d | missing: %s",
		d->usb ? "USB" : "SD", device->inserted < 0 ? "?" : device->inserted ? "yes" : "no",
		device->devoptab ? "yes" : "no", d->ios, storage_diag_missing(d));
}

void storage_diag_record(const struct storage_diag* d, const char* build,
	char* out, size_t size) {
	char summary[80];
	storage_diag_summary(d, summary, sizeof(summary));
	snprintf(out, size,
		"phase=storage_unavailable build=%s %s ios=%d revision=%d "
		"sd(start=%d inserted=%d tab=%d mount=%d ready=%d errno=%d) "
		"usb(start=%d inserted=%d tab=%d mount=%d ready=%d errno=%d) "
		"root=%s home=%s device=%s/ errno=%d home_errno=%d "
		"config=%s errno=%d assets=%s errno=%d",
		build, summary, d->ios, d->revision,
		d->sd.startup, d->sd.inserted, d->sd.devoptab, d->sd.mount,
		d->sd.ready, d->sd.ready_error,
		d->usb_device.startup, d->usb_device.inserted, d->usb_device.devoptab,
		d->usb_device.mount, d->usb_device.ready, d->usb_device.ready_error,
		d->root, d->home, d->root, d->error[0], d->error[1],
		d->config, d->error[2], d->assets, d->error[3]);
}

void storage_diag_write_once(bool* attempted, const char* line,
	const char* const paths[4], bool (*append)(const char*, const char*)) {
	if(*attempted) return;
	*attempted = true;
	for(unsigned i=0; i<4; i++)
		if(paths[i] && append(paths[i], line)) return;
}
