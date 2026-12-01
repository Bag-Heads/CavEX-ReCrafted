/* T8: production storage selection/path/config policy, on PC and Wii profile. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "parson/parson.h"
#include "texturepacks.h"
#include "util.h"

static void selection(void) {
	const char* launches[] = {NULL, "", "boot.dol", "/apps/cavex-recrafted/boot.dol",
		"fat:/boot.dol", "USB:/boot.dol", "usb:boot.dol", "usb//boot.dol"};
	for(unsigned sd = 0; sd < 2; sd++)
		for(unsigned usb = 0; usb < 2; usb++) {
			for(unsigned i = 0; i < sizeof(launches)/sizeof(launches[0]); i++) {
				const char* r = storage_choose_root(launches[i], sd, usb);
				if(!sd && !usb) assert(!r);
				else assert(strcmp(r, sd ? "sd:" : "usb:") == 0);
				assert(storage_select(launches[i], sd, usb) == (sd || usb));
			}
			assert(!strcmp(storage_choose_root("usb:/apps/cavex-recrafted/boot.dol", sd, usb), "usb:"));
			assert(storage_select("usb:/apps/cavex-recrafted/boot.dol", sd, usb) == (bool)usb);
			assert(!strcmp(storage_root(), "usb:"));
			assert(!strcmp(storage_choose_root("sd:/boot.dol", sd, usb), "sd:"));
			assert(storage_select("sd:/boot.dol", sd, usb) == (bool)sd);
		}
	/* A mounted SD never short-circuits explicit USB's delayed readiness. */
	for(unsigned attempt = 0; attempt < 10; attempt++) {
		assert(storage_select("usb:/apps/cavex-recrafted/boot.dol", true, attempt == 9) == (attempt == 9));
		assert(!strcmp(storage_root(), "usb:"));
	}
}

static void retry_plan(void) {
	for(unsigned sd = 0; sd < 2; sd++)
		for(unsigned usb = 0; usb < 2; usb++) {
			assert(storage_retry_mounts("sd:/boot.dol", sd, usb, false)
				   == (sd ? STORAGE_MOUNT_NONE : STORAGE_MOUNT_SD));
			assert(storage_retry_mounts("usb:/boot.dol", sd, usb, false)
				   == (usb ? STORAGE_MOUNT_NONE : STORAGE_MOUNT_USB));
			const char* fallback[] = {NULL, "", "boot.dol",
									  "/apps/cavex-recrafted/boot.dol", "fat:/boot.dol"};
			for(unsigned i = 0; i < sizeof(fallback) / sizeof(fallback[0]); i++)
				assert(storage_retry_mounts(fallback[i], sd, usb, false)
					   == (sd || usb ? STORAGE_MOUNT_NONE :
									   STORAGE_MOUNT_SD | STORAGE_MOUNT_USB));
			assert(storage_retry_mounts("usb:/boot.dol", sd, usb, true)
				   == (sd ? STORAGE_MOUNT_NONE : STORAGE_MOUNT_SD));
		}
	/* Mounted SD + slow USB, across two full screens' worth of Retry: SD's
	 * live volume is never replaced. Once USB mounts, neither is touched. */
	unsigned sd_mounts = 0, usb_mounts = 0;
	bool usb_mounted = false;
	for(unsigned attempt = 0; attempt < 30; attempt++) {
		unsigned mounts
			= storage_retry_mounts("usb:/boot.dol", true, usb_mounted, false);
		sd_mounts += (mounts & STORAGE_MOUNT_SD) != 0;
		usb_mounts += (mounts & STORAGE_MOUNT_USB) != 0;
		if(attempt == 24)
			usb_mounted = true;
	}
	assert(sd_mounts == 0 && usb_mounts == 25);
	/* Pretend USB can retry missing SD, then keep the alias's volume stable
	 * even while the USB alias is not yet registered/ready. */
	bool sd_mounted = false;
	for(unsigned attempt = 0; attempt < 30; attempt++) {
		unsigned mounts
			= storage_retry_mounts("usb:/boot.dol", sd_mounted, false, true);
		assert(mounts == (attempt < 3 ? STORAGE_MOUNT_SD : STORAGE_MOUNT_NONE));
		if(attempt == 2)
			sd_mounted = true;
	}
}

static void launch_directories(void) {
	for(unsigned usb = 0; usb < 2; usb++) {
		assert(
			storage_select(usb ? "usb:/boot.dol" : "sd:/boot.dol", true, true));
		const char* launches[] = {NULL,
								  "",
								  "boot.dol",
								  "/boot.dol",
								  "fat:/apps/cavex-recrafted/boot.dol",
								  "/apps/cavex-recrafted/boot.dol",
								  "apps/cavex-recrafted/boot.dol",
								  "/apps/boot.dol",
								  "apps/boot.dol"};
		const char* suffixes[]
			= {"/",			  "/",			 "/",	  "/",	  "/",
			   "/apps/cavex-recrafted", "/apps/cavex-recrafted", "/apps", "/apps"};
		char buffer[64], expected[64], explicit_path[64];
		for(unsigned i = 0; i < sizeof(launches) / sizeof(launches[0]); i++) {
			snprintf(expected, sizeof(expected), "%s%s", storage_root(),
					 suffixes[i]);
			memset(buffer, 'X', sizeof(buffer));
			assert(storage_launch_directory(launches[i], buffer,
											strlen(expected) + 1));
			assert(!strcmp(buffer, expected));
			assert(buffer[strlen(expected) + 1] == 'X');
			memset(buffer, 'X', sizeof(buffer));
			assert(!storage_launch_directory(launches[i], buffer,
											 strlen(expected)));
			for(unsigned j = 0; j < sizeof(buffer); j++)
				assert(buffer[j] == 'X');
		}
		snprintf(explicit_path, sizeof(explicit_path), "%s/apps/cavex-recrafted/boot.dol",
				 storage_root());
		snprintf(expected, sizeof(expected), "%s/apps/cavex-recrafted", storage_root());
		assert(storage_launch_directory(explicit_path, buffer, sizeof(buffer)));
		assert(!strcmp(buffer, expected));
		snprintf(explicit_path, sizeof(explicit_path), "%s/boot.dol",
				 storage_root());
		snprintf(expected, sizeof(expected), "%s/", storage_root());
		assert(storage_launch_directory(explicit_path, buffer, sizeof(buffer)));
		assert(!strcmp(buffer, expected));
		assert(!storage_launch_directory(usb ? "sd:/apps/cavex-recrafted/boot.dol" :
											   "usb:/apps/cavex-recrafted/boot.dol",
										 buffer, sizeof(buffer)));
		assert(!storage_launch_directory("boot.dol", NULL, sizeof(buffer)));
		assert(!storage_launch_directory("boot.dol", buffer, 0));
		char long_path[1100];
		memset(long_path, 'a', sizeof(long_path));
		memcpy(long_path + sizeof(long_path) - sizeof("/boot.dol"), "/boot.dol",
			   sizeof("/boot.dol"));
		assert(!storage_launch_directory(long_path, buffer, sizeof(buffer)));
	}
}

static unsigned chdir_calls;
static bool home_ready[2];
static int chdir_error = ENOENT;
static int fake_chdir(const char* directory) {
    chdir_calls++;
    assert(!strcmp(directory, storage_home()));
    if(home_ready[!strcmp(storage_root(), "usb:")]) return 0;
    errno = chdir_error; return -1;
}
static void launch_directory_fallback(void) {
    for(unsigned usb = 0; usb < 2; usb++) {
        assert(storage_select(usb ? "usb:/boot.dol" : "sd:/boot.dol", true, true));
        for(unsigned ready = 0; ready < 2; ready++) {
            chdir_calls = 0; home_ready[0] = home_ready[1] = ready;
            assert(storage_enter_launch_directory(usb ? "usb:/boot.dol" : "sd:/boot.dol", fake_chdir) == (bool)ready);
            assert(chdir_calls == 1); /* Missing install never enters shared root. */
        }
    }
	const char* launches[] = {NULL, "", "boot.dol", "/boot.dol"};
	for(unsigned usb = 0; usb < 2; usb++) {
		for(unsigned i = 0; i < sizeof(launches)/sizeof(launches[0]); i++) {
			/* Make both volumes ready but keep the initial preference for
			 * either device, to exercise fallback in both directions. */
			assert(storage_select(usb ? "usb:/boot.dol" : "sd:/boot.dol", true, true));
			home_ready[usb] = false; home_ready[!usb] = true; chdir_calls = 0;
			assert(storage_enter_launch_directory(launches[i], fake_chdir));
			assert(chdir_calls == 2 && !strcmp(storage_root(), usb ? "sd:" : "usb:"));
			assert(!strncmp(storage_home(), storage_root(), strlen(storage_root())));
			assert(storage_select(usb ? "usb:/boot.dol" : "sd:/boot.dol", true, true));
			chdir_calls = 0;
			assert(!storage_enter_launch_directory(usb ? "usb:/boot.dol" : "sd:/boot.dol", fake_chdir));
			assert(chdir_calls == 1 && !strcmp(storage_root(), usb ? "usb:" : "sd:"));
		}
	}
	assert(storage_select(NULL, true, false));
	home_ready[0] = false; home_ready[1] = true; chdir_calls = 0;
	assert(!storage_enter_launch_directory(NULL, fake_chdir)); assert(chdir_calls == 1);
	assert(storage_select(NULL, true, true));
	home_ready[0] = home_ready[1] = false; chdir_calls = 0;
	assert(!storage_enter_launch_directory(NULL, fake_chdir));
	assert(chdir_calls == 2 && !strcmp(storage_root(), "sd:"));
	home_ready[1] = true; chdir_error = EACCES; chdir_calls = 0;
	assert(!storage_enter_launch_directory(NULL, fake_chdir));
	assert(chdir_calls == 1 && errno == EACCES && !strcmp(storage_root(), "sd:"));
	chdir_error = ENOENT;
	puts("PASS missing-install fallback in both directions; explicit/unmounted devices stay isolated");
}

static void paths(void) {
	for(unsigned usb = 0; usb < 2; usb++) {
		assert(storage_select(usb ? "usb:/boot.dol" : "sd:/boot.dol", true, true));
		char expected[64], buffer[64], exact[64];
		snprintf(expected, sizeof(expected), "%s/assets", storage_home());
		memset(buffer, 'X', sizeof(buffer));
		assert(path_from_root("assets", buffer, strlen(expected) + 1) == buffer);
		assert(!strcmp(buffer, expected));
		assert(buffer[strlen(expected) + 1] == 'X');
		memset(exact, 'X', sizeof(exact));
		assert(!path_from_root("assets", exact, strlen(expected)));
		for(unsigned i = 0; i < sizeof(exact); i++) assert(exact[i] == 'X');
		assert(!path_from_root("assets", buffer, 0));
		assert(!path_from_root(NULL, buffer, sizeof(buffer)));
		assert(!path_from_root("assets", NULL, sizeof(buffer)));
		assert(path_from_root(expected, buffer, strlen(expected) + 1) == expected);
        assert(!path_from_root(expected, buffer, strlen(expected)));
		const char* absolute = "/assets";
		assert(!path_from_root(absolute, buffer, sizeof(buffer)));
        assert(!path_from_root("../saves", buffer, sizeof(buffer)));
        assert(!path_from_root("texturepacks/../../cavex", buffer, sizeof(buffer)));
        assert(!path_from_root("texturepacks\\x", buffer, sizeof(buffer)));
		snprintf(expected, sizeof(expected), "%s/", storage_home());
		assert(!strcmp(path_from_root("", buffer, sizeof(buffer)), expected));
		const char* invalid[] = {"fat:/x", "usb:x", "sd:x", "x:y", "a/b:c", "sd:/usb:/x", "usb:/sd:/x", "sd://x", "usb://x"};
		for(unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); i++)
			assert(!path_from_root(invalid[i], buffer, sizeof(buffer)));
		assert(!path_from_root(usb ? "sd:/x" : "usb:/x", buffer, sizeof(buffer)));
		snprintf(expected, sizeof(expected), "%s/texturepacks/test", storage_home());
		assert(texturepacks_value_eq("texturepacks/test", expected));
		assert(!texturepacks_value_eq("sd:/texturepacks/test", "usb:/apps/cavex-recrafted/texturepacks/test"));
		assert(!texturepacks_value_eq("texturepacks/test", usb ? "sd:/texturepacks/test" : "usb:/apps/cavex-recrafted/texturepacks/test"));
		assert(!texturepacks_value_eq("assets", "usb://assets"));
		assert(!texturepacks_value_eq("assets", "sd://assets"));
		char long_pack[700], anchored[800];
		memset(long_pack, 'p', sizeof(long_pack) - 1); long_pack[sizeof(long_pack) - 1] = 0;
		snprintf(anchored, sizeof(anchored), "%s/%s", storage_home(), long_pack);
		assert(texturepacks_value_eq(long_pack, anchored));
		anchored[strlen(anchored)-1] = 'q';
		assert(!texturepacks_value_eq(long_pack, anchored));
		for(int i = 0; i < STORAGE_FILE_COUNT; i++) {
			assert(!strncmp(storage_file(i), storage_home(), strlen(storage_home())));
			assert(storage_file(i) == storage_file(i));
		}
	}
}

static void config_paths(void) {
	struct config c = {0};
	c.root = json_parse_string("{\"paths\":{\"worlds\":\"sd:/saves\",\"texturepack\":\"texturepacks/test\"},\"example\":\"sd:/untouched\"}");
	assert(c.root);
	assert(storage_select("usb:/apps/cavex-recrafted/boot.dol", true, true));
#ifdef PLATFORM_WII
	assert(!strcmp(config_read_string(&c, "paths.worlds", "saves"), "saves"));
	config_set_string(&c, "paths.worlds", "");
	assert(!strcmp(config_read_string(&c, "paths.worlds", "saves"), "saves"));
	assert(!strcmp(config_read_path(&c, "paths.worlds", "saves"), "usb:/apps/cavex-recrafted/saves"));
	assert(!strcmp(config_read_path(&c, "paths.texturepack", "assets"), "usb:/apps/cavex-recrafted/texturepacks/test"));
	config_set_string(&c, "paths.worlds", "usb:/apps/cavex-recrafted/saves");
	assert(!strcmp(config_read_string(&c, "paths.worlds", "saves"), "usb:/apps/cavex-recrafted/saves"));
	config_set_string(&c, "paths.worlds", "usb:saves");
	assert(!strcmp(config_read_string(&c, "paths.worlds", "saves"), "saves"));
	char long_pack[300];
	memset(long_pack, 'p', sizeof(long_pack) - 1);
	long_pack[sizeof(long_pack) - 1] = '\0';
	config_set_string(&c, "paths.texturepack", long_pack);
	config_set_string(&c, "paths.audiopack", "sd:/foreign");
	const char* legacy = config_read_string(&c, "paths.texturepack", "assets");
	const char* audio = config_read_path(&c, "paths.audiopack", legacy);
	assert(audio && !strcmp(audio, "usb:/apps/cavex-recrafted/assets"));
#else
	/* PC raw strings/path resolution stay byte-for-byte unchanged. */
	assert(!strcmp(config_read_string(&c, "paths.worlds", "saves"), "sd:/saves"));
	assert(!strcmp(config_read_path(&c, "paths.worlds", "saves"), "sd:/saves"));
	assert(!strcmp(config_read_path(&c, "paths.texturepack", "assets"), "texturepacks/test"));
#endif
	assert(!strcmp(config_read_string(&c, "example", "?"), "sd:/untouched"));
	assert(!strcmp(storage_message("SD message", "USB message"), "USB message"));
	config_destroy(&c);
	storage_select("sd:/boot.dol", true, false);
}

int main(void) {
	selection();
	retry_plan();
	launch_directories();
	launch_directory_fallback();
	paths();
	config_paths();
	puts("PASS storage: root matrix, missing-device retry/alias stability, "
		 "launch dirname/bounds/root fallback, delayed USB, bounds, pack equality, "
		 "diagnostic paths, config/PC policy");
	return 0;
}
