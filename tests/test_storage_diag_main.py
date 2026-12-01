"""Execute the actual failure-screen capture/writer with SDK and media boundaries recorded."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
main = (Path(sys.argv[2]) if len(sys.argv)>2 else root / "source/main.c").read_text(encoding="utf-8")
assert "static void storage_failure_diagnosis(" in main, "failure screen has no storage diagnosis"

def function(name):
    match = re.search(r"^static (?:void|bool) " + name + r"\([^;]+?\)\s*\{", main, re.M)
    assert match, name
    end, depth = match.end(), 1
    while depth:
        depth += (main[end] == "{") - (main[end] == "}")
        end += 1
    return main[match.start():end]

program = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "platform/storage_diag.h"
#define CW_BUILD_ID "native-usbdiag"
static unsigned sd_start, sd_insert, usb_start, usb_insert, opens;
static char captured[STORAGE_DIAG_LINE_SIZE+2];
static bool start_sd(void) { sd_start++; return true; }
static bool insert_sd(void) { sd_insert++; return true; }
static bool start_usb(void) { usb_start++; return false; }
static bool insert_usb(void) { usb_insert++; return false; }
static struct { bool (*startup)(void), (*isInserted)(void); }
    __io_wiisd = {start_sd,insert_sd}, __io_usbstorage = {start_usb,insert_usb};
static int IOS_GetVersion(void) { return 58; }
static int IOS_GetRevision(void) { return 6176; }
static const void* GetDeviceOpTab(const char* path) { return !strcmp(path,"sd:/") ? &opens : NULL; }
static const char* storage_root(void) { return "usb:"; }
static const char* storage_home(void) { return "usb:/apps/cavex-recrafted"; }
enum { STORAGE_ASSETS };
static const char* storage_file(int file) { assert(file==STORAGE_ASSETS); return "usb:/apps/cavex-recrafted/assets"; }
static const char* path_from_root(const char* path,char* buf,size_t size) {
    assert(!strcmp(path,"config_wii.json"));
    snprintf(buf,size,"%s/%s",storage_home(),path); return buf;
}
static bool storage_device_ready(const char* path) {
    if(!strcmp(path,"sd:/")) return true;
    assert(!strcmp(path,"usb:/")); errno=ENODEV; return false;
}
static int native_check(const char* path,bool dir) { (void)dir; assert(strstr(path,"usb:/")); return ENODEV; }
static FILE* native_open(const char* path,const char* mode) {
    assert(!strcmp(mode,"a")); opens++;
    if(opens==1) { assert(!strcmp(path,"sd:/apps/cavex-recrafted/cw_boot_storage_diag.txt")); return NULL; }
    assert(opens==2 && !strcmp(path,"sd:/cw_boot_storage_diag.txt"));
    return tmpfile();
}
static int native_close(FILE* f) {
    assert(!fflush(f)); rewind(f); assert(fgets(captured,sizeof(captured),f));
    assert(!fgets((char[2]){0},2,f)); return fclose(f);
}
#define storage_diag_path_error native_check
#define fopen native_open
#define fclose native_close
''' + main[main.index("static struct storage_diag s_storage_diag ="):main.index("static bool storage_diag_append")]
program += function("storage_diag_append") + "\n" + function("storage_failure_diagnosis")
program += r'''
int main(void) {
    char summary[80];
    errno=EBUSY;
    storage_failure_diagnosis(summary,sizeof(summary));
    assert(errno==EBUSY);
    assert(!strcmp(summary,"USB: found=no mounted=no IOS58 | missing: device"));
    assert(strstr(captured,summary));
    assert(strstr(captured,"build=native-usbdiag"));
    assert(strstr(captured,"revision=6176"));
    assert(strstr(captured,"usb(start=0 inserted=0 tab=0 mount=-1 ready=0"));
    size_t n=strlen(captured);
    assert(n<=STORAGE_DIAG_LINE_SIZE && captured[n-1]=='\n');
    storage_failure_diagnosis(summary,sizeof(summary));
    assert(opens==2 && sd_start==1 && sd_insert==1 && usb_start==1 && usb_insert==1);
    puts("PASS actual main.c failure capture: callbacks once, SD root fallback, single line, errno preserved, Retry bounded");
}
'''
screen = function("storage_mount_retry_screen")
assert screen.index("} else {") < screen.index("storage_failure_diagnosis(")
assert "Cannot access installation on %s." in screen
assert "A: Retry" in screen and "Return to HBC" in screen
assert main.count("storage_failure_diagnosis(") == 2  # definition + failure screen only
with tempfile.TemporaryDirectory(prefix="cw-usbdiag-") as temp:
    src, exe = Path(temp)/"capture.c", Path(temp)/"capture.exe"
    src.write_text(program, encoding="utf-8")
    subprocess.run([sys.argv[1], "-std=c99", "-Wall", "-Wextra", "-UNDEBUG",
                    "-I"+str(root/"source"), str(src),
                    str(root/"source/platform/storage_diag.c"), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
