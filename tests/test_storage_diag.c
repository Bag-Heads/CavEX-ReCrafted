#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "platform/storage_diag.h"

static int errors[3], calls;
static int check(const char* path, bool directory) {
	const char* paths[] = {"usb:/apps/cavex-recrafted",
		"usb:/apps/cavex-recrafted/config_wii.json",
		"usb:/apps/cavex-recrafted/assets"};
	assert(calls < 3 && !strcmp(path, paths[calls]));
	assert(directory == (calls != 1));
	return errors[calls++];
}
static unsigned opens, written, success_at=4;
static bool append(const char* path, const char* line) {
	const char* expected[] = {"usb-app", "sd-app", "usb-root", "sd-root"};
	assert(opens < 4 && !strcmp(path, expected[opens++]));
	assert(!strcmp(line, "bounded record"));
	if(opens == success_at) { written++; return true; }
	return false;
}
int main(void) {
	struct storage_diag d = {.ios=58, .revision=6176, .usb=true,
		.sd={.startup=1,.inserted=1,.mount=-1,.devoptab=true,.ready=true},
		.usb_device={.startup=1,.inserted=1,.mount=0},
		.root="usb:", .home="usb:/apps/cavex-recrafted",
		.config="usb:/apps/cavex-recrafted/config_wii.json",
		.assets="usb:/apps/cavex-recrafted/assets"};
	char summary[80], record[STORAGE_DIAG_LINE_SIZE];
	d.usb_device.ready_error = ENODEV;
	errors[0]=ENOENT; errors[1]=EACCES; errors[2]=ENOENT;
	storage_diag_required(&d,check,0);
	assert(calls==3 && d.error[0]==ENODEV && d.error[2]==EACCES);
	storage_diag_summary(&d,summary,sizeof(summary));
	assert(!strcmp(summary,"USB: found=yes mounted=no IOS58 | missing: device"));
	storage_diag_record(&d,"test-build",record,sizeof(record));
	assert(strstr(record,summary));
	assert(strstr(record,"ios=58 revision=6176"));
	assert(strstr(record,"sd(start=1 inserted=1 tab=1 mount=-1 ready=1 errno=0)"));
	assert(strstr(record,"usb(start=1 inserted=1 tab=0 mount=0 ready=0"));
	assert(strstr(record,"root=usb: home=usb:/apps/cavex-recrafted"));
	assert(strstr(record,"config=usb:/apps/cavex-recrafted/config_wii.json errno="));
	char detail[128];
	snprintf(detail,sizeof(detail),"config=%s errno=%d",d.config,EACCES);
	assert(strstr(record,detail));
	snprintf(detail,sizeof(detail),"assets=%s errno=%d",d.assets,ENOENT);
	assert(strstr(record,detail));
	assert(!strchr(record,'\n') && strlen(record)<STORAGE_DIAG_LINE_SIZE-1);
	d.usb_device.devoptab=true; d.usb_device.ready=true;
	const char* names[]={"app folder","config_wii.json","assets","-"};
	for(unsigned i=0;i<4;i++) {
		calls=0;
		for(unsigned j=0;j<3;j++) errors[j] = j<i ? 0 : ENOENT;
		storage_diag_required(&d,check,0);
		storage_diag_summary(&d,summary,sizeof(summary));
		char needle[64]; snprintf(needle,sizeof(needle),"missing: %s",names[i]);
		assert(strstr(summary,needle));
	}
	calls=0; storage_diag_required(&d,check,EACCES);
	assert(d.error[1]==EACCES); /* stat-able home may still refuse chdir */
	d.usb=false; d.error[1]=0;
	storage_diag_summary(&d,summary,sizeof(summary));
	assert(!strcmp(summary,"SD: found=yes mounted=yes IOS58 | missing: -"));
	char tiny[5]={'x','x','x','x','Z'};
	storage_diag_summary(&d,tiny,4); assert(tiny[3]=='\0' && tiny[4]=='Z');
	storage_diag_record(&d,"test",tiny,4); assert(tiny[3]=='\0' && tiny[4]=='Z');
	/* Actual stat errno and wrong-type classification, without fixed fixtures. */
	errno=EBUSY;
	assert(storage_diag_path_error(".",true)==0);
	assert(storage_diag_path_error(".",false)==EISDIR);
	assert(storage_diag_path_error("",true)==ENOENT);
	assert(errno==EBUSY);
	const char* paths[]={"usb-app","sd-app","usb-root","sd-root"};
	bool attempted=false;
	storage_diag_write_once(&attempted,"bounded record",paths,append);
	assert(attempted && opens==4 && written==1);
	storage_diag_write_once(&attempted,"bounded record",paths,append);
	assert(opens==4 && written==1); /* Retry never grows traces */
	opens=written=0; success_at=0; attempted=false;
	storage_diag_write_once(&attempted,"bounded record",paths,append);
	storage_diag_write_once(&attempted,"bounded record",paths,append);
	assert(attempted && opens==4 && !written); /* all unwritable also latches */
	opens=0; success_at=1; attempted=false;
	storage_diag_write_once(&attempted,"bounded record",paths,append);
	assert(opens==1 && written==1); /* never duplicates onto another volume */
	puts("PASS storage diagnosis: failure priority, full paths/errno, formatting, fallback and one-shot bound");
	return 0;
}
