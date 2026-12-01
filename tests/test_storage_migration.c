#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <utime.h>
#include <zlib.h>
#include "platform/storage_migrate.h"
#include "platform/beta_import_internal.h"
#include "game/achievements/achievements_persist.h"
#include "parson/parson.h"
#include "support/test_fixture_dir.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static char root[256], home[512];
static bool checked_migrate(const char* root_path, const char* home_path, const char* build,
    struct storage_migration* result, FILE* progress) {
    bool ok = storage_migrate(root_path, home_path, build, result, progress);
    if(!ok) fprintf(stderr, "migration failed: error=%d path=%s\n", result->error, result->path);
    return ok;
}
static void put(const char* relative, const void* data, size_t length) {
	char path[1024]; snprintf(path, sizeof(path), "%s/%s", root, relative);
	char* slash = strrchr(path, '/'); *slash = 0;
	bool made = bi_mkdirs(path);
	if(!made) {
#ifdef _WIN32
		char absolute[2048];
		const char* full = _fullpath(absolute,path,sizeof(absolute));
		fprintf(stderr,"fixture mkdir failed errno=%d chars=%zu path=%s\n",errno,
			full ? strlen(full) : strlen(path),full ? full : path);
#else
		fprintf(stderr,"fixture mkdir failed errno=%d path=%s\n",errno,path);
#endif
	}
	assert(made); *slash = '/';
	FILE* f = fopen(path, "wb"); assert(f); assert(fwrite(data, 1, length, f) == length); assert(!fclose(f));
}
static void text(const char* path, const char* value) { put(path, value, strlen(value)); }
static int present(const char* relative) {
	char path[1024]; struct stat st; snprintf(path, sizeof(path), "%s/%s", root, relative); return !stat(path, &st);
}
static void unchanged(const char* relative, const char* expected) {
	char path[1024]; snprintf(path, sizeof(path), "%s/%s", root, relative);
	size_t length = strlen(expected); char* data = malloc(length + 1); assert(data);
	FILE* f = fopen(path, "rb"); assert(f); size_t n = fread(data, 1, length + 1, f);
	assert(!ferror(f)); assert(!fclose(f));
	assert(n == length && !memcmp(data, expected, n)); free(data);
}
static void fresh(void) {
	test_fixture_rm_rf(root); assert(bi_mkdirs(home)); storage_migrate_test_cut_after(0);
	storage_migrate_test_cleanup_error(0);
	storage_migrate_test_shipped_world(NULL);
	storage_migrate_test_lookup_error(NULL);
}
static void world(const char* parent, int version) {
	/* Small valid gzipped NBT: root compound / Data / our int provenance. */
	unsigned char nbt[] = {10,0,0,10,0,4,'D','a','t','a',3,0,18,
		'C','a','v','e','W','i','i','S','a','v','e','V','e','r','s','i','o','n',0,0,0,0,0,0};
	nbt[sizeof(nbt)-3] = (unsigned char)version;
	char rel[512], path[1024]; snprintf(rel,sizeof(rel),"%s/level.dat",parent);
	snprintf(path,sizeof(path),"%s/%s",root,parent); assert(bi_mkdirs(path));
	snprintf(path,sizeof(path),"%s/%s",root,rel);
	gzFile f = gzopen(path, "wb"); assert(f); assert(gzwrite(f, nbt, sizeof(nbt)) == sizeof(nbt)); assert(gzclose(f) == Z_OK);
	snprintf(rel,sizeof(rel),"%s/quarantine/0/c.0.0.1.bin",parent); text(rel,"quarantine-byte-image");
}
static const char* config = "{\"controls\":{\"wiimote_ir_look\":0},\"sim\":{\"scheduled_tick_budget\":128},\"lod\":{\"far_storage\":\"voxel\",\"far_mode\":\"terrain\",\"far_view_distance\":6},\"paths\":{\"worlds\":\"saves\"}}";
static void fixtures(void) {
	text("apps/CavEX/config.json",config);
	world("saves/ours", 5); world("saves/upstream", 0);
    world("saves/future", 6); text("saves/corrupt/level.dat","not gzip CaveWiiSaveVersion 5");
	text("texturepacks/owned/terrain.png","test");
	text("texturepacks/owned/.cavewii-pack.json", "{\"schema_version\":1,\"files\":[{\"path\":\"terrain.png\",\"size\":4,\"sha256\":\"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08\"}]}");
	text("texturepacks/forged/.cavewii-pack.json", "{\"schema_version\":1,\"files\":[{\"path\":\"../owned/terrain.png\",\"size\":4,\"sha256\":\"bad\"}]}");
	const char* stats="cwstats 1\nprofile player1\nsaved 1\ns 1100 2 0\n";
	char buf[512]; snprintf(buf,sizeof(buf),"%send 1 %08x\n",stats,(unsigned)crc32(0,(Bytef*)stats,strlen(stats)));
	text("stats/player1.cwstats",buf); text("stats/player2.cwstats","cwstats 1\nprofile player2\nend 0 bad\n");
    const char* duplicate="cwstats 1\nprofile player3\nprofile player3\nsaved 1\n";
    snprintf(buf,sizeof(buf),"%send 0 %08x\n",duplicate,(unsigned)crc32(0,(Bytef*)duplicate,strlen(duplicate)));
    text("stats/player3.cwstats",buf);

	text("assets/terrain.png","upstream-assets"); text("beta/b1.7.3.jar","not-ownership");
}
static void check_migrated(void) {
	assert(present("apps/cavex-recrafted/config.json"));
	assert(present("apps/cavex-recrafted/saves/ours/quarantine/0/c.0.0.1.bin"));
	assert(!present("apps/cavex-recrafted/saves/upstream"));
    assert(!present("apps/cavex-recrafted/saves/future"));
    assert(!present("apps/cavex-recrafted/saves/corrupt"));
	assert(present("apps/cavex-recrafted/texturepacks/owned/terrain.png"));
	assert(!present("apps/cavex-recrafted/texturepacks/forged"));
	assert(present("apps/cavex-recrafted/stats/player1.cwstats"));
	assert(!present("apps/cavex-recrafted/stats/player2.cwstats"));
    assert(!present("apps/cavex-recrafted/stats/player3.cwstats"));
	assert(!present("apps/cavex-recrafted/assets")); assert(!present("apps/cavex-recrafted/beta"));
	unchanged("apps/CavEX/config.json",config); unchanged("assets/terrain.png","upstream-assets");
	unchanged("saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
}
static unsigned progress_updates, progress_mid_copy, progress_finished;
static unsigned long long progress_last;
static void migration_progress(const struct storage_migration_progress* p, void* user) {
    assert(user == &progress_updates);
    assert(p->item_index >= 1 && p->item_index <= p->item_total);
    assert(p->item_total == 2);
    char text[256];
    storage_migration_format_progress(text, sizeof(text), p);
    assert(strstr(text, "of 2") && strstr(text, "bytes"));
    progress_updates++;
    if(!strcmp(p->item, "progress-world")) {
        assert(p->copied_bytes >= progress_last && p->copied_bytes <= p->total_bytes);
        progress_last = p->copied_bytes;
        if(p->copied_bytes && p->copied_bytes < p->total_bytes) {
            progress_mid_copy++;
            assert(!present("apps/cavex-recrafted/saves/progress-world"));
        }
        if(p->total_bytes && p->copied_bytes == p->total_bytes) progress_finished++;
    }
    errno = EDOM; /* Observers must not change migration error handling. */
}
static void second_boot(struct storage_migration* r) {
	FILE* progress = tmpfile(); assert(progress);
	/* Any copy boundary or legacy inventory on this boot is a regression. */
	storage_migrate_test_cut_after(1);
	assert(checked_migrate(root,home,"second-build",r,progress));
	assert(!r->copied && !r->notice_pending);
	assert(ftell(progress) == 0); assert(!fclose(progress));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-0"));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-1"));
	storage_migrate_test_cut_after(0);
}
static bool receipt_has(const char* prefix) {
	char path[1024], line[1536];
	snprintf(path,sizeof(path),"%s/.migration-v1/complete.txt",home);
	FILE* f = fopen(path,"rb"); assert(f); bool found = false;
	while(fgets(line,sizeof(line),f)) if(!strncmp(line,prefix,strlen(prefix))) found = true;
	assert(!ferror(f)); assert(!fclose(f)); return found;
}
static char* receipt_bytes_raw(void) {
	char path[1024]; snprintf(path,sizeof(path),"%s/.migration-v1/complete.txt",home);
	FILE* f = fopen(path,"rb"); assert(f);
	assert(!fseek(f,0,SEEK_END)); long length = ftell(f); assert(length >= 0);
	rewind(f); char* bytes = malloc((size_t)length + 1); assert(bytes);
	assert(fread(bytes,1,(size_t)length,f) == (size_t)length);
	assert(!ferror(f)); assert(!fclose(f)); bytes[length] = 0; return bytes;
}
/* MIGRATESPEED: the receipt without its one "timing" line (wall-clock
 * milliseconds, different on every run); every other byte is compared. */
static char* receipt_bytes(void) {
	char* bytes = receipt_bytes_raw();
	char* line = strstr(bytes, "\ntiming ");
	if(line) {
		char* end = strchr(++line, '\n'); assert(end);
		memmove(line, end + 1, strlen(end + 1) + 1);
	}
	assert(!strstr(bytes, "\ntiming "));
	return bytes;
}
static void tutorial_progress(const struct storage_migration_progress* p, void* user) {
	(void)p; (*(unsigned*)user)++;
}
static void legacy_tutorial(void) {
	const char* sources[] = {"saves/CavEX Tutorial", "apps/CavEX/saves/CavEX Tutorial",
		"apps/CaveWii_v2/saves/CavEX Tutorial"};
	for(unsigned i = 0; i < 3; i++) {
		fresh(); world(sources[i],5);
		struct storage_migration r;
		assert(checked_migrate(root,home,"tutorial-order",&r,NULL));
		assert(r.copied == 1 && !r.conflicts && !r.skipped);
		char* expected = receipt_bytes();
		for(unsigned observer = 0; observer < 2; observer++) {
			fresh(); world(sources[i],5);
			world("apps/cavex-recrafted/templates/CavEX Tutorial",0);
			text("apps/cavex-recrafted/templates/CavEX Tutorial/template-only","different shipped tree");
			unsigned updates = 0;
			assert(storage_migrate_with_progress(root,home,"tutorial-order",&r,NULL,
				observer ? tutorial_progress : NULL,&updates));
			assert(r.copied == 1 && !r.conflicts && !r.skipped);
			assert(!observer || updates);
			char* actual = receipt_bytes(); assert(!strcmp(expected,actual)); free(actual);
			assert(!present("apps/cavex-recrafted/saves/CavEX Tutorial/template-only"));
		}
		free(expected);
	}
	puts("PASS legacy tutorial wins over template: three source layouts, observer on/off, byte-identical receipts");
}
static void legacy_config_paths(void) {
	const char* legacy = "{\"sim\":{\"scheduled_tick_budget\":128},\"lod\":{\"far_mode\":\"terrain\",\"far_view_distance\":6},\"paths\":{\"worlds\":\"sd:/apps/CaveWii_v2/saves\",\"texturepack\":\"texturepacks/beta-1.7.3\",\"audiopack\":\"sd:/texturepacks/beta-1.7.3\"}}";
	for(unsigned with_pack = 0; with_pack < 2; with_pack++) {
	 for(int cut = 0; cut < 80; cut++) {
		fresh(); fixtures();
		text("apps/CavEX/config.json", legacy);
		if(with_pack) {
			text("texturepacks/beta-1.7.3/terrain.png", "test");
			text("texturepacks/beta-1.7.3/.cavewii-pack.json", "{\"schema_version\":1,\"files\":[{\"path\":\"terrain.png\",\"size\":4,\"sha256\":\"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08\"}]}");
		}
		struct storage_migration r;
		storage_migrate_test_cut_after(cut);
		bool completed = storage_migrate(root,home,"hangfix",&r,NULL);
		if(!completed) {
			assert(r.error == EINTR);
			storage_migrate_test_cut_after(0);
			assert(checked_migrate(root,home,"hangfix-restart",&r,NULL));
		}
		char path[1024]; snprintf(path,sizeof(path),"%s/config.json",home);
		JSON_Value* v = json_parse_file(path); assert(v);
		JSON_Object* o = json_object(v);
		assert(!strcmp(json_object_dotget_string(o,"paths.worlds"),"saves"));
		const char* pack = with_pack ? "texturepacks/beta-1.7.3" : "assets";
		assert(!strcmp(json_object_dotget_string(o,"paths.texturepack"),pack));
		assert(!strcmp(json_object_dotget_string(o,"paths.audiopack"),pack));
		json_value_free(v);
		assert(receipt_has("rewrite paths.worlds "));
		assert(receipt_has("rewrite paths.audiopack "));
		assert(with_pack || receipt_has("rewrite paths.texturepack "));
		unchanged("apps/CavEX/config.json",legacy);
		assert(checked_migrate(root,home,"hangfix-second",&r,NULL));
		assert(!r.copied && !r.conflicts);
		if(cut && completed) { assert(cut > 10); break; }
		assert(cut < 79);
	 }
	}
	puts("PASS exact Wii hang config: relative migrated paths/defaults, receipt rewrites, originals byte-intact");
	char oversized[4096]; memset(oversized,'p',sizeof(oversized)-1);
	oversized[12] = '\n'; oversized[sizeof(oversized)-1] = 0;
	const char* variants[] = {"usb:/apps/CavEX/texturepacks/owned",
		"usb:/apps/CaveWii_v2/texturepacks/owned", "sd:/texturepacks/forged",
		"sd:/foreign/texturepacks/owned", "texturepacks/../stats", oversized};
	for(unsigned i = 0; i < sizeof(variants)/sizeof(variants[0]); i++) {
		fresh(); fixtures();
		JSON_Value* v = json_parse_string(config); JSON_Object* o = json_object(v);
		json_object_dotset_string(o,"paths.worlds","usb:/apps/CavEX/saves");
		json_object_dotset_string(o,"paths.texturepack",variants[i]);
		json_object_dotset_string(o,"paths.audiopack",variants[i]);
		char* original = json_serialize_to_string_pretty(v); assert(original);
		text("apps/CavEX/config.json",original); json_value_free(v);
		struct storage_migration r;
		assert(checked_migrate(root,home,"path-variants",&r,NULL));
		char path[1024]; snprintf(path,sizeof(path),"%s/config.json",home);
		v = json_parse_file(path); o = json_object(v); assert(o);
		/* SNDSTICK r3: a folder the old config SELECTED moves whatever its
		 * manifest says (forged's is broken), so that choice follows it.
		 * SNDSTICK r4: a "usb:/" pack choice is on the OTHER device (the
		 * fixture root stands for SD). Its prefix is no longer stripped and
		 * answered by the SD pack of the same name: the choice falls back
		 * and the one-time note says so. Old worlds still resolve to saves. */
		const char* expected = i == 2 ? "texturepacks/forged" : "assets";
		assert(!strcmp(json_object_dotget_string(o,"paths.worlds"),"saves"));
		assert(!strcmp(json_object_dotget_string(o,"paths.texturepack"),expected));
		assert(!strcmp(json_object_dotget_string(o,"paths.audiopack"),expected));
		assert(r.choice_deferred == (i < 2) && receipt_has("deferred pack-choice ") == (i < 2));
		/* The verified SD pack itself still moves; it is just not the choice. */
		assert(present("apps/cavex-recrafted/texturepacks/owned/terrain.png"));
		json_value_free(v); unchanged("apps/CavEX/config.json",original);
		json_free_serialized_string(original);
		assert(checked_migrate(root,home,"path-variants-second",&r,NULL));
	}
	puts("PASS other-device (usb:) pack choices deferred with a note, excluded/foreign/traversal/oversized paths, single-line durable receipts");
}
static void config_precedence(const char* fixture_dir) {
	const char* names[] = {"config-0.1.0.json", "config-0.1.1.json",
		"release-config-0.1.0.json", "release-config-0.1.0-initial.json"};
	for(unsigned v = 0; v < sizeof(names)/sizeof(names[0]); v++) {
		char path[1024], bytes[8192], crlf[16384];
		snprintf(path,sizeof(path),"%s/%s",fixture_dir,names[v]);
		FILE* f = fopen(path,"rb"); assert(f);
		size_t n = fread(bytes,1,sizeof(bytes),f); assert(feof(f) && !ferror(f)); assert(!fclose(f));
		for(unsigned windows = 0; windows < 2; windows++) {
			size_t length = 0;
			for(size_t j = 0; j < n; j++) {
				if(windows && bytes[j] == '\n') crlf[length++] = '\r';
				crlf[length++] = bytes[j];
			}
			for(unsigned app_default = 0; app_default < 2; app_default++) {
				for(unsigned creation_order = 0; creation_order < 2; creation_order++) {
					fresh();
					const char* untouched = app_default ? "apps/CavEX/config.json" : "config.json";
					const char* edited = app_default ? "config.json" : "apps/CavEX/config.json";
					if(creation_order) text(edited,config);
					put(untouched,crlf,length);
					if(!creation_order) text(edited,config);
					struct storage_migration r;
					assert(checked_migrate(root,home,"default-build",&r,NULL));
					assert(r.copied == 1 && !r.conflicts);
					assert(receipt_has("superseded default ") && !receipt_has("conflict "));
					unchanged("apps/cavex-recrafted/config.json",config); unchanged(edited,config);
					/* The source default remains byte-exact too. */
					char source[1024], actual[16384]; snprintf(source,sizeof(source),"%s/%s",root,untouched);
					f = fopen(source,"rb"); assert(f);
					size_t got = fread(actual,1,sizeof(actual),f); assert(!ferror(f)); assert(!fclose(f));
					assert(got == length && !memcmp(actual,crlf,length));
				}
			}
		}
	}
	puts("PASS app/root defaults superseded in both source/creation orders, 0.1.x LF/CRLF byte fixtures");
}
/* ---- UPGFIX (maintainer rulings 2026-11-17) ------------------------------ */
static char usb[400]; /* the other storage device: a folder no legacy scan enters */
static void played_world(const char* parent, long long last_played, const char* progress) {
	/* Data { CaveWiiSaveVersion = 5, LastPlayed = last_played } */
	unsigned char nbt[] = {10,0,0,10,0,4,'D','a','t','a',3,0,18,
		'C','a','v','e','W','i','i','S','a','v','e','V','e','r','s','i','o','n',0,0,0,5,
		4,0,10,'L','a','s','t','P','l','a','y','e','d',0,0,0,0,0,0,0,0,0,0};
	for(unsigned i = 0; i < 8; i++)
		nbt[sizeof(nbt)-3-i] = (unsigned char)((unsigned long long)last_played >> (8*i));
	char rel[512], path[1024];
	snprintf(path,sizeof(path),"%s/%s",root,parent); assert(bi_mkdirs(path));
	snprintf(path,sizeof(path),"%s/%s/level.dat",root,parent);
	gzFile f = gzopen(path,"wb"); assert(f);
	assert(gzwrite(f,nbt,sizeof(nbt)) == sizeof(nbt)); assert(gzclose(f) == Z_OK);
	snprintf(rel,sizeof(rel),"%s/region/r.0.0.mcr",parent); text(rel,progress);
}
static void file_time(const char* relative, long offset) {
	char path[1024]; snprintf(path,sizeof(path),"%s/%s",root,relative);
	struct utimbuf t; t.actime = t.modtime = time(NULL) + offset;
	assert(!utime(path,&t));
}
static bool devices(struct storage_migration* r, bool with_usb) {
	bool ok = storage_migrate_devices(root,home,with_usb ? usb : NULL,"upgfix",r,NULL,NULL,NULL);
	if(!ok) fprintf(stderr,"migration failed: error=%d path=%s\n",r->error,r->path);
	return ok;
}
/* A cut must never leave a half-copied world where the world list looks. */
static void no_half_world(const char* name, const char* expected) {
	char rel[512], path[1024], data[64] = {0};
	snprintf(rel,sizeof(rel),"apps/cavex-recrafted/saves/%s",name);
	if(!present(rel)) return;
	snprintf(rel,sizeof(rel),"apps/cavex-recrafted/saves/%s/level.dat",name); assert(present(rel));
	snprintf(path,sizeof(path),"%s/apps/cavex-recrafted/saves/%s/region/r.0.0.mcr",root,name);
	FILE* f = fopen(path,"rb"); assert(f);
	size_t n = fread(data,1,sizeof(data)-1,f); assert(!fclose(f)); data[n] = 0;
	assert(!strcmp(data,expected));
}
static void file_sha256(const char* relative, char hex[65], unsigned long long* size) {
	char path[1024]; static unsigned char buf[4096]; unsigned char d[32]; size_t n;
	snprintf(path,sizeof(path),"%s/%s",root,relative);
	FILE* f = fopen(path,"rb"); assert(f);
	bi_sha256 sha; bi_sha256_init(&sha); *size = 0;
	while((n = fread(buf,1,sizeof(buf),f))) { bi_sha256_update(&sha,buf,n); *size += n; }
	assert(!ferror(f)); assert(!fclose(f)); bi_sha256_final(&sha,d);
	for(unsigned i = 0; i < 32; i++) snprintf(hex + i*2,3,"%02x",(unsigned)d[i]);
}
/* The copier's own inventory text of a played_world() folder, hashed: the
 * identity a shipped tutorial is recognised by (level.dat + one region file,
 * exactly the layout of the 0.1.0 and 0.1.1 release trees). */
static const char* shipped_identity(const char* parent) {
	static char hex[65]; char level[65], region[65], rel[512], text[512];
	unsigned long long level_size, region_size; unsigned char d[32];
	snprintf(rel,sizeof(rel),"%s/level.dat",parent); file_sha256(rel,level,&level_size);
	snprintf(rel,sizeof(rel),"%s/region/r.0.0.mcr",parent); file_sha256(rel,region,&region_size);
	int n = snprintf(text,sizeof(text),"D \nF %llu %s level.dat\nD region\nF %llu %s region/r.0.0.mcr\n",
		level_size,level,region_size,region);
	assert(n > 0 && (size_t)n < sizeof(text));
	bi_sha256 sha; bi_sha256_init(&sha); bi_sha256_update(&sha,text,(size_t)n); bi_sha256_final(&sha,d);
	for(unsigned i = 0; i < 32; i++) snprintf(hex + i*2,3,"%02x",(unsigned)d[i]);
	return hex;
}
/* Make a file there but unreadable, as a busy or failing device does. */
#ifdef _WIN32
static HANDLE denied = INVALID_HANDLE_VALUE;
static bool deny_reads(const char* relative) {
	char path[1024]; snprintf(path,sizeof(path),"%s/%s",root,relative);
	denied = CreateFileA(path,GENERIC_READ,0,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
	return denied != INVALID_HANDLE_VALUE;
}
static void allow_reads(const char* relative) { (void)relative; assert(CloseHandle(denied)); }
#else
static bool deny_reads(const char* relative) {
	char path[1024]; snprintf(path,sizeof(path),"%s/%s",root,relative);
	if(chmod(path,0)) return false;
	FILE* f = fopen(path,"rb"); if(!f) return true;
	fclose(f); chmod(path,0644); return false; /* root reads anything: skip */
}
static void allow_reads(const char* relative) {
	char path[1024]; snprintf(path,sizeof(path),"%s/%s",root,relative); assert(!chmod(path,0644));
}
#endif
static void upgfix_played_copy(void) {
	struct storage_migration r;
	/* Ruling 1. Both public zips ship the tutorial at the card root AND in
	 * apps/CavEX; Homebrew Channel players played the second one. */
	const char* places[] = {"saves/CavEX Tutorial", "apps/CavEX/saves/CavEX Tutorial"};
	for(unsigned played = 0; played < 2; played++) {
		fresh();
		played_world(places[played],1790000000000LL,"played tutorial");
		played_world(places[!played],0,"shipped tutorial");
		/* P2a: only a byte-for-byte shipped tutorial may stay behind. */
		storage_migrate_test_shipped_world(shipped_identity(places[!played]));
		assert(devices(&r,false));
		assert(r.copied == 1 && !r.conflicts && !r.worlds_left && !r.left_pending);
		unchanged("apps/cavex-recrafted/saves/CavEX Tutorial/region/r.0.0.mcr","played tutorial");
		assert(!present("apps/cavex-recrafted/saves/CavEX Tutorial (other copy)"));
		assert(receipt_has("superseded shipped "));
		char rel[256];
		snprintf(rel,sizeof(rel),"%s/region/r.0.0.mcr",places[played]); unchanged(rel,"played tutorial");
		snprintf(rel,sizeof(rel),"%s/region/r.0.0.mcr",places[!played]); unchanged(rel,"shipped tutorial");
	}
	puts("PASS UPGFIX 1: tutorial in both old places, played copy first or second -> the played one moves, untouched shipped copy stays put");
	/* Both copies played and different: the later one keeps the name and the
	 * other is published beside it. Nothing is a conflict, nothing is hidden. */
	for(unsigned later = 0; later < 2; later++) {
		fresh();
		played_world("saves/Home",later ? 100 : 200,"root copy");
		played_world("apps/CavEX/saves/Home",later ? 200 : 100,"app copy");
		assert(devices(&r,false));
		assert(r.copied == 2 && !r.conflicts && !r.worlds_left);
		unchanged("apps/cavex-recrafted/saves/Home/region/r.0.0.mcr",later ? "app copy" : "root copy");
		unchanged("apps/cavex-recrafted/saves/Home (other copy)/region/r.0.0.mcr",later ? "root copy" : "app copy");
		assert(receipt_has("other-copy "));
		unchanged("saves/Home/region/r.0.0.mcr","root copy");
		unchanged("apps/CavEX/saves/Home/region/r.0.0.mcr","app copy");
		assert(storage_migration_notice_shown(home)); second_boot(&r);
	}
	/* LastPlayed ties: newest file time decides, then size. */
	fresh();
	played_world("saves/Tie",7,"root older"); played_world("apps/CavEX/saves/Tie",7,"app newer");
	file_time("saves/Tie/level.dat",-9000); file_time("saves/Tie/region/r.0.0.mcr",-9000);
	file_time("apps/CavEX/saves/Tie/level.dat",-9000);
	file_time("apps/CavEX/saves/Tie/region/r.0.0.mcr",-60);
	assert(devices(&r,false)); assert(r.copied == 2 && !r.conflicts);
	unchanged("apps/cavex-recrafted/saves/Tie/region/r.0.0.mcr","app newer");
	unchanged("apps/cavex-recrafted/saves/Tie (other copy)/region/r.0.0.mcr","root older");
	fresh();
	played_world("saves/Tie",7,"small"); played_world("apps/CavEX/saves/Tie",7,"much larger region file");
	const char* same_time[] = {"saves/Tie/level.dat","saves/Tie/region/r.0.0.mcr",
		"apps/CavEX/saves/Tie/level.dat","apps/CavEX/saves/Tie/region/r.0.0.mcr"};
	for(unsigned i = 0; i < 4; i++) file_time(same_time[i],-9000);
	assert(devices(&r,false)); assert(r.copied == 2 && !r.conflicts);
	unchanged("apps/cavex-recrafted/saves/Tie/region/r.0.0.mcr","much larger region file");
	unchanged("apps/cavex-recrafted/saves/Tie (other copy)/region/r.0.0.mcr","small");
	/* Byte-identical copies stay one world. */
	fresh();
	played_world("saves/Twin",9,"same"); played_world("apps/CavEX/saves/Twin",9,"same");
	assert(devices(&r,false)); assert(r.copied == 1 && !r.conflicts);
	assert(!present("apps/cavex-recrafted/saves/Twin (other copy)")); assert(receipt_has("identical "));
	puts("PASS UPGFIX 1: two played copies -> later LastPlayed keeps the name, the other is beside it; mtime then size break ties; twins coalesce");
	/* R172 P2a: LastPlayed 0 proves nothing (old chunk writes can outlive a
	 * failed first level save). A different copy is published whatever its
	 * LastPlayed; and a tutorial edited by one byte is no longer "shipped". */
	fresh(); played_world("saves/Zero",0,"progress not represented by LastPlayed");
	played_world("apps/CavEX/saves/Zero",100,"different played copy");
	assert(devices(&r,false)); assert(r.copied == 2 && !r.conflicts && !r.worlds_left);
	unchanged("apps/cavex-recrafted/saves/Zero/region/r.0.0.mcr","different played copy");
	unchanged("apps/cavex-recrafted/saves/Zero (other copy)/region/r.0.0.mcr","progress not represented by LastPlayed");
	assert(!receipt_has("superseded "));
	fresh(); played_world("saves/CavEX Tutorial",0,"shipped tutorial");
	storage_migrate_test_shipped_world(shipped_identity("saves/CavEX Tutorial"));
	text("saves/CavEX Tutorial/region/r.0.0.mcr","shipped tutoriaL"); /* one byte of play */
	played_world("apps/CavEX/saves/CavEX Tutorial",100,"played tutorial");
	assert(devices(&r,false)); assert(r.copied == 2 && !r.conflicts);
	unchanged("apps/cavex-recrafted/saves/CavEX Tutorial (other copy)/region/r.0.0.mcr","shipped tutoriaL");
	puts("PASS UPGFIX R172 P2a: a LastPlayed-0 copy that differs is published as (other copy); only a byte-identical shipped tutorial stays behind");
	/* R172 P2b: nine folders already use the (other copy) names. Nothing is
	 * omitted: the copy takes the next free name, and a retry adds nothing. */
	fresh(); played_world("saves/Home",200,"winner"); played_world("apps/CavEX/saves/Home",100,"hidden progress");
	for(unsigned n = 1; n <= 9; n++) {
		char rel[160];
		if(n == 1) snprintf(rel,sizeof(rel),"saves/Home (other copy)");
		else snprintf(rel,sizeof(rel),"saves/Home (other copy %u)",n);
		played_world(rel,300,"separate named world");
	}
	for(unsigned n = 12; n <= 30; n++) {
		char rel[160]; snprintf(rel,sizeof(rel),"apps/CaveWii_v2/saves/Home (other copy %u)",n);
		played_world(rel,300,"far away named world");
	}
	assert(devices(&r,false));
	assert(r.copied == 30 && !r.conflicts && !r.worlds_left && !receipt_has("conflict "));
	unchanged("apps/cavex-recrafted/saves/Home/region/r.0.0.mcr","winner");
	unchanged("apps/cavex-recrafted/saves/Home (other copy 9)/region/r.0.0.mcr","separate named world");
	unchanged("apps/cavex-recrafted/saves/Home (other copy 10)/region/r.0.0.mcr","hidden progress");
	unchanged("apps/CavEX/saves/Home/region/r.0.0.mcr","hidden progress");
	assert(storage_migration_notice_shown(home)); second_boot(&r); assert(!r.conflicts);
	puts("PASS UPGFIX R172 P2b: ten and more taken names -> the other copy takes the next free one, nothing omitted, retry adds nothing");
}
static void both_devices_fixture(void) {
	played_world("saves/SdWorld",10,"sd world");
	played_world("saves/Both",200,"sd both");
	played_world("usbdev/saves/UsbWorld",20,"usb world");
	played_world("usbdev/apps/CavEX/saves/Both",300,"usb both");
	played_world("usbdev/apps/CavEX/saves/CavEX Tutorial",0,"usb shipped tutorial");
	text("usbdev/apps/CavEX/config.json",config);
	text("usbdev/stats/player1.cwstats","not read from the other device");
}
static void both_devices_check(void) {
	unchanged("apps/cavex-recrafted/saves/SdWorld/region/r.0.0.mcr","sd world");
	unchanged("apps/cavex-recrafted/saves/UsbWorld/region/r.0.0.mcr","usb world");
	unchanged("apps/cavex-recrafted/saves/Both/region/r.0.0.mcr","usb both");
	unchanged("apps/cavex-recrafted/saves/Both (other copy)/region/r.0.0.mcr","sd both");
	assert(!present("apps/cavex-recrafted/config.json"));
	assert(!present("apps/cavex-recrafted/stats/player1.cwstats"));
	unchanged("saves/SdWorld/region/r.0.0.mcr","sd world"); unchanged("saves/Both/region/r.0.0.mcr","sd both");
	unchanged("usbdev/saves/UsbWorld/region/r.0.0.mcr","usb world");
	unchanged("usbdev/apps/CavEX/saves/Both/region/r.0.0.mcr","usb both");
	unchanged("usbdev/apps/CavEX/config.json",config);
}
static void upgfix_both_devices(void) {
	struct storage_migration r;
	/* Ruling 2: the first boot reads old worlds on the boot device AND the other one. */
	fresh(); both_devices_fixture();
	assert(devices(&r,true));
	assert(r.copied == 5 && !r.conflicts && !r.worlds_left); both_devices_check();
	unchanged("apps/cavex-recrafted/saves/CavEX Tutorial/region/r.0.0.mcr","usb shipped tutorial");
	assert(receipt_has("scanned-other "));
	assert(!present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	assert(storage_migration_notice_shown(home));
	storage_migrate_test_cut_after(1); /* any copy boundary now is a rescan */
	assert(devices(&r,true)); assert(!r.copied && !r.notice_pending);
	assert(devices(&r,false)); assert(!r.copied && !r.notice_pending);
	storage_migrate_test_cut_after(0);
	assert(!present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	puts("PASS UPGFIX 2: SD and USB both hold worlds -> all move on the first boot, same name on both keeps the later played, worlds only from the other device, one shot");
	/* Power loss at every boundary of that two-device copy: no world is lost,
	 * none is ever half-listed, and the retry ends in the same state. */
	unsigned cuts = 0;
	for(int cut = 1; cut < 80; cut++) {
		fresh(); both_devices_fixture(); storage_migrate_test_cut_after(cut);
		bool ok = storage_migrate_devices(root,home,usb,"upgfix",&r,NULL,NULL,NULL);
		if(ok) break;
		cuts++; storage_migrate_test_cut_after(0);
		no_half_world("SdWorld","sd world"); no_half_world("UsbWorld","usb world");
		no_half_world("Both","usb both"); no_half_world("Both (other copy)","sd both");
		no_half_world("CavEX Tutorial","usb shipped tutorial");
		assert(devices(&r,true)); assert(!r.conflicts); both_devices_check();
		assert(r.notice_pending);
		assert(devices(&r,true)); assert(!r.copied && !r.conflicts);
	}
	assert(cuts > 10);
	printf("PASS UPGFIX power cut mid-copy at %u boundaries (two devices, two copies of one world): nothing lost, nothing half-listed, retry converges\n",cuts);
	/* Smallest safe late-device rule: a device that was not there on the
	 * first boot is read once on the first later boot that finds it. A world
	 * already in home is never replaced or renamed by it. */
	for(int cut = 0; cut < 80; cut++) {
		fresh(); both_devices_fixture();
		assert(devices(&r,false)); assert(r.copied == 2 && !r.conflicts);
		assert(!present("apps/cavex-recrafted/saves/UsbWorld"));
		assert(storage_migration_notice_shown(home));
		text("apps/cavex-recrafted/saves/Both/region/r.0.0.mcr","played in 0.1.2");
		storage_migrate_test_cut_after(cut);
		bool ok = storage_migrate_devices(root,home,usb,"upgfix-late",&r,NULL,NULL,NULL);
		storage_migrate_test_cut_after(0);
		if(!ok) {
			assert(cut && r.error == EINTR);
			no_half_world("UsbWorld","usb world"); no_half_world("Both","played in 0.1.2");
			no_half_world("Both (other copy)","usb both");
			assert(devices(&r,true));
		}
		assert(!r.conflicts && r.notice_pending);
		unchanged("apps/cavex-recrafted/saves/Both/region/r.0.0.mcr","played in 0.1.2");
		unchanged("apps/cavex-recrafted/saves/Both (other copy)/region/r.0.0.mcr","usb both");
		unchanged("apps/cavex-recrafted/saves/UsbWorld/region/r.0.0.mcr","usb world");
		unchanged("apps/cavex-recrafted/saves/SdWorld/region/r.0.0.mcr","sd world");
		unchanged("apps/cavex-recrafted/saves/CavEX Tutorial/region/r.0.0.mcr","usb shipped tutorial");
		assert(present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
		unchanged("usbdev/apps/CavEX/saves/Both/region/r.0.0.mcr","usb both");
		assert(devices(&r,true)); assert(!r.copied && r.notice_pending);
		assert(storage_migration_notice_shown(home));
		storage_migrate_test_cut_after(1);
		assert(devices(&r,true)); assert(!r.copied && !r.notice_pending);
		assert(devices(&r,false)); assert(!r.copied && !r.notice_pending);
		storage_migrate_test_cut_after(0);
		if(cut && ok) { assert(cut > 5); break; }
		assert(cut < 79);
	}
	/* An answered conflict of the first boot is not shown again because an
	 * empty device turns up later; the late receipt counts only its own. */
	fresh(); text("apps/CavEX/config.json",config);
	text("apps/cavex-recrafted/config.json","kept user config"); text("usbdev/readme.txt","no worlds here");
	assert(devices(&r,false)); assert(r.conflicts == 1 && r.notice_pending);
	assert(storage_migration_notice_shown(home));
	for(unsigned boot = 0; boot < 2; boot++) {
		assert(devices(&r,true)); assert(!r.copied && r.conflicts == 1 && !r.notice_pending && !r.left_pending);
		assert(present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	}
	puts("PASS UPGFIX 2: device that appears on a later boot is read once (power cuts included); the world played in 0.1.2 keeps its name and bytes");
}
static void upgfix_read_errors(void) {
	struct storage_migration r;
	/* R172 P1 (Sol's repro): the other device holds a healthy world whose
	 * level.dat cannot be read on this start. That is not a verdict. */
	fresh(); played_world("saves/SdWorld",10,"sd world");
	played_world("usbdev/saves/Flaky",100,"precious progress");
	if(!deny_reads("usbdev/saves/Flaky/level.dat")) { puts("SKIP UPGFIX R172 P1: cannot deny reads here"); return; }
	assert(devices(&r,true));
	assert(r.copied == 1 && !r.skipped && !r.worlds_left && !r.left_pending);
	unchanged("apps/cavex-recrafted/saves/SdWorld/region/r.0.0.mcr","sd world");
	assert(!present("apps/cavex-recrafted/saves/Flaky"));
	assert(receipt_has("deferred world ") && !receipt_has("excluded ") && !receipt_has("scanned-other "));
	assert(!present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	assert(storage_migration_notice_shown(home));
	/* Still unreadable on the next start: looked at again, still not written off,
	 * and no note is repeated for a start that copied nothing. */
	assert(devices(&r,true)); assert(!r.copied && !r.notice_pending && !r.left_pending);
	assert(!present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	allow_reads("usbdev/saves/Flaky/level.dat");
	assert(devices(&r,true)); assert(r.copied == 1 && !r.conflicts && r.notice_pending);
	unchanged("apps/cavex-recrafted/saves/Flaky/region/r.0.0.mcr","precious progress");
	unchanged("usbdev/saves/Flaky/region/r.0.0.mcr","precious progress");
	assert(present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	assert(storage_migration_notice_shown(home));
	storage_migrate_test_cut_after(1);
	assert(devices(&r,true)); assert(!r.copied && !r.notice_pending);
	storage_migrate_test_cut_after(0);
	/* The same on a device that only appears later. */
	fresh(); played_world("usbdev/saves/Flaky",100,"precious progress"); played_world("usbdev/saves/Fine",100,"fine");
	assert(devices(&r,false));
	assert(deny_reads("usbdev/saves/Flaky/level.dat"));
	assert(devices(&r,true)); assert(r.copied == 1 && r.notice_pending);
	unchanged("apps/cavex-recrafted/saves/Fine/region/r.0.0.mcr","fine");
	assert(!present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	assert(storage_migration_notice_shown(home));
	assert(devices(&r,true)); assert(!r.copied && !r.notice_pending);
	allow_reads("usbdev/saves/Flaky/level.dat");
	assert(devices(&r,true)); assert(r.copied == 1);
	unchanged("apps/cavex-recrafted/saves/Flaky/region/r.0.0.mcr","precious progress");
	assert(present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	/* On the boot device an unreadable level.dat fails the move (retry), as
	 * any read error does; it is never recorded as "not a CavEX world". */
	fresh(); played_world("saves/Flaky",100,"precious progress");
	assert(deny_reads("saves/Flaky/level.dat"));
	assert(!storage_migrate_devices(root,home,NULL,"upgfix",&r,NULL,NULL,NULL));
	assert(r.error == EIO && !r.copied);
	assert(!present("apps/cavex-recrafted/.migration-v1/complete.txt"));
	allow_reads("saves/Flaky/level.dat");
	assert(devices(&r,false)); assert(r.copied == 1 && !r.worlds_left);
	unchanged("apps/cavex-recrafted/saves/Flaky/region/r.0.0.mcr","precious progress");
	/* R174 P1 (Sol's repro): the NEWER copy of a world is on the other device
	 * and its region file will not read. The readable boot-device copy must
	 * publish on its own, on this start, under the world's name; the newer
	 * copy arrives later beside it and never overwrites it. */
	fresh(); played_world("saves/Both",100,"boot progress"); played_world("saves/Solo",5,"solo");
	played_world("usbdev/saves/Both",200,"other progress");
	text("apps/CavEX/config.json",config);
	assert(deny_reads("usbdev/saves/Both/region/r.0.0.mcr"));
	for(unsigned boot = 1; boot <= 2; boot++) {
		assert(devices(&r,true));
		assert(r.copied == (boot == 1 ? 3u : 0u) && !r.conflicts && !r.worlds_left);
		unchanged("apps/cavex-recrafted/saves/Both/region/r.0.0.mcr","boot progress");
		unchanged("apps/cavex-recrafted/saves/Solo/region/r.0.0.mcr","solo");
		assert(present("apps/cavex-recrafted/config.json"));
		assert(!present("apps/cavex-recrafted/saves/Both (other copy)"));
		assert(present("apps/cavex-recrafted/.migration-v1/complete.txt"));
		assert(receipt_has("deferred world ") && !receipt_has("scanned-other "));
		assert(!present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
		assert(!present("apps/cavex-recrafted/.migration-v1/attempt-0/payload"));
		unchanged("saves/Both/region/r.0.0.mcr","boot progress");
		if(boot == 1) assert(storage_migration_notice_shown(home));
		else assert(!r.notice_pending);
	}
	text("apps/cavex-recrafted/saves/Both/region/r.0.0.mcr","boot progress played in 0.1.2");
	allow_reads("usbdev/saves/Both/region/r.0.0.mcr");
	assert(devices(&r,true)); assert(r.copied == 1 && !r.conflicts);
	unchanged("apps/cavex-recrafted/saves/Both/region/r.0.0.mcr","boot progress played in 0.1.2");
	unchanged("apps/cavex-recrafted/saves/Both (other copy)/region/r.0.0.mcr","other progress");
	unchanged("usbdev/saves/Both/region/r.0.0.mcr","other progress");
	assert(present("apps/cavex-recrafted/.migration-v1/complete-other.txt"));
	assert(storage_migration_notice_shown(home));
	storage_migrate_test_cut_after(1);
	assert(devices(&r,true)); assert(!r.copied && !r.notice_pending);
	storage_migrate_test_cut_after(0);
	puts("PASS UPGFIX R174 P1: newer other-device copy fails to read mid-copy -> boot-device world, config and receipt finish on their own; the newer copy comes later as (other copy), nothing overwritten");
	puts("PASS UPGFIX R172 P1: unreadable level.dat (other device, late device, boot device) is never an exclusion; the world moves on the first start it can be read");
}
static void upgfix_left_behind(void) {
	struct storage_migration r; char line1[128], line2[400];
	/* Ruling 3: worlds that cannot be moved are counted and named on screen once. */
	fresh();
	played_world("saves/Good",50,"good");
	text("saves/Damaged/level.dat","not gzip CaveWiiSaveVersion 5");
	text("saves/Damaged/region/r.0.0.mcr","damaged world chunks");
	world("saves/JavaWorld",0); /* no CavEX stamp */
	text("saves/notes/readme.txt","not a world");
	text("usbdev/saves/NoLevel/region/r.0.0.mcr","level.dat lost");
	assert(devices(&r,true));
	assert(r.copied == 1 && !r.conflicts);
	assert(r.worlds_left == 3 && r.left_folders == 2 && r.left_pending);
	assert(strstr(r.left_folder,"/saves") && !strstr(r.left_folder,"//") && !strstr(r.left_folder,"usbdev"));
	assert(storage_migration_left_text(&r,line1,sizeof(line1),line2,sizeof(line2)));
	assert(!strcmp(line1,"3 worlds were not moved"));
	assert(!strncmp(line2,"They are still in ",18) && strstr(line2,"saves and other folders"));
	assert(!present("apps/cavex-recrafted/saves/Damaged")); assert(!present("apps/cavex-recrafted/saves/JavaWorld"));
	assert(!present("apps/cavex-recrafted/saves/NoLevel")); assert(!present("apps/cavex-recrafted/saves/notes"));
	unchanged("saves/Damaged/level.dat","not gzip CaveWiiSaveVersion 5");
	unchanged("saves/Damaged/region/r.0.0.mcr","damaged world chunks");
	unchanged("usbdev/saves/NoLevel/region/r.0.0.mcr","level.dat lost");
	/* The copied-data note and this note are answered separately; a power cut
	 * between them keeps the unanswered one. */
	assert(storage_migration_notice_shown(home));
	storage_migrate_test_cut_after(1);
	assert(devices(&r,true));
	assert(!r.copied && !r.notice_pending && r.left_pending && r.worlds_left == 3 && r.left_folders == 2);
	assert(storage_migration_left_text(&r,line1,sizeof(line1),line2,sizeof(line2)));
	assert(!strcmp(line1,"3 worlds were not moved"));
	assert(storage_migration_left_shown(home));
	assert(devices(&r,true)); assert(!r.left_pending && !r.worlds_left);
	assert(!storage_migration_left_text(&r,line1,sizeof(line1),line2,sizeof(line2)) && !*line1 && !*line2);
	storage_migrate_test_cut_after(0);
	unchanged("saves/Damaged/level.dat","not gzip CaveWiiSaveVersion 5");
	fresh(); text("saves/Damaged/level.dat","garbage");
	assert(devices(&r,false));
	assert(!r.copied && !r.notice_pending && r.worlds_left == 1 && r.left_folders == 1 && r.left_pending);
	assert(storage_migration_left_text(&r,line1,sizeof(line1),line2,sizeof(line2)));
	assert(!strcmp(line1,"1 world was not moved") && !strncmp(line2,"It is still in ",15));
	fresh(); assert(devices(&r,false)); assert(!r.left_pending);
	/* A device that appears later has its own count and its own answer. */
	fresh(); text("saves/Damaged/level.dat","garbage"); text("usbdev/saves/UsbDamaged/level.dat","garbage");
	assert(devices(&r,false)); assert(r.worlds_left == 1 && r.left_pending);
	assert(storage_migration_left_shown(home));
	assert(devices(&r,true)); assert(r.worlds_left == 1 && r.left_pending && strstr(r.left_folder,"usbdev"));
	assert(devices(&r,false)); assert(r.worlds_left == 1 && r.left_pending);
	assert(storage_migration_left_shown(home));
	assert(devices(&r,true)); assert(!r.left_pending);
	puts("PASS UPGFIX 3: damaged level.dat / no CavEX stamp / lost level.dat -> counted, old folder named, files untouched, note pending until answered, then never again");
}
static void upgfix(void) {
	snprintf(usb,sizeof(usb),"%s/usbdev",root);
	/* UPGFIX_ONLY=1|2|3 runs one ruling (RED evidence against the old copier). */
	const char* only = getenv("UPGFIX_ONLY");
	if(!only || *only == '1') upgfix_played_copy();
	if(!only || *only == '2') upgfix_both_devices();
	if(!only || *only == '3') upgfix_left_behind();
	if(!only || *only == '4') upgfix_read_errors();
}
/* STATSNEWEST (maintainer ruling 11-17 "newest copy wins"; real-Wii B69 0.1.0
 * receipt: root stats 121/74 B won over the played apps/CavEX stats 842/682 B).
 * One profile file wins whole, picked by the file's own `saved` value; a tie
 * goes to more progress, then to scan order ("", apps/CavEX, apps/CaveWii_v2).
 * An invalid file never wins. Counters are never merged. */
static const char* const sn_place[3] = {"stats", "apps/CavEX/stats", "apps/CaveWii_v2/stats"};
static char sn_bytes[3][512];
/* STATSNEWEST r4: every fixture file is written by the GAME's own stats
 * writer (stats_profile_save, clock injected). `rows` are the records the
 * profile holds: a general counter or achievement this build knows goes into
 * its slot; anything else (unknown id, or a malformed line) is kept as a
 * foreign line, which the writer emits verbatim after the known rows, as the
 * game does for records a bigger registry wrote. saved < 0 writes saved 0.
 * rows == NULL: the default row, then the end row's crc is damaged after the
 * save (a card that lost a byte): a file the game refuses. */
static uint32_t sr_now;
static uint32_t sr_clock(void) { return sr_now; }
static void sn_stats(unsigned place, const char* profile, long saved, const char* rows) {
	char dir[1024], path[1024];
	snprintf(dir, sizeof(dir), "%s/%s", root, sn_place[place]); assert(bi_mkdirs(dir));
	snprintf(path, sizeof(path), "%s/%s.cwstats", dir, profile); remove(path);
	struct stats_profile* p = calloc(1, sizeof(*p)); assert(p);
	stats_profile_reset(p, profile);
	for(const char* row = rows ? rows : "s 1100 4000 0\n"; *row;) {
		const char* nl = strchr(row, '\n'); assert(nl);
		char line[64]; size_t n = (size_t)(nl - row); assert(n < sizeof(line));
		memcpy(line, row, n); line[n] = 0; row = nl + 1;
		unsigned long id, local, remote; char letter, tail;
		int general = -1, ach = -1;
		if(sscanf(line, "s %lu %lu %lu%c", &id, &local, &remote, &tail) == 3)
			general = stat_general_index((uint32_t)id);
		else if(sscanf(line, "a %lu %lu %lu %c%c", &id, &local, &remote, &letter, &tail) == 4
		        && id >= CW_ACH_BASE && id < CW_ACH_BASE + (unsigned long)CW_ACH_COUNT)
			ach = (int)(id - CW_ACH_BASE);
		if(general >= 0) { p->general[general].local = (uint32_t)local; p->general[general].remote = (uint32_t)remote; }
		else if(ach >= 0) { p->ach[ach].local = (uint32_t)local; p->ach[ach].remote = (uint32_t)remote; p->ach_first[ach] = (uint8_t)letter; }
		else {
			snprintf(p->foreign[p->foreign_count++], sizeof(p->foreign[0]), "%s", line);
			p->progress_incomplete = 1;
		}
	}
	sr_now = saved < 0 ? 0u : (uint32_t)saved; stats_set_clock(sr_clock);
	assert(stats_profile_save(dir, p) == STATS_SAVE_OK);
	stats_set_clock(NULL); free(p);
	FILE* f = fopen(path, "rb"); assert(f);
	size_t n = fread(sn_bytes[place], 1, sizeof(sn_bytes[place]) - 1, f);
	assert(!ferror(f) && feof(f)); assert(!fclose(f)); sn_bytes[place][n] = 0;
	assert(strlen(sn_bytes[place]) == n);
	if(!rows) {
		char* end = strstr(sn_bytes[place], "\nend "); assert(end);
		char* crc = strrchr(end, ' ') + 1; *crc = *crc == '0' ? '1' : '0';
		char rel[256]; snprintf(rel, sizeof(rel), "%s/%s.cwstats", sn_place[place], profile);
		text(rel, sn_bytes[place]);
	}
}
static void sn_originals(const char* profile, unsigned places) {
	char rel[256];
	for(unsigned i = 0; i < 3; i++) if(places & (1u << i)) {
		snprintf(rel, sizeof(rel), "%s/%s.cwstats", sn_place[i], profile);
		unchanged(rel, sn_bytes[i]);
	}
}
/* The receipt row "<prefix><root>/<relative><rest...>". */
static bool sn_receipt(const char* prefix, const char* relative, const char* rest) {
	char line[1400]; snprintf(line, sizeof(line), "%s%s/%s%s", prefix, root, relative, rest);
	return receipt_has(line);
}
#define SN_HOME1 "apps/cavex-recrafted/stats/player1.cwstats"
static void statsnewest_newest_wins(void) {
	struct storage_migration r;
	/* The B69 case: thin older root file, played newer file in apps/CavEX. */
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n");
	sn_stats(1, "player1", 200, "s 1100 99 0\ns 1101 7 0\na 5242881 1 0 L\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[1]); sn_originals("player1", 3);
	assert(r.copied == 1 && r.conflicts == 1 && r.notice_pending);
	assert(sn_receipt("copied ", "apps/CavEX/stats/player1.cwstats", " -> "));
	assert(sn_receipt("conflict ", "/stats/player1.cwstats", " -> "));
	assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": older saved=100 (newest: "));
	assert(storage_migration_notice_shown(home));
	second_boot(&r); assert(r.conflicts == 1);
	unchanged(SN_HOME1, sn_bytes[1]); sn_originals("player1", 3);
	/* Newest in the first place scanned still wins (no "last scanned" rule). */
	fresh(); sn_stats(0, "player1", 300, "s 1100 5 0\n"); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[0]); sn_originals("player1", 3);
	assert(r.copied == 1 && r.conflicts == 1);
	assert(sn_receipt("stats not chosen ", "apps/CavEX/stats/player1.cwstats", ": older saved=200 (newest: "));
	/* Three places, newest in the last one; a file without a `saved` line
	 * ranks as saved 0. Each profile name is decided on its own. */
	fresh(); sn_stats(0, "player1", -1, "s 1100 500 0\n"); sn_stats(1, "player1", 5, "s 1100 6 0\n");
	sn_stats(2, "player1", 9, "s 1100 3 0\n");
	char keep[3][512]; memcpy(keep, sn_bytes, sizeof(keep));
	sn_stats(0, "player2", 50, "s 1100 1 0\n"); sn_stats(1, "player2", 40, "s 1100 800 0\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, keep[2]);
	unchanged("apps/cavex-recrafted/stats/player2.cwstats", sn_bytes[0]);
	sn_originals("player2", 3); memcpy(sn_bytes, keep, sizeof(keep)); sn_originals("player1", 7);
	assert(r.copied == 2 && r.conflicts == 3);
	assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": older saved=0 (newest: "));
	puts("PASS STATSNEWEST 1: the stats file saved last wins whole, whichever old place holds it; the others stay put as conflicts with the reason");
}
static void statsnewest_invalid_never_wins(void) {
	struct storage_migration r;
	/* Damaged first, then older, then newest: the newest VALID one wins. */
	fresh(); sn_stats(0, "player1", 999, NULL); sn_stats(1, "player1", 100, "s 1100 50 0\n");
	sn_stats(2, "player1", 200, "s 1100 2 0\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[2]); sn_originals("player1", 7);
	assert(r.copied == 1 && r.conflicts == 1 && r.skipped == 1);
	assert(sn_receipt("excluded ", "/stats/player1.cwstats", "\n"));
	assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": invalid (chosen: "));
	/* A damaged file that claims the newest `saved` loses to a valid older one. */
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 999, NULL);
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[0]); sn_originals("player1", 3);
	assert(r.copied == 1 && !r.conflicts && r.skipped == 1);
	assert(sn_receipt("excluded ", "apps/CavEX/stats/player1.cwstats", "\n"));
	assert(sn_receipt("stats not chosen ", "apps/CavEX/stats/player1.cwstats", ": invalid (chosen: "));
	/* Junk inside a row is damage too (the game's loader refuses it). STATSR2:
	 * bytes AFTER the end row are not read by that loader, so such a file is
	 * valid, as the game would load it (validity = the game's own parser). */
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 999, "s 1100 9 0 junk\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[0]); sn_originals("player1", 3);
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 999, "s 1100 9 0\n");
	strcat(sn_bytes[1], " junk"); text("apps/CavEX/stats/player1.cwstats", sn_bytes[1]);
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[1]); sn_originals("player1", 3);
	/* The .bak rotation is not a candidate, as before: it stays where it is. */
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n");
	text("apps/CavEX/stats/player1.bak", sn_bytes[0]);
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	assert(!present("apps/cavex-recrafted/stats/player1.bak"));
	unchanged("apps/CavEX/stats/player1.bak", sn_bytes[0]); unchanged(SN_HOME1, sn_bytes[0]);
	puts("PASS STATSNEWEST 2: a damaged stats file never wins over a valid one, whatever saved value it carries");
}
static void statsnewest_unreadable(void) {
	struct storage_migration r;
	/* Maintainer ruling "Simplify" (STATSNEWEST r4): a stats file that will
	 * not read never stops the move and never wins. The newest VALID file
	 * moves, the unreadable one is written down with the reason and stays
	 * untouched; worlds and everything else still move. No retry later. */
	fresh(); world("saves/ours", 5);
	sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	if(!deny_reads("apps/CavEX/stats/player1.cwstats")) { puts("SKIP STATSNEWEST 2b: cannot deny reads here"); return; }
	bool moved = storage_migrate(root,home,"test-build",&r,NULL);
	allow_reads("apps/CavEX/stats/player1.cwstats");
	assert(moved && r.copied == 2 && !r.conflicts && r.skipped == 1);
	assert(present("apps/cavex-recrafted/saves/ours/level.dat"));
	assert(present("apps/cavex-recrafted/.migration-v1/complete.txt"));
	unchanged(SN_HOME1, sn_bytes[0]); sn_originals("player1", 3);
	assert(sn_receipt("excluded ", "apps/CavEX/stats/player1.cwstats", "\n"));
	assert(sn_receipt("stats not chosen ", "apps/CavEX/stats/player1.cwstats", ": unreadable (chosen: "));
	assert(storage_migration_notice_shown(home)); second_boot(&r);
	unchanged(SN_HOME1, sn_bytes[0]);
	/* Unreadable in the first place scanned: the valid later one is chosen. */
	fresh(); sn_stats(0, "player1", 300, "s 1100 2 0\n"); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	assert(deny_reads("stats/player1.cwstats"));
	moved = storage_migrate(root,home,"test-build",&r,NULL);
	allow_reads("stats/player1.cwstats");
	assert(moved && r.copied == 1 && !r.conflicts && r.skipped == 1);
	unchanged(SN_HOME1, sn_bytes[1]); sn_originals("player1", 3);
	assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": unreadable (chosen: "));
	/* No valid file of that name anywhere: excluded; the unreadable one says so. */
	fresh(); sn_stats(0, "player1", 999, NULL); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	assert(deny_reads("apps/CavEX/stats/player1.cwstats"));
	moved = storage_migrate(root,home,"test-build",&r,NULL);
	allow_reads("apps/CavEX/stats/player1.cwstats");
	assert(moved && !r.copied && r.skipped == 2 && !present(SN_HOME1)); sn_originals("player1", 3);
	assert(receipt_has("excluded ") && !receipt_has("stats not chosen "));
	assert(receipt_has("stats not moved player1.cwstats: "));
	puts("PASS STATSNEWEST 2b: an unreadable stats file never stops the move and never wins: the newest valid file moves, the unreadable one is written down with the reason and left untouched");
}
static void statsnewest_ties(void) {
	struct storage_migration r;
	/* Same `saved`: more progress wins (counters and achievements summed). */
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n");
	sn_stats(1, "player1", 100, "s 1100 2 0\na 5242881 1 0 L\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[1]); sn_originals("player1", 3);
	assert(r.copied == 1 && r.conflicts == 1);
	assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": same saved=100, less progress 2 (most: "));
	/* More progress never beats a newer `saved`; the sum cannot wrap. */
	fresh(); sn_stats(0, "player1", 101, "s 1100 2 0\n"); sn_stats(1, "player1", 100, "s 1100 4000000000 4000000000\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[0]);
	fresh(); sn_stats(0, "player1", 100, "s 1100 3 0\n"); sn_stats(1, "player1", 100, "s 1100 4000000000 4000000000\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[1]);
	/* Same `saved`, same progress, different bytes: the first one scanned. */
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 100, "s 1101 2 0\n");
	sn_stats(2, "player1", 100, "s 1102 1 1\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[0]); sn_originals("player1", 7);
	assert(r.copied == 1 && r.conflicts == 2);
	assert(sn_receipt("stats not chosen ", "apps/CavEX/stats/player1.cwstats", ": same saved=100 and progress, scanned later (first: "));
	/* Byte-identical twins are one profile, not a conflict. */
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 100, "s 1100 2 0\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[0]); assert(r.copied == 1 && !r.conflicts);
	assert(!receipt_has("stats not chosen "));
	puts("PASS STATSNEWEST 3: equal saved -> more progress; still equal -> first place scanned; identical twins are no conflict");
}
static void statsnewest_destination_and_cuts(void) {
	struct storage_migration r;
	/* Stats already in the new home are never replaced, however old. */
	fresh(); sn_stats(0, "player1", 1, "s 1100 1 0\n");
	char home_bytes[512]; memcpy(home_bytes, sn_bytes[0], sizeof(home_bytes));
	text(SN_HOME1, home_bytes);
	sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, home_bytes); sn_originals("player1", 3);
	assert(!r.copied && r.conflicts == 2);
	/* A power cut at every boundary: after the restart the newest file is
	 * home whole, never the older one, and no original changed. */
	unsigned cuts = 0;
	for(int cut = 1; cut < 40; cut++) {
		fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n");
		sn_stats(1, "player1", 200, "s 1100 99 0\ns 1101 7 0\n"); sn_stats(2, "player1", 150, "s 1100 50 0\n");
		storage_migrate_test_cut_after(cut);
		bool ok = storage_migrate(root,home,"test-build",&r,NULL);
		storage_migrate_test_cut_after(0);
		if(present(SN_HOME1)) unchanged(SN_HOME1, sn_bytes[1]);
		sn_originals("player1", 7);
		if(ok) break;
		cuts++;
		assert(checked_migrate(root,home,"test-build",&r,NULL));
		unchanged(SN_HOME1, sn_bytes[1]); sn_originals("player1", 7);
		assert(r.conflicts == 2 && r.notice_pending);
		assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": older saved=100 (newest: "));
		assert(sn_receipt("stats not chosen ", "apps/CaveWii_v2/stats/player1.cwstats", ": older saved=150 (newest: "));
	}
	assert(cuts >= 3);
	printf("PASS STATSNEWEST 4: stats already in the new home are kept; power cut at %u boundaries always ends with the newest file whole\n", cuts);
}
/* STATSR2 (Sol R205, round 3). Fixtures are written by the GAME's own stats
 * writer (stats_profile_save with an injected clock), and validity is what
 * the game's own loader accepts: a foreign row with a LOWER id after the
 * known rows is valid; a foreign junk row (incomplete record) is not. A read
 * failure that starts after a file was chosen defers that name: nothing of
 * it publishes (never the older file), "stats deferred" + a pending marker,
 * and the next start publishes the newest file even after complete.txt. */
static void sr_write(unsigned place, const char* profile, uint32_t saved, uint32_t value, const char* foreign) {
	char dir[1024]; snprintf(dir, sizeof(dir), "%s/%s", root, sn_place[place]); assert(bi_mkdirs(dir));
	struct stats_profile* p = calloc(1, sizeof(*p)); assert(p);
	stats_profile_reset(p, profile);
	p->general[0].local = value;
	if(foreign) {
		snprintf(p->foreign[0], sizeof(p->foreign[0]), "%s", foreign);
		p->foreign_count = 1; p->progress_incomplete = 1;
	}
	sr_now = saved; stats_set_clock(sr_clock);
	assert(stats_profile_save(dir, p) == STATS_SAVE_OK);
	stats_set_clock(NULL); free(p);
	char path[1024]; snprintf(path, sizeof(path), "%s/%s.cwstats", dir, profile);
	FILE* f = fopen(path, "rb"); assert(f);
	size_t n = fread(sn_bytes[place], 1, sizeof(sn_bytes[place]) - 1, f);
	assert(!ferror(f) && feof(f)); assert(!fclose(f)); sn_bytes[place][n] = 0;
	assert(strlen(sn_bytes[place]) == n);
}
static bool sr_receipt_contains(const char* needle) {
	char* bytes = receipt_bytes(); bool found = strstr(bytes, needle) != NULL; free(bytes); return found;
}
static void statsr2_game_parser(void) {
	struct storage_migration r;
	fresh();
	sr_write(0, "player1", 900, 3, "s 9");      /* newest, but a junk row: the game refuses it */
	sr_write(1, "player1", 500, 40, "s 7 5 0"); /* foreign row, lower id after the 1000s: the game loads it */
	sr_write(2, "player1", 100, 70, NULL);
	assert(strstr(sn_bytes[0], "\ns 9\n") && strstr(sn_bytes[1], "\ns 7 5 0\nend "));
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[1]); sn_originals("player1", 7);
	assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": invalid (chosen: "));
	assert(sn_receipt("stats not chosen ", "apps/CaveWii_v2/stats/player1.cwstats", ": older saved=100 (newest: "));
	/* Alone, the foreign-row file still moves; the junk-row file alone does not. */
	fresh(); sr_write(1, "player1", 500, 40, "s 7 5 0");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[1]);
	fresh(); sr_write(0, "player1", 900, 3, "s 9");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	assert(!present(SN_HOME1) && receipt_has("excluded ")); sn_originals("player1", 1);
	puts("PASS STATSR2 6: validity is the game's own loader: a foreign lower-id row is valid and the newest valid file wins, a junk row is invalid");
}
/* `part` names the file whose lookups fail after `ok` good ones. Returns 1
 * when the name was not moved, 0 when it moved normally. Either way the
 * world moves and the migration completes; never the older file. */
static int sr_late_failure(const char* part, int ok) {
	struct storage_migration r;
	fresh(); world("saves/ours", 5);
	sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	storage_migrate_test_lookup_error_after(part, ok);
	bool moved = storage_migrate(root,home,"test-build",&r,NULL);
	storage_migrate_test_lookup_error(NULL);
	assert(moved);
	assert(present("apps/cavex-recrafted/saves/ours/level.dat"));
	assert(present("apps/cavex-recrafted/.migration-v1/complete.txt"));
	sn_originals("player1", 3);
	if(present(SN_HOME1)) unchanged(SN_HOME1, sn_bytes[1]); /* never the older file */
	bool failed = receipt_has("stats not moved player1.cwstats: ");
	assert(failed || present(SN_HOME1));
	/* Sol R207: the rival's own reason is written either way. */
	assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": older saved=100 (newest: "));
	assert(storage_migration_notice_shown(home)); second_boot(&r); /* no retry: nothing more happens */
	sn_originals("player1", 3);
	if(present(SN_HOME1)) unchanged(SN_HOME1, sn_bytes[1]);
	return failed;
}
static void statsr2_late_read_failure(void) {
	char part[1024]; unsigned source_fails = 0, dest_fails = 0;
	snprintf(part, sizeof(part), "%s/apps/CavEX/stats/player1.cwstats", root);
	for(int ok = 1; ok < 60; ok++) { if(!sr_late_failure(part, ok)) break; source_fails++; }
	snprintf(part, sizeof(part), "%s/stats/player1.cwstats", home);
	for(int ok = 0; ok < 60; ok++) { if(!sr_late_failure(part, ok)) break; dest_fails++; }
	assert(source_fails >= 2 && dest_fails >= 1);
	printf("PASS STATSNEWEST 7: a read failure of the chosen file after the choice (%u source points from recheck to publish, %u destination points) never stops the move: nothing older publishes, 'stats not moved' says why, worlds move, the old files stay\n",
		source_fails, dest_fails);
}
static void statsr2_folder_read_error(void) {
	struct storage_migration r; char part[1024];
	/* Sol R206: a stats FOLDER that will not list never stops the move. */
	fresh(); world("saves/ours", 5); world("apps/CavEX/saves/theirs", 5);
	sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	snprintf(part, sizeof(part), "%s/apps/CavEX/stats", root);
	storage_migrate_test_lookup_error(part);
	bool moved = storage_migrate(root,home,"test-build",&r,NULL);
	storage_migrate_test_lookup_error(NULL);
	assert(moved);
	assert(present("apps/cavex-recrafted/saves/ours/level.dat"));
	assert(present("apps/cavex-recrafted/saves/theirs/level.dat"));
	assert(present("apps/cavex-recrafted/.migration-v1/complete.txt"));
	char line[1400]; snprintf(line, sizeof(line), "stats not moved %s/apps/CavEX/stats: folder could not be read", root);
	assert(receipt_has(line));
	/* What could be read still competes: the root file moves. */
	unchanged(SN_HOME1, sn_bytes[0]); sn_originals("player1", 3);
	assert(storage_migration_notice_shown(home)); second_boot(&r);
	puts("PASS STATSNEWEST 8: a stats folder that will not list is written down; worlds in every place still move and the migration completes");
}
static void statsr2_destination_not_file(void) {
	struct storage_migration r;
	fresh(); world("saves/ours", 5);
	sr_write(0, "player1", 100, 2, NULL); sr_write(1, "player1", 200, 99, NULL);
	text(SN_HOME1 "/inside.txt", "not stats");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1 "/inside.txt", "not stats"); sn_originals("player1", 3);
	assert(present("apps/cavex-recrafted/saves/ours/level.dat"));
	assert(sr_receipt_contains("(destination is not a stats file; not read)\n"));
	assert(!sr_receipt_contains("inside.txt"));
	assert(!receipt_has("kept destination inventory"));
	assert(r.conflicts == 2);
	assert(storage_migration_notice_shown(home)); second_boot(&r); unchanged(SN_HOME1 "/inside.txt", "not stats");
	puts("PASS STATSR2 9: a folder where the stats file would go is left alone, never read or hashed; nothing of that name publishes");
}
/* Sol R207 (STATSNEWEST r5). */
static void statsr5_huge_folder(void) {
	struct storage_migration r;
	/* Thousands of entries in an old stats folder: never a queue item each,
	 * at most 1024 looked at (recorded), worlds and the receipt still finish. */
	fresh(); world("saves/ours", 5); world("apps/CavEX/saves/theirs", 5);
	sn_stats(0, "player1", 100, "s 1100 2 0\n");
	for(unsigned i = 0; i < 3000; i++) {
		char rel[256]; snprintf(rel, sizeof(rel), "apps/CavEX/stats/junk%04u.txt", i);
		text(rel, "x");
	}
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	assert(present("apps/cavex-recrafted/saves/ours/level.dat"));
	assert(present("apps/cavex-recrafted/saves/theirs/level.dat"));
	unchanged(SN_HOME1, sn_bytes[0]);
	char line[1400]; snprintf(line, sizeof(line), "stats not moved %s/apps/CavEX/stats: more than 1024 entries, the rest not looked at", root);
	assert(receipt_has(line));
	assert(!sr_receipt_contains("junk0"));
	assert(!present("apps/cavex-recrafted/stats/junk0000.txt"));
	puts("PASS STATSNEWEST 10: a stats folder of 3000 entries queues none of them, stops at 1024 (recorded), and worlds still move");
}
static void statsr5_too_large(void) {
	struct storage_migration r;
	/* Newest, and the loader would stop at its end row, but far bigger than
	 * anything the game's writer makes: invalid, never hashed or copied. */
	fresh(); sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 900, "s 1100 9 0\n");
	size_t big = 600u * 1024u, have = strlen(sn_bytes[1]);
	char* bytes = malloc(big + 1); assert(bytes);
	memcpy(bytes, sn_bytes[1], have); memset(bytes + have, 'x', big - have); bytes[big] = 0;
	put("apps/CavEX/stats/player1.cwstats", bytes, big);
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, sn_bytes[0]); unchanged("apps/CavEX/stats/player1.cwstats", bytes);
	assert(sn_receipt("stats not chosen ", "apps/CavEX/stats/player1.cwstats", ": invalid: too large (chosen: "));
	/* Alone: not moved, with the reason. */
	fresh(); put("apps/CavEX/stats/player1.cwstats", bytes, big);
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	assert(!present(SN_HOME1) && receipt_has("stats not moved player1.cwstats: "));
	assert(sr_receipt_contains(" invalid: too large (no valid copy of it)\n"));
	free(bytes);
	puts("PASS STATSNEWEST 11: a stats file larger than the game can write is invalid: too large, never copied; the older valid one wins");
}
static void statsr5_sole_copy(void) {
	struct storage_migration r; char part[1024];
	/* A sole copy that would not read at selection stays out, even when it
	 * reads again at the recheck a moment later. */
	fresh(); world("saves/ours", 5); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	snprintf(part, sizeof(part), "%s/apps/CavEX/stats/player1.cwstats", root);
	storage_migrate_test_lookup_error_after(part, -2); /* the look and its "unreadable?" recheck */
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	storage_migrate_test_lookup_error(NULL);
	assert(!present(SN_HOME1)); sn_originals("player1", 2);
	assert(present("apps/cavex-recrafted/saves/ours/level.dat"));
	assert(sr_receipt_contains("stats not moved player1.cwstats: "));
	assert(sr_receipt_contains(" unreadable (no valid copy of it)\n"));
	/* A sole invalid copy names its reason. */
	fresh(); sn_stats(1, "player1", 200, NULL);
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	assert(!present(SN_HOME1) && sr_receipt_contains(" invalid (no valid copy of it)\n"));
	puts("PASS STATSNEWEST 12: a sole unreadable copy is not moved (never published at the recheck); a sole invalid copy says invalid");
}
static void statsr5_publish_failure(void) {
	struct storage_migration r; char line[1400];
	/* A real publication failure of the chosen file (the rename is refused,
	 * not a power cut): nothing of the name is published, the old files are
	 * untouched, the rival's reason is still written, worlds move. */
	fresh(); world("saves/ours", 5);
	sn_stats(0, "player1", 100, "s 1100 2 0\n"); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	storage_migrate_test_publish_error("/stats/player1.cwstats", ENOSPC);
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	storage_migrate_test_publish_error(NULL, 0);
	assert(!present(SN_HOME1)); sn_originals("player1", 3);
	assert(present("apps/cavex-recrafted/saves/ours/level.dat"));
	snprintf(line, sizeof(line), "stats not moved player1.cwstats: %s/apps/CavEX/stats/player1.cwstats could not be checked, copied or published (errno=%d)", root, ENOSPC);
	assert(receipt_has(line));
	assert(sn_receipt("stats not chosen ", "/stats/player1.cwstats", ": older saved=100 (newest: "));
	assert(storage_migration_notice_shown(home)); second_boot(&r);
	assert(!present(SN_HOME1)); sn_originals("player1", 3);
	puts("PASS STATSNEWEST 13: a refused publication leaves the destination absent and every old file untouched; the rival's reason is still written");
}
/* Sol R208 (STATSNEWEST r6). */
static void statsr6_custom_profile(void) {
	struct storage_migration r;
	/* 0.1.0/0.1.1 saved stats under the configured profile id: any name. */
	fresh(); world("saves/ours", 5);
	sn_stats(1, "steve", 300, "s 1100 7 0\n"); char steve[512]; memcpy(steve, sn_bytes[1], sizeof(steve));
	sn_stats(0, "steve", 100, "s 1100 2 0\n");
	sn_stats(1, "player1", 200, "s 1100 99 0\n");
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged("apps/cavex-recrafted/stats/steve.cwstats", steve);
	unchanged(SN_HOME1, sn_bytes[1]);
	assert(sn_receipt("stats not chosen ", "/stats/steve.cwstats", ": older saved=100 (newest: "));
	puts("PASS STATSNEWEST 14: a custom-named profile (steve.cwstats) is its own newest-valid group and moves");
}
static void statsr6_destination_too_large(void) {
	struct storage_migration r;
	fresh(); sn_stats(1, "player1", 200, "s 1100 99 0\n");
	size_t big = 600u * 1024u; char* bytes = malloc(big + 1); assert(bytes);
	memset(bytes, 'x', big); bytes[big] = 0;
	put(SN_HOME1, bytes, big);
	assert(checked_migrate(root,home,"test-build",&r,NULL));
	unchanged(SN_HOME1, bytes); sn_originals("player1", 2);
	assert(sr_receipt_contains("(destination too large; not read)\n"));
	assert(!receipt_has("kept destination inventory") && r.conflicts == 1 && !r.copied);
	free(bytes);
	puts("PASS STATSNEWEST 15: a destination stats file larger than the game can write is a conflict, never hashed or replaced");
}
static void statsnewest(void) {
	/* STATSNEW_ONLY=1|2|3|4 runs one group (RED evidence against 48a9fbf73);
	 * 2 and 5 are also the RED of round 2 (against b128f892e). */
	const char* only = getenv("STATSNEW_ONLY");
	if(!only || *only == '1') statsnewest_newest_wins();
	if(!only || *only == '2') statsnewest_invalid_never_wins();
	if(!only || *only == '3') statsnewest_ties();
	if(!only || *only == '4') statsnewest_destination_and_cuts();
	if(!only || *only == '5') statsnewest_unreadable();
	if(!only || *only == '6') statsr2_game_parser();
	if(!only || *only == '7') statsr2_late_read_failure();
	if(!only || *only == '8') statsr2_folder_read_error();
	if(!only || *only == '9') statsr2_destination_not_file();
	if(!only || *only == 'a') statsr5_huge_folder();
	if(!only || *only == 'b') statsr5_too_large();
	if(!only || *only == 'c') statsr5_sole_copy();
	if(!only || *only == 'd') statsr5_publish_failure();
	if(!only || *only == 'e') statsr6_custom_profile();
	if(!only || *only == 'f') statsr6_destination_too_large();
}
/* SNDSTICK r3 (lead rule, maintainer "seamless upgrade" 11-17): the pack
 * folders an OLD config selected move whatever their format; every other pack
 * keeps the .cavewii-pack.json rule.
 * Fixture A is exactly the documented v0.1.0 command's output
 * (9192d90:docs/release-install.md:115-124, no --manifest):
 * 9192d90:tools/pack_helper/owned_importer.py writes <card>/texturepacks/
 * beta-1.7.3 (SD_PACK_SUBDIR :247) with terrain.png + gui/ (:613-653),
 * sound/<dir>/<name>N.ogg (:718-745), music/ (:765-786), records/ (:808-824)
 * and NO manifest. 0.1.x anchored relative values at the card root. */
/* The typed fields every shipped 0.1.x config carries (owned_config). */
#define SND_CFG "{\"sim\":{\"scheduled_tick_budget\":128},\"lod\":{\"far_mode\":\"terrain\",\"far_view_distance\":6},"
#define SND_T "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08" /* "test" */
static void snd_cli_pack(const char* dir) {
	char rel[512];
	const char* files[] = {"terrain.png", "gui/items.png", "sound/step/grass1.ogg",
		"sound/step/grass2.ogg", "music/calm1.ogg", "records/13.ogg"};
	for(unsigned i = 0; i < sizeof(files)/sizeof(files[0]); i++) {
		snprintf(rel,sizeof(rel),"%s/%s",dir,files[i]); text(rel,"test");
	}
}
static void snd_config(const char* texture, const char* audio) {
	char cfg[1024];
	snprintf(cfg,sizeof(cfg),SND_CFG "\"paths\":{\"worlds\":\"saves\",\"texturepack\":\"%s\",\"audiopack\":\"%s\"}}",
		texture,audio);
	text("apps/CavEX/config.json", cfg);
}
static void snd_check(const char* pack_rel, bool migrated, const char* want_texture,
	const char* want_audio, const char* label) {
	char path[1024];
	snprintf(path,sizeof(path),"apps/cavex-recrafted/%s/sound/step/grass1.ogg",pack_rel);
	if(!!present(path) != migrated) {
		fprintf(stderr,"SNDSTICK %s: pack migrated=%d\n",label,present(path)); assert(0);
	}
	snprintf(path,sizeof(path),"%s/config.json",home);
	JSON_Value* v = json_parse_file(path); JSON_Object* o = json_object(v); assert(o);
	const char* audio = json_object_dotget_string(o,"paths.audiopack");
	const char* texture = json_object_dotget_string(o,"paths.texturepack");
	if(!audio || strcmp(audio,want_audio) || !texture || strcmp(texture,want_texture)) {
		fprintf(stderr,"SNDSTICK %s: texturepack '%s' audiopack '%s' want '%s' '%s'\n",label,
			texture?texture:"(none)",audio?audio:"(none)",want_texture,want_audio);
		assert(0);
	}
	json_value_free(v);
}
static void snd_migrate(void) {
	struct storage_migration r;
	assert(checked_migrate(root,home,"sndstick",&r,NULL));
}
#ifdef _WIN32
static bool snd_link(const char* link_rel, const char* target_rel) {
	char cmd[2048], link[1024], target[1024];
	snprintf(link,sizeof(link),"%s/%s",root,link_rel);
	snprintf(target,sizeof(target),"%s/%s",root,target_rel);
	for(char* q = link; *q; q++) if(*q == '/') *q = '\\';
	for(char* q = target; *q; q++) if(*q == '/') *q = '\\';
	snprintf(cmd,sizeof(cmd),"cmd /c mklink /J \"%s\" \"%s\" >NUL",link,target);
	return system(cmd) == 0;
}
#else
static bool snd_link(const char* link_rel, const char* target_rel) {
	char link[1024], target[1024];
	snprintf(link,sizeof(link),"%s/%s",root,link_rel);
	snprintf(target,sizeof(target),"%s/%s",root,target_rel);
	return symlink(target,link) == 0;
}
#endif
static void sndstick_pack_formats(void) {
	const char* pack = "texturepacks/beta-1.7.3";
	/* A: the manifestless v0.1.0 CLI pack, chosen in game for textures AND
	 * sounds (relative, root-anchored) -> both choices follow the copy. */
	fresh(); snd_cli_pack(pack); snd_config(pack, pack); snd_migrate();
	snd_check(pack, true, pack, pack, "A v0.1.0 CLI both");
	unchanged("texturepacks/beta-1.7.3/records/13.ogg","test");
	assert(receipt_has("selected pack "));
	/* A2: chosen for SOUNDS only (sd:/ spelling), textures on the default. */
	fresh(); snd_cli_pack(pack); snd_config("assets", "sd:/texturepacks/beta-1.7.3"); snd_migrate();
	snd_check(pack, true, "assets", pack, "A2 v0.1.0 CLI sounds only");
	/* U: the same manifestless pack, NOT selected by any old config: stays. */
	fresh(); snd_cli_pack(pack); snd_config("assets", "assets"); snd_migrate();
	snd_check(pack, false, "assets", "assets", "U unselected");
	/* L: a link inside a selected pack refuses the copy; nothing is read
	 * through it (its target is locked against reads: a read would fail the
	 * whole migration instead of a clean refusal). The choice falls back. */
	fresh(); snd_cli_pack(pack); text("outside/secret.ogg","secret");
	assert(snd_link("texturepacks/beta-1.7.3/sound/linked","outside"));
	assert(deny_reads("outside/secret.ogg"));
	snd_config(pack, pack); snd_migrate();
	allow_reads("outside/secret.ogg");
	snd_check(pack, false, "assets", "assets", "L link inside");
	assert(receipt_has("excluded "));
	unchanged("outside/secret.ogg","secret");
	/* C: a copy corrupted on the way (simulated write fault) is never
	 * published; the original is untouched; the next start copies it. */
	fresh(); snd_cli_pack(pack); snd_config(pack, pack);
	storage_migrate_test_corrupt_copy(3);
	struct storage_migration r;
	assert(!storage_migrate(root,home,"sndstick-corrupt",&r,NULL));
	storage_migrate_test_corrupt_copy(0);
	assert(!present("apps/cavex-recrafted/texturepacks/beta-1.7.3"));
	unchanged("texturepacks/beta-1.7.3/terrain.png","test");
	unchanged("texturepacks/beta-1.7.3/sound/step/grass1.ogg","test");
	unchanged("texturepacks/beta-1.7.3/music/calm1.ogg","test");
	snd_migrate();
	snd_check(pack, true, pack, pack, "C retry after corrupt copy");
	/* B: 0.1.1's on-Wii import in the HBC app folder (regression). */
	fresh(); snd_cli_pack("apps/CavEX/texturepacks/Beta 1.7.3");
	text("apps/CavEX/texturepacks/Beta 1.7.3/.cavewii-pack.json",
		"{\n  \"files\": [\n    {\"path\": \"music/calm1.ogg\", \"sha256\": \"" SND_T "\", \"size\": 4},\n"
		"    {\"path\": \"sound/step/grass1.ogg\", \"sha256\": \"" SND_T "\", \"size\": 4},\n"
		"    {\"path\": \"terrain.png\", \"sha256\": \"" SND_T "\", \"size\": 4}\n  ],\n"
		"  \"name\": \"Beta 1.7.3\",\n  \"schema_version\": 1,\n  \"source\": \"b1.7.3\"\n}");
	snd_config("sd:/apps/CavEX/texturepacks/Beta 1.7.3", "sd:/apps/CavEX/texturepacks/Beta 1.7.3");
	snd_migrate();
	snd_check("texturepacks/Beta 1.7.3", true, "texturepacks/Beta 1.7.3", "texturepacks/Beta 1.7.3", "B 0.1.1 on-Wii");
	/* P: the older Pack Helper pack (regression), selected... */
	fresh(); snd_cli_pack("texturepacks/beta-1.7.3");
	text("texturepacks/beta-1.7.3/.cavewii-pack.json",
		"{\"schema_version\":1,\"files\":[{\"path\":\"terrain.png\",\"size\":4,\"sha256\":\"" SND_T "\"},"
		"{\"path\":\"sound/step/grass1.ogg\",\"size\":4,\"sha256\":\"" SND_T "\"},"
		"{\"path\":\"music/calm1.ogg\",\"size\":4,\"sha256\":\"" SND_T "\"}]}");
	snd_config(pack, pack); snd_migrate();
	snd_check(pack, true, pack, pack, "P Pack Helper selected");
	/* ...and unselected: its manifest still admits it (existing rule). */
	fresh(); snd_cli_pack("texturepacks/beta-1.7.3");
	text("texturepacks/beta-1.7.3/.cavewii-pack.json",
		"{\"schema_version\":1,\"files\":[{\"path\":\"terrain.png\",\"size\":4,\"sha256\":\"" SND_T "\"}]}");
	snd_config("assets", "assets"); snd_migrate();
	snd_check(pack, true, "assets", "assets", "P Pack Helper unselected");
	puts("PASS SNDSTICK selected packs: manifestless v0.1.0 CLI pack follows the old choice (both / sounds only), unselected stays, link refused unread, corrupt copy never published + retried, 0.1.1 on-Wii and Pack Helper unchanged");
}
/* SNDSTICK r4 (Astra plan A-C after Sol R198). */
static void snd_manifest(const char* pack) {
	char rel[512]; snprintf(rel,sizeof(rel),"%s/.cavewii-pack.json",pack);
	text(rel,"{\"schema_version\":1,\"files\":[{\"path\":\"terrain.png\",\"size\":4,\"sha256\":\"" SND_T "\"}]}");
}
/* 1 (A): the metadata walk and its bounds run before any manifest is read, so
 * a valid manifest no longer lets a too-deep folder through. A file 16 levels
 * down is inside the bound, 17 is not; selected or not makes no difference. */
static void manifest_pack_obeys_depth_limit(void) {
	const char* pack = "texturepacks/beta-1.7.3";
	for(unsigned selected = 0; selected < 2; selected++) for(unsigned dirs = 15; dirs <= 16; dirs++) {
		fresh(); snd_cli_pack(pack); snd_manifest(pack);
		char rel[512]; int n = snprintf(rel,sizeof(rel),"%s",pack);
		for(unsigned i = 0; i < dirs; i++) n += snprintf(rel + n,sizeof(rel) - (size_t)n,"/d");
		snprintf(rel + n,sizeof(rel) - (size_t)n,"/x.png"); text(rel,"test");
		const char* choice = selected ? pack : "assets";
		snd_config(choice, choice); snd_migrate();
		if(dirs == 15) snd_check(pack, true, choice, choice, "R4-1 depth 16 inside the bound");
		else {
			snd_check(pack, false, "assets", "assets", "R4-1 manifest pack with a depth-17 file");
			assert(!present("apps/cavex-recrafted/texturepacks/beta-1.7.3"));
			assert(receipt_has("excluded "));
		}
		unchanged(rel,"test");
		/* fresh() removes 16 levels only (test_fixture_rm_rf): take the lower
		 * half of both chains away first, or the next round finds leftovers. */
		const char* tops[] = {"", "apps/cavex-recrafted/"};
		for(unsigned t = 0; t < 2; t++) {
			char deep[1024];
			snprintf(deep,sizeof(deep),"%s/%s%s/d/d/d/d/d/d/d/d",root,tops[t],pack);
			test_fixture_rm_rf(deep);
		}
	}
	puts("PASS SNDSTICK r4-1 manifest_pack_obeys_depth_limit: valid manifest + depth-17 file -> not published, choice falls back; depth 16 still moves");
}
static void snd_choice(const char* key, char out[256]) {
	char path[1024]; snprintf(path,sizeof(path),"%s/config.json",home);
	JSON_Value* v = json_parse_file(path); JSON_Object* o = json_object(v); assert(o);
	const char* value = json_object_dotget_string(o,key); assert(value);
	snprintf(out,256,"%s",value); json_value_free(v);
}
/* 2 (B): two selected packs with one folder name and different bytes each get
 * their own destination, and each config key follows ITS source. A power cut
 * at any boundary (also right after a pack is published) ends the same. */
static void same_basename_keeps_both_choices(void) {
	unsigned cuts = 0;
	for(int cut = 0; cut < 120; cut++) {
		fresh();
		snd_cli_pack("texturepacks/Beta"); text("texturepacks/Beta/terrain.png","root textures");
		snd_cli_pack("apps/CavEX/texturepacks/Beta");
		text("apps/CavEX/texturepacks/Beta/sound/step/grass1.ogg","app sounds");
		snd_config("texturepacks/Beta","sd:/apps/CavEX/texturepacks/Beta");
		struct storage_migration r;
		storage_migrate_test_cut_after(cut);
		bool completed = storage_migrate(root,home,"sndr4",&r,NULL);
		storage_migrate_test_cut_after(0);
		if(!completed) {
			assert(cut && r.error == EINTR); cuts++;
			assert(checked_migrate(root,home,"sndr4-restart",&r,NULL));
		}
		char texture[256], audio[256], rel[640];
		snd_choice("paths.texturepack",texture); snd_choice("paths.audiopack",audio);
		if(strcmp(texture,"texturepacks/Beta") || strcmp(audio,"texturepacks/Beta-2") || r.conflicts) {
			fprintf(stderr,"SNDSTICK R4-2 cut=%d: texturepack '%s' audiopack '%s' conflicts=%u\n",
				cut,texture,audio,r.conflicts);
			assert(0);
		}
		snprintf(rel,sizeof(rel),"apps/cavex-recrafted/%s/terrain.png",texture); unchanged(rel,"root textures");
		snprintf(rel,sizeof(rel),"apps/cavex-recrafted/%s/sound/step/grass1.ogg",audio); unchanged(rel,"app sounds");
		assert(!present("apps/cavex-recrafted/texturepacks/Beta-3"));
		unchanged("texturepacks/Beta/terrain.png","root textures");
		unchanged("apps/CavEX/texturepacks/Beta/sound/step/grass1.ogg","app sounds");
		assert(checked_migrate(root,home,"sndr4-second",&r,NULL)); assert(!r.copied && !r.conflicts);
		if(cut && completed) break;
		assert(cut < 119);
	}
	assert(cuts > 10);
	/* The same bytes under both names stay one folder, and both keys use it. */
	fresh(); snd_cli_pack("texturepacks/Beta"); snd_cli_pack("apps/CavEX/texturepacks/Beta");
	snd_config("texturepacks/Beta","sd:/apps/CavEX/texturepacks/Beta"); snd_migrate();
	snd_check("texturepacks/Beta", true, "texturepacks/Beta", "texturepacks/Beta", "R4-2 identical twins");
	assert(!present("apps/cavex-recrafted/texturepacks/Beta-2"));
	/* A different pack already in home under that name is never reused. */
	fresh(); snd_cli_pack("texturepacks/Beta");
	text("apps/cavex-recrafted/texturepacks/Beta/terrain.png","already here");
	snd_config("texturepacks/Beta","texturepacks/Beta"); snd_migrate();
	snd_check("texturepacks/Beta-2", true, "texturepacks/Beta-2", "texturepacks/Beta-2", "R4-2 occupied name");
	unchanged("apps/cavex-recrafted/texturepacks/Beta/terrain.png","already here");
	printf("PASS SNDSTICK r4-2 same_basename_keeps_both_choices: each key resolves to its own bytes, %u power cuts converge; twins share, an occupied name is not reused\n",cuts);
}
/* 3 (C): a pack choice that names the OTHER device is not answered by a
 * same-name folder on this one. The choice falls back, the receipt says so,
 * and the startup note is shown until it is acknowledged, then never again.
 * A fixture root that is not "usb:" stands for the SD card. */
static void foreign_device_choice_is_deferred(void) {
	const char* pack = "texturepacks/beta-1.7.3";
	fresh(); snd_cli_pack(pack); snd_config("assets","usb:/texturepacks/beta-1.7.3");
	struct storage_migration r;
	assert(checked_migrate(root,home,"sndr4",&r,NULL));
	snd_check(pack, false, "assets", "assets", "R4-3 SD lookalike of a USB choice");
	assert(!present("apps/cavex-recrafted/texturepacks/beta-1.7.3"));
	if(!r.notice_pending || !r.choice_deferred) {
		fprintf(stderr,"SNDSTICK R4-3: notice_pending=%d choice_deferred=%d\n",r.notice_pending,r.choice_deferred);
		assert(0);
	}
	assert(receipt_has("deferred pack-choice "));
	/* Not answered yet (power cut before the screen): still pending. */
	assert(checked_migrate(root,home,"sndr4",&r,NULL));
	assert(!r.copied && r.notice_pending && r.choice_deferred);
	assert(storage_migration_notice_shown(home));
	assert(checked_migrate(root,home,"sndr4",&r,NULL));
	assert(!r.notice_pending && !r.choice_deferred);
	unchanged("texturepacks/beta-1.7.3/terrain.png","test");
	/* A choice on THIS device raises no such note. */
	fresh(); snd_cli_pack(pack); snd_config("assets","sd:/texturepacks/beta-1.7.3");
	assert(checked_migrate(root,home,"sndr4",&r,NULL));
	assert(r.notice_pending && !r.choice_deferred && !receipt_has("deferred pack-choice "));
	puts("PASS SNDSTICK r4-3 foreign_device_choice_is_deferred: lookalike not copied, audio falls back, note pending until acknowledged, then never again");
}
/* 5 (Sol R199): FAT folds ASCII letter case and the game opens packs that
 * way, so a saved choice selects its folder in any letter case. The copy
 * keeps the on-card spelling and both keys name it. */
static void selected_choice_any_letter_case(void) {
	const char* names[] = {"Beta-1.7.3", "beta-1.7.3"};
	for(unsigned manifest = 0; manifest < 2; manifest++) for(unsigned d = 0; d < 2; d++) {
		char card[64], saved[64], saved_sd[80], label[96];
		snprintf(card,sizeof(card),"texturepacks/%s",names[d]);
		snprintf(saved,sizeof(saved),"texturepacks/%s",names[!d]);
		snprintf(saved_sd,sizeof(saved_sd),"sd:/%s",saved);
		snprintf(label,sizeof(label),"R4-5 saved %s, card %s, manifest=%u",names[!d],names[d],manifest);
		fresh(); snd_cli_pack(card); if(manifest) snd_manifest(card);
		snd_config(saved, saved_sd);
		struct storage_migration r;
		assert(checked_migrate(root,home,"sndr4",&r,NULL));
		snd_check(card, true, card, card, label);
		assert(r.copied == 2 && !r.conflicts && !r.skipped);
	}
	puts("PASS SNDSTICK r4-5 selected_choice_any_letter_case: lowercase choice vs Beta-1.7.3 on the card and the reverse, with and without manifest -> selected, moved, both keys follow");
}
/* Removes <base>/d/d/... (dirs levels) from the bottom up: fresh() and
 * test_fixture_rm_rf stop 16 levels down. */
static void snd_rm_chain(const char* base_rel, unsigned dirs) {
	for(unsigned keep = dirs > 10 ? dirs - 10 : 0;; keep = keep > 10 ? keep - 10 : 0) {
		char path[1024]; int n = snprintf(path,sizeof(path),"%s/%s",root,base_rel);
		for(unsigned i = 0; i < keep; i++) n += snprintf(path + n,sizeof(path) - (size_t)n,"/d");
		test_fixture_rm_rf(path);
		if(!keep) break;
	}
}
/* 6 (Sol R199): a folder already in home under the pack's name that is
 * outside the pack bounds (here 66 levels, deeper than the copier's own 64)
 * is walked on metadata first, never inventoried and never touched. For a
 * selected pack that name is simply taken and the next suffix is used; for
 * any other pack it is a recorded conflict. Migration never stops on it. */
static void occupied_deep_folder_is_skipped(void) {
	const char* occupied = "apps/cavex-recrafted/texturepacks/Beta";
	char deep[512]; int n = snprintf(deep,sizeof(deep),"%s",occupied);
	for(unsigned i = 0; i < 66; i++) n += snprintf(deep + n,sizeof(deep) - (size_t)n,"/d");
	snprintf(deep + n,sizeof(deep) - (size_t)n,"/x");
	for(unsigned selected = 0; selected < 2; selected++) {
		fresh(); snd_cli_pack("texturepacks/Beta"); snd_manifest("texturepacks/Beta");
		text(deep,"not ours");
		const char* choice = selected ? "texturepacks/Beta" : "assets";
		snd_config(choice, choice);
		struct storage_migration r;
		bool ok = storage_migrate(root,home,"sndr4",&r,NULL);
		if(!ok) {
			fprintf(stderr,"SNDSTICK R4-6 selected=%u: migration aborted error=%d path=%s\n",selected,r.error,r.path);
			snd_rm_chain(occupied,66); assert(0);
		}
		if(selected) {
			snd_check("texturepacks/Beta-2", true, "texturepacks/Beta-2", "texturepacks/Beta-2", "R4-6 selected, name occupied by a deep folder");
			assert(!r.conflicts);
		} else {
			snd_check("texturepacks/Beta-2", false, "assets", "assets", "R4-6 unselected, name occupied by a deep folder");
			assert(r.conflicts == 1 && receipt_has("conflict "));
		}
		unchanged(deep,"not ours");
		assert(!present("apps/cavex-recrafted/texturepacks/Beta/terrain.png"));
		assert(checked_migrate(root,home,"sndr4-second",&r,NULL)); assert(!r.copied);
		snd_rm_chain(occupied,66);
	}
	puts("PASS SNDSTICK r4-6 occupied_deep_folder_is_skipped: 66-level folder under the pack's name -> selected pack takes -2, other pack records a conflict, folder untouched, migration finishes");
}
/* 7 (Sol R200): the suffix search always ends. Destination lookups that fail
 * (SD I/O errors on the console) are not "occupied": the pack is given up
 * with a receipt line, its choice falls back and migration FINISHES. With
 * every name up to -99 really taken the search stops at that cap the same
 * way. Before the fix the first case never returned (run under a timeout). */
static void suffix_search_is_bounded(void) {
	struct storage_migration r;
	fresh(); snd_cli_pack("texturepacks/Beta"); world("saves/ours",5);
	snd_config("texturepacks/Beta","texturepacks/Beta");
	storage_migrate_test_lookup_error("cavex-recrafted/texturepacks/");
	bool ok = storage_migrate(root,home,"sndr4",&r,NULL);
	storage_migrate_test_lookup_error(NULL);
	assert(ok && !r.error);
	snd_check("texturepacks/Beta", false, "assets", "assets", "R4-7 failing destination lookups");
	assert(present("apps/cavex-recrafted/saves/ours/level.dat"));
	assert(receipt_has("excluded ") && r.skipped == 1 && !r.conflicts);
	assert(!present("apps/cavex-recrafted/texturepacks/Beta") && !present("apps/cavex-recrafted/texturepacks/Beta-2"));
	unchanged("texturepacks/Beta/terrain.png","test");
	/* The same for a pack no config selected: recorded, not read, finished. */
	fresh(); snd_cli_pack("texturepacks/Beta"); snd_manifest("texturepacks/Beta");
	snd_config("assets","assets");
	storage_migrate_test_lookup_error("cavex-recrafted/texturepacks/");
	ok = storage_migrate(root,home,"sndr4",&r,NULL);
	storage_migrate_test_lookup_error(NULL);
	assert(ok && !r.error && r.conflicts == 1);
	/* Every name from Beta to Beta-99 holds something else. */
	fresh(); snd_cli_pack("texturepacks/Beta"); snd_config("texturepacks/Beta","texturepacks/Beta");
	for(unsigned slot = 1; slot <= 99; slot++) {
		char rel[160];
		if(slot == 1) snprintf(rel,sizeof(rel),"apps/cavex-recrafted/texturepacks/Beta/terrain.png");
		else snprintf(rel,sizeof(rel),"apps/cavex-recrafted/texturepacks/Beta-%u/terrain.png",slot);
		text(rel,"someone else");
	}
	assert(checked_migrate(root,home,"sndr4",&r,NULL));
	snd_check("texturepacks/Beta-100", false, "assets", "assets", "R4-7 names up to -99 taken");
	assert(receipt_has("excluded ") && r.skipped == 1 && !r.conflicts);
	unchanged("apps/cavex-recrafted/texturepacks/Beta-99/terrain.png","someone else");
	/* One below the cap still publishes. */
	fresh(); snd_cli_pack("texturepacks/Beta"); snd_config("texturepacks/Beta","texturepacks/Beta");
	for(unsigned slot = 1; slot <= 98; slot++) {
		char rel[160];
		if(slot == 1) snprintf(rel,sizeof(rel),"apps/cavex-recrafted/texturepacks/Beta/terrain.png");
		else snprintf(rel,sizeof(rel),"apps/cavex-recrafted/texturepacks/Beta-%u/terrain.png",slot);
		text(rel,"someone else");
	}
	snd_migrate();
	snd_check("texturepacks/Beta-99", true, "texturepacks/Beta-99", "texturepacks/Beta-99", "R4-7 -99 free");
	puts("PASS SNDSTICK r4-7 suffix_search_is_bounded: failing lookups and 99 taken names both end with the pack given up, the choice on its fallback and migration finished; -99 is the last name tried");
}
/* 8 (Sol R200): a folder in home under an UNSELECTED pack's name that passes
 * the walk but whose bytes will not read is a recorded conflict, untouched;
 * migration goes on. */
static void unreadable_occupant_is_a_conflict(void) {
	struct storage_migration r;
	fresh(); snd_cli_pack("texturepacks/Beta"); snd_manifest("texturepacks/Beta");
	world("saves/ours",5); snd_config("assets","assets");
	text("apps/cavex-recrafted/texturepacks/Beta/terrain.png","occupant");
	if(!deny_reads("apps/cavex-recrafted/texturepacks/Beta/terrain.png")) {
		puts("SKIP SNDSTICK r4-8: cannot deny reads here"); return;
	}
	bool ok = storage_migrate(root,home,"sndr4",&r,NULL);
	allow_reads("apps/cavex-recrafted/texturepacks/Beta/terrain.png");
	if(!ok) { fprintf(stderr,"SNDSTICK R4-8: migration aborted error=%d path=%s\n",r.error,r.path); assert(0); }
	assert(r.conflicts == 1 && receipt_has("conflict ") && r.copied == 2);
	assert(present("apps/cavex-recrafted/saves/ours/level.dat") && present("apps/cavex-recrafted/config.json"));
	unchanged("apps/cavex-recrafted/texturepacks/Beta/terrain.png","occupant");
	assert(!present("apps/cavex-recrafted/texturepacks/Beta/sound"));
	puts("PASS SNDSTICK r4-8 unreadable_occupant_is_a_conflict: occupant passes the walk, its bytes will not read -> conflict recorded, folder untouched, world and config still move");
}
/* 4 (D): pc_pack_hash_and_copy_share_source_open is PENDING. The PC no-follow
 * hardening was deferred by the plan (Wii libfat has no links; the PC entry
 * documents the stable-source requirement), so there is no test body yet. */
static void sndstick_r4(const char* only) {
	if(!only || *only == '1') manifest_pack_obeys_depth_limit();
	if(!only || *only == '2') same_basename_keeps_both_choices();
	if(!only || *only == '3') foreign_device_choice_is_deferred();
	if(!only || *only == '5') selected_choice_any_letter_case();
	if(!only || *only == '6') occupied_deep_folder_is_skipped();
	if(!only || *only == '7') suffix_search_is_bounded();
	if(!only || *only == '8') unreadable_occupant_is_a_conflict();
	puts("PENDING SNDSTICK r4-4 pc_pack_hash_and_copy_share_source_open: not written, plan item D deferred");
}
/* MIGRATESPEED (maintainer 2026-11-19 "Speed it up", diag option b' + c1).
 * Every content read storage_migrate.c makes is reported to this recorder
 * (storage_migrate_test_read_hook), so the tests count passes per file. */
static struct { int kind; char path[700]; } ms_reads[4096];
static unsigned ms_read_count;
static void ms_note(int kind, const char* path) {
	assert(ms_read_count < sizeof(ms_reads)/sizeof(ms_reads[0]));
	ms_reads[ms_read_count].kind = kind;
	snprintf(ms_reads[ms_read_count].path, sizeof(ms_reads[0].path), "%s", path);
	ms_read_count++;
}
static void ms_arm(bool recheck) {
	ms_read_count = 0;
	storage_migrate_test_read_hook(ms_note);
	storage_migrate_test_source_recheck(recheck);
}
static void ms_disarm(void) {
	storage_migrate_test_read_hook(NULL);
	storage_migrate_test_source_recheck(true);
}
/* Passes over a file's whole content (parsing a small metadata file and
 * hashing the transaction's own record files are not content passes). */
static bool ms_content(int kind) {
	return kind == STORAGE_READ_HASH || kind == STORAGE_READ_COPY
		|| kind == STORAGE_READ_READBACK || kind == STORAGE_READ_RECHECK;
}
static unsigned ms_passes(const char* path_part, int kind) {
	unsigned n = 0;
	for(unsigned i = 0; i < ms_read_count; i++)
		if(strstr(ms_reads[i].path, path_part)
		   && (kind < 0 ? ms_content(ms_reads[i].kind) : ms_reads[i].kind == kind)) n++;
	return n;
}
static void ms_dump(const char* path_part) {
	for(unsigned i = 0; i < ms_read_count; i++)
		if(strstr(ms_reads[i].path, path_part))
			fprintf(stderr, "  read kind=%d %s\n", ms_reads[i].kind, ms_reads[i].path);
}
static const char* const ms_pack = "texturepacks/beta-1.7.3";
static const char* const ms_pack_files[] = {"/terrain.png", "/gui/items.png", "/sound/step/grass1.ogg",
	"/sound/step/grass2.ogg", "/music/calm1.ogg", "/records/13.ogg"};
static void ms_copy_fixture(void) {
	fresh();
	snd_cli_pack(ms_pack); snd_config(ms_pack, ms_pack);          /* selected, no manifest */
	text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned"); /* manifest pack */
	world("saves/ours", 5); text("saves/ours/region/r.0.0.mcr","region-bytes");
}
/* 1: a copied file is read three times: once from the old folder (hashed in
 * the same pass that writes it), once back right after it is written, and
 * once more when the whole staged copy is walked after its last file is
 * closed (r2). The PC-only source re-hash is a fourth, separately counted
 * pass; the console build does not have it. */
static void migspeed_two_reads_per_copied_file(void) {
	for(unsigned recheck = 0; recheck < 2; recheck++) {
		ms_copy_fixture(); ms_arm(recheck);
		struct storage_migration r;
		assert(checked_migrate(root,home,"migspeed",&r,NULL));
		ms_disarm();
		assert(r.copied == 4 && !r.conflicts);
		const char* files[16]; unsigned count = 0; char names[8][128];
		for(unsigned i = 0; i < 6; i++) {
			snprintf(names[i],sizeof(names[i]),"%s",ms_pack_files[i]); files[count++] = names[i];
		}
		files[count++] = "/r.0.0.mcr"; files[count++] = "/c.0.0.1.bin"; files[count++] = "/level.dat";
		for(unsigned i = 0; i < count; i++) {
			unsigned all = ms_passes(files[i], -1);
			unsigned copy = ms_passes(files[i], STORAGE_READ_COPY);
			unsigned back = ms_passes(files[i], STORAGE_READ_READBACK);
			unsigned again = ms_passes(files[i], STORAGE_READ_RECHECK);
			unsigned staged = ms_passes(files[i], STORAGE_READ_HASH);
			/* owned/terrain.png shares the name "/terrain.png": two files. */
			unsigned n = !strcmp(files[i], "/terrain.png") ? 2 : 1;
			/* MIGRATE-CACHE-FIX r3: `staged` counts the hash-only passes: the
			 * walk of the staged copy and the walk of the published copy (both
			 * read from the card itself on the console): 2 per file, 4 in all. */
			if(all != (4 + recheck) * n || copy != n || back != n || staged != 2 * n || again != recheck * n) {
				fprintf(stderr, "MIGSPEED %s (recheck=%u): %u content passes (copy %u, read-back %u, staged + published scan %u, re-hash %u), want %u\n",
					files[i], recheck, all, copy, back, staged, again, (4 + recheck) * n);
				ms_dump(files[i]); assert(0);
			}
		}
		/* The only hash-only passes are the final walk of the staged copy (r2)
		 * and (MIGRATE-CACHE-FIX r3) the walk of the published copy, 11 files
		 * each: no old file is hashed on its own. */
		assert(ms_passes("payload/", STORAGE_READ_HASH) == 11);
		assert(ms_passes("apps/cavex-recrafted/texturepacks/", STORAGE_READ_HASH) == 8
			&& ms_passes("apps/cavex-recrafted/saves/", STORAGE_READ_HASH) == 3);
		assert(ms_passes("texturepacks/", STORAGE_READ_HASH) == 8 && ms_passes("saves/", STORAGE_READ_HASH) == 3);
		for(unsigned i = 0; i < 6; i++) {
			char rel[512]; snprintf(rel,sizeof(rel),"apps/cavex-recrafted/%s%s",ms_pack,ms_pack_files[i]);
			unchanged(rel,"test");
			snprintf(rel,sizeof(rel),"%s%s",ms_pack,ms_pack_files[i]); unchanged(rel,"test");
		}
		unchanged("apps/cavex-recrafted/texturepacks/owned/terrain.png","test");
		unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
		snd_check(ms_pack, true, ms_pack, ms_pack, "MIGSPEED copy");
		assert(receipt_has("copied ") && receipt_has("selected pack ") && receipt_has("F 12 "));
		assert(storage_migration_notice_shown(home));
		second_boot(&r);
	}
	puts("PASS MIGSPEED 1 reads_per_copied_file: selected pack, manifest pack and world files = 1 copy pass + 1 read-back + 1 final staged-copy scan + 1 published-copy scan each (console setting), +1 source re-hash on PC only; no other hash pass");
}
/* 2 (c1): a destination of the same name whose file names or sizes differ is
 * a conflict decided from metadata: no byte of either copy is read. Equal
 * names and sizes are still told apart (identical / conflict) by SHA-256. */
static void migspeed_size_conflict_reads_nothing(void) {
	fresh();
	world("saves/ours", 5); text("saves/ours/region/r.0.0.mcr","region-bytes");
	world("apps/cavex-recrafted/saves/ours", 5);
	text("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes-played-on");
	text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned");
	text("apps/cavex-recrafted/texturepacks/owned/terrain.png","other!"); snd_manifest("apps/cavex-recrafted/texturepacks/owned");
	ms_arm(false);
	struct storage_migration r;
	assert(checked_migrate(root,home,"migspeed",&r,NULL));
	ms_disarm();
	unsigned world_reads = ms_passes("saves/ours", -1), pack_reads = ms_passes("texturepacks/owned", -1);
	if(world_reads || pack_reads || r.conflicts != 2 || r.copied) {
		fprintf(stderr, "MIGSPEED size conflict: %u world + %u pack content passes (want 0), conflicts=%u copied=%u\n",
			world_reads, pack_reads, r.conflicts, r.copied);
		ms_dump("saves/ours"); ms_dump("texturepacks/owned"); assert(0);
	}
	assert(r.notice_pending);
	assert(sr_receipt_contains("conflict ") && sr_receipt_contains("(names or sizes differ; contents not read)"));
	assert(sr_receipt_contains("kept destination inventory") && sr_receipt_contains("S 12 region/r.0.0.mcr")
		&& sr_receipt_contains("S 22 region/r.0.0.mcr"));
	unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes-played-on");
	unchanged("texturepacks/owned/terrain.png","test");
	unchanged("apps/cavex-recrafted/texturepacks/owned/terrain.png","other!");
	/* Same names and sizes, different bytes: only the hashes can tell. */
	fresh();
	world("saves/ours", 5); text("saves/ours/region/r.0.0.mcr","region-bytes");
	world("apps/cavex-recrafted/saves/ours", 5);
	text("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","REGION-BYTES");
	ms_arm(false);
	assert(checked_migrate(root,home,"migspeed",&r,NULL));
	ms_disarm();
	assert(r.conflicts == 1 && !r.copied);
	assert(ms_passes("/r.0.0.mcr", STORAGE_READ_HASH) == 2 && !ms_passes("/r.0.0.mcr", STORAGE_READ_COPY));
	assert(sr_receipt_contains("conflict ") && !sr_receipt_contains("contents not read") && sr_receipt_contains("F 12 "));
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","REGION-BYTES");
	/* Same names, sizes and bytes: identical, as before. */
	fresh();
	world("saves/ours", 5); text("saves/ours/region/r.0.0.mcr","region-bytes");
	world("apps/cavex-recrafted/saves/ours", 5);
	text("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
	assert(checked_migrate(root,home,"migspeed",&r,NULL));
	assert(!r.conflicts && !r.copied && r.notice_pending && receipt_has("identical "));
	puts("PASS MIGSPEED 2 size_conflict_reads_nothing: world + manifest pack with different sizes at the destination = conflict, 0 content reads, both copies untouched, receipt says what was compared; equal sizes still hashed (conflict / identical)");
}
/* 3: a file that reaches the card wrong is still caught by the read-back with
 * the source re-hash off (the console setting): nothing is published, the
 * original is untouched, the next start copies it. Each file of a world and
 * of a manifest pack in turn. */
static void migspeed_bad_write_never_published(void) {
	unsigned caught = 0;
	for(int nth = 1; nth <= 4; nth++) {
		fresh();
		world("saves/ours", 5); text("saves/ours/region/r.0.0.mcr","region-bytes");
		text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned");
		ms_arm(false);
		storage_migrate_test_corrupt_copy(nth);
		struct storage_migration r;
		bool ok = storage_migrate(root,home,"migspeed-corrupt",&r,NULL);
		storage_migrate_test_corrupt_copy(0);
		ms_disarm();
		/* Files 1-3 are the world's (level.dat, quarantine image, region);
		 * file 4 is the pack's manifest (sorted before terrain.png). */
		assert(!ok && r.error);
		assert(ms_passes(nth <= 3 ? "payload" : "payload/.cavewii-pack.json", STORAGE_READ_READBACK) >= 1);
		if(nth <= 3) assert(!present("apps/cavex-recrafted/saves/ours"));
		assert(!present("apps/cavex-recrafted/texturepacks/owned"));
		assert(!present("apps/cavex-recrafted/.migration-v1/complete.txt"));
		unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
		unchanged("saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
		unchanged("texturepacks/owned/terrain.png","test");
		caught++;
		assert(checked_migrate(root,home,"migspeed-retry",&r,NULL));
		assert(r.copied == 2 - (nth > 3) && !r.conflicts);
		unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
		unchanged("apps/cavex-recrafted/saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
		unchanged("apps/cavex-recrafted/texturepacks/owned/terrain.png","test");
	}
	assert(caught == 4);
	puts("PASS MIGSPEED 3 bad_write_never_published: a byte flipped on the card in each of 4 files (world x3, manifest pack) is caught by the read-back with the source re-hash off; nothing published, originals untouched, retry copies");
}
/* 4: a pack whose manifest is well formed but does not describe its bytes is
 * still excluded (the proof now comes from the hashes of the copy pass); its
 * private copy is removed, so the next pack still publishes. */
static void migspeed_manifest_proven_from_copy(void) {
	fresh();
	text("texturepacks/edited/terrain.png","tesT"); snd_manifest("texturepacks/edited");
	text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned");
	/* A row the inventory does not spell exactly is looked up the old way,
	 * by opening the row's path: the filesystem decides (r2). Only a
	 * case-folding host can show that. */
	unsigned folded = 0;
#ifdef _WIN32
	folded = 1;
	text("texturepacks/shout/TERRAIN.PNG","test"); snd_manifest("texturepacks/shout");
#endif
	ms_arm(false);
	struct storage_migration r;
	assert(checked_migrate(root,home,"migspeed",&r,NULL));
	ms_disarm();
	assert(r.copied == 1 + folded && r.skipped == 1 && !r.conflicts);
	assert(!present("apps/cavex-recrafted/texturepacks/edited"));
	assert(present("apps/cavex-recrafted/texturepacks/owned/terrain.png"));
	assert(!folded || present("apps/cavex-recrafted/texturepacks/shout/TERRAIN.PNG"));
	assert(receipt_has("excluded "));
	unchanged("texturepacks/edited/terrain.png","tesT");
	/* One read of each old file (the copy pass). MIGRATE-CACHE-FIX r3: the
	 * published pack is read once more, in home, from the card itself; that
	 * path also ends in "texturepacks/owned/terrain.png". The edited pack is
	 * never published, so it has no such pass. */
	assert(ms_passes("texturepacks/owned/terrain.png", STORAGE_READ_COPY) == 1
		&& ms_passes("apps/cavex-recrafted/texturepacks/owned/terrain.png", STORAGE_READ_HASH) == 1
		&& ms_passes("texturepacks/owned/terrain.png", -1) == 2
		&& ms_passes("texturepacks/edited/terrain.png", -1) == 1);
	assert(storage_migration_notice_shown(home));
	second_boot(&r);
	/* The same pack meeting a same-size destination: hashes are in hand, so
	 * the verdict is the old one (excluded), not a conflict. */
	fresh();
	text("texturepacks/edited/terrain.png","tesT"); snd_manifest("texturepacks/edited");
	text("apps/cavex-recrafted/texturepacks/edited/terrain.png","test"); snd_manifest("apps/cavex-recrafted/texturepacks/edited");
	assert(checked_migrate(root,home,"migspeed",&r,NULL));
	assert(!r.copied && r.skipped == 1 && !r.conflicts);
	unchanged("apps/cavex-recrafted/texturepacks/edited/terrain.png","test");
	puts("PASS MIGSPEED 4 manifest_proven_from_copy: manifest proof from copy-pass hashes (1 source read), edited pack excluded + private copy removed, a row spelled in another letter case is looked up by the filesystem as before (case-folding hosts), later packs publish");
}
static unsigned ms_progress_calls; static uint32_t ms_progress_ms[STORAGE_MS_COUNT];
static void ms_progress(const struct storage_migration_progress* p, void* user) {
	(void)user; ms_progress_calls++;
	for(unsigned i = 0; i < STORAGE_MS_COUNT; i++) {
		assert(p->phase_ms[i] >= ms_progress_ms[i]); /* running totals */
		ms_progress_ms[i] = p->phase_ms[i];
	}
}
/* 5: per-phase milliseconds reach the observer, the result and the receipt. */
static void migspeed_phase_counters(void) {
	ms_copy_fixture();
	static char payload[2 * 1024 * 1024]; memset(payload, 'q', sizeof(payload));
	put("saves/ours/region/r.0.1.mcr", payload, sizeof(payload));
	ms_progress_calls = 0; memset(ms_progress_ms, 0, sizeof(ms_progress_ms));
	struct storage_migration r;
	assert(storage_migrate_with_progress(root,home,"migspeed",&r,NULL,ms_progress,NULL));
	assert(ms_progress_calls > 4);
	char* bytes = receipt_bytes_raw(); const char* line = strstr(bytes, "\ntiming ");
	assert(line);
	unsigned v[STORAGE_MS_COUNT];
	assert(sscanf(line, "\ntiming scan_ms=%u hash_ms=%u copy_ms=%u readback_ms=%u publish_ms=%u screen_ms=%u\n",
		&v[0],&v[1],&v[2],&v[3],&v[4],&v[5]) == 6);
	for(unsigned i = 0; i < STORAGE_MS_COUNT; i++) {
		assert(v[i] == r.phase_ms[i] && r.phase_ms[i] >= ms_progress_ms[i] && v[i] < 600000);
	}
	/* The timing line sits before the summary, which stays the last line. */
	const char* summary = strstr(bytes, "\nsummary copied="); assert(summary && summary > line);
	assert(!strchr(summary + 1, '\n')[1]);
	free(bytes);
	assert(storage_migration_notice_shown(home));
	second_boot(&r);
	puts("PASS MIGSPEED 5 phase_counters: scan/hash/copy/readback/publish/screen ms are running totals for the observer, final in the result and in one receipt 'timing' line before the summary");
}
/* 6 (r2, Sol R210): the per-file read-back can be answered from the sector
 * cache on the console. Damage that only shows once the file is read from
 * the card again is caught by the walk of the whole staged copy after its
 * last file is closed: nothing is published, the next start copies.
 * PC CANNOT TEST the cache itself: there is no libfat cache here. The hook
 * flips a byte after the file's own read-back passed, which is what a
 * cache-answered read-back followed by a bad card looks like to the code. */
static void migspeed_staged_scan_catches_late_damage(void) {
	for(int nth = 1; nth <= 4; nth++) {
		fresh();
		world("saves/ours", 5); text("saves/ours/region/r.0.0.mcr","region-bytes");
		text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned");
		ms_arm(false);
		storage_migrate_test_corrupt_after_readback(nth);
		struct storage_migration r;
		bool ok = storage_migrate(root,home,"migspeed-late",&r,NULL);
		storage_migrate_test_corrupt_after_readback(0);
		ms_disarm();
		assert(!ok && r.error);
		/* Every file's own read-back passed; the staged scan is what failed. */
		assert(ms_passes("payload/", STORAGE_READ_READBACK) == (nth <= 3 ? 3u : 5u));
		assert(ms_passes("payload/", STORAGE_READ_HASH) >= 1);
		if(nth <= 3) assert(!present("apps/cavex-recrafted/saves/ours"));
		assert(!present("apps/cavex-recrafted/texturepacks/owned"));
		assert(!present("apps/cavex-recrafted/.migration-v1/complete.txt"));
		unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
		unchanged("texturepacks/owned/terrain.png","test");
		assert(checked_migrate(root,home,"migspeed-retry",&r,NULL));
		assert(r.copied == 2 - (nth > 3) && !r.conflicts && !r.space_left);
		unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
		unchanged("apps/cavex-recrafted/texturepacks/owned/terrain.png","test");
	}
	puts("PASS MIGSPEED 6 staged_scan_catches_late_damage: a byte that changes after its file's own read-back (4 files in turn) is caught by the final walk of the staged copy; nothing published, originals untouched, retry copies");
}
/* 7 (r2): a selected pack whose folder name is taken in home. The old pack is
 * hashed once for the search, the occupant once; then the ordinary copy. */
static void migspeed_occupied_slot_reads(void) {
	const char* file = "/sound/step/grass1.ogg";
	/* a: the occupant holds other bytes -> the pack takes "-2". */
	fresh(); snd_cli_pack(ms_pack); snd_config(ms_pack, ms_pack);
	text("apps/cavex-recrafted/texturepacks/beta-1.7.3/sound/step/grass1.ogg","else");
	ms_arm(false);
	struct storage_migration r;
	assert(checked_migrate(root,home,"migspeed",&r,NULL));
	ms_disarm();
	unsigned old_hash = 0, old_copy = 0, occupant = 0, staged_back = 0, staged_hash = 0, other = 0, published = 0;
	for(unsigned i = 0; i < ms_read_count; i++) {
		if(!strstr(ms_reads[i].path, file) || !ms_content(ms_reads[i].kind)) continue;
		bool in_home = strstr(ms_reads[i].path, "cavex-recrafted/texturepacks/") != NULL;
		bool in_stage = strstr(ms_reads[i].path, "payload/") != NULL;
		/* MIGRATE-CACHE-FIX r3: the published copy ("-2") is read once more,
		 * from the card itself, before it counts. */
		if(in_home && ms_reads[i].kind == STORAGE_READ_HASH && strstr(ms_reads[i].path, "beta-1.7.3-2/")) published++;
		else if(in_home && ms_reads[i].kind == STORAGE_READ_HASH) occupant++;
		else if(in_stage && ms_reads[i].kind == STORAGE_READ_READBACK) staged_back++;
		else if(in_stage && ms_reads[i].kind == STORAGE_READ_HASH) staged_hash++;
		else if(!in_home && !in_stage && ms_reads[i].kind == STORAGE_READ_HASH) old_hash++;
		else if(!in_home && !in_stage && ms_reads[i].kind == STORAGE_READ_COPY) old_copy++;
		else other++;
	}
	if(old_hash != 1 || old_copy != 1 || occupant != 1 || staged_back != 1 || staged_hash != 1 || published != 1 || other) {
		fprintf(stderr, "MIGSPEED occupied slot: old hash %u copy %u, occupant %u, staged read-back %u scan %u, published scan %u, other %u (want 1 1 1 1 1 1 0)\n",
			old_hash, old_copy, occupant, staged_back, staged_hash, published, other);
		ms_dump(file); assert(0);
	}
	assert(r.copied == 2 && !r.conflicts);
	unchanged("apps/cavex-recrafted/texturepacks/beta-1.7.3/sound/step/grass1.ogg","else");
	unchanged("apps/cavex-recrafted/texturepacks/beta-1.7.3-2/sound/step/grass1.ogg","test");
	snd_check("texturepacks/beta-1.7.3-2", true, "texturepacks/beta-1.7.3-2", "texturepacks/beta-1.7.3-2", "MIGSPEED occupied slot");
	/* b: the occupant holds exactly these bytes (this pack's own publication
	 * before a power cut): identical, one hash each side, no copy. */
	fresh(); snd_cli_pack(ms_pack); snd_config(ms_pack, ms_pack);
	snd_cli_pack("apps/cavex-recrafted/texturepacks/beta-1.7.3");
	ms_arm(false);
	assert(checked_migrate(root,home,"migspeed",&r,NULL));
	ms_disarm();
	/* MIGRATE-CACHE-FIX r3: +1, the occupant is read from the card itself
	 * before "identical" is recorded (on PC the default card view is the same
	 * path, so it shows up as a third hash pass of this file name). */
	assert(ms_passes(file, STORAGE_READ_HASH) == 3 && ms_passes(file, -1) == 3);
	assert(r.copied == 1 && !r.conflicts && receipt_has("identical "));
	assert(!present("apps/cavex-recrafted/texturepacks/beta-1.7.3-2"));
	snd_check(ms_pack, true, ms_pack, ms_pack, "MIGSPEED occupied slot identical");
	puts("PASS MIGSPEED 7 occupied_slot_reads: selected pack with its folder name taken = old pack hashed once + occupant once, then copy + read-back + staged scan + published scan (takes -2); identical occupant = one hash each side + one card read of the occupant, no copy");
}
static bool ms_meta_has(const char* name, const char* needle) {
	char path[1024], line[1536]; bool found = false;
	snprintf(path,sizeof(path),"%s/.migration-v1/%s",home,name);
	FILE* f = fopen(path,"rb"); if(!f) return false;
	while(fgets(line,sizeof(line),f)) if(strstr(line,needle)) found = true;
	fclose(f); return found;
}
/* 8 (r2, Sol R210): no room, or a write the card refuses, costs one item its
 * move and never the start of the game. */
static void migspeed_no_space_never_blocks(void) {
	static char payload[2 * 1024 * 1024]; memset(payload, 's', sizeof(payload));
	struct storage_migration r;
	/* a: checked before a byte is copied. 1 MB free: the 2 MB world cannot
	 * fit, the small pack and the config can. */
	fresh();
	world("saves/big", 5); put("saves/big/region/r.0.0.mcr", payload, sizeof(payload));
	text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned");
	text("apps/CavEX/config.json",config);
	storage_migrate_test_free_space(1024 * 1024);
	ms_arm(false);
	assert(checked_migrate(root,home,"migspeed-space",&r,NULL));
	assert(r.copied == 2 && r.space_left == 1 && r.worlds_left == 1 && !r.conflicts && !r.error);
	assert(!ms_passes("saves/big", -1));                 /* nothing of it was read */
	assert(!present("apps/cavex-recrafted/saves/big"));
	assert(present("apps/cavex-recrafted/texturepacks/owned/terrain.png") && present("apps/cavex-recrafted/config.json"));
	assert(receipt_has("not moved: no space ") && receipt_has("not-moved world "));
	assert(ms_meta_has("space-wait.txt","free 1048576") && ms_meta_has("space-wait.txt","saves/big"));
	assert(storage_migration_notice_shown(home) && storage_migration_left_shown(home));
	/* Next start, same free space: the item is not tried again -- not read,
	 * not copied, no new attempt. */
	ms_read_count = 0;
	assert(checked_migrate(root,home,"migspeed-space",&r,NULL));
	assert(!r.copied && !ms_passes("saves/big", -1) && !ms_passes("saves/big", STORAGE_READ_META));
	assert(!present("apps/cavex-recrafted/saves/big"));
	/* Free space grew, but not enough for it: still not tried. */
	storage_migrate_test_free_space(1024 * 1024 + 4096);
	assert(checked_migrate(root,home,"migspeed-space",&r,NULL));
	assert(!r.copied && !ms_passes("saves/big", -1));
	/* Room now: it moves, the list is gone, its receipt is kept. */
	storage_migrate_test_free_space(64ll * 1024 * 1024);
	assert(checked_migrate(root,home,"migspeed-space",&r,NULL));
	ms_disarm();
	assert(r.copied == 1 && !r.space_left && r.notice_pending);
	assert(present("apps/cavex-recrafted/saves/big/region/r.0.0.mcr"));
	assert(!present("apps/cavex-recrafted/.migration-v1/space-wait.txt"));
	assert(ms_meta_has("complete-space-1.txt","copied "));
	assert(present("saves/big/region/r.0.0.mcr"));
	storage_migrate_test_free_space(64ll * 1024 * 1024);
	assert(checked_migrate(root,home,"migspeed-space",&r,NULL)); assert(!r.copied);
	/* b: the card says "full" in the middle of a file although the check
	 * passed. The partial private copy is removed; the next item moves. */
	for(unsigned pass = 0; pass < 2; pass++) {
		fresh();
		world("saves/big", 5); put("saves/big/region/r.0.0.mcr", payload, sizeof(payload));
		world("saves/small", 5);
		text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned");
		storage_migrate_test_free_space(64ll * 1024 * 1024);
		storage_migrate_test_write_error(40, pass ? EIO : ENOSPC); /* inside big's 2 MB region file */
		assert(checked_migrate(root,home,"migspeed-write",&r,NULL));
		storage_migrate_test_write_error(0, 0);
		assert(r.copied == 2 && r.space_left == 1 && r.worlds_left == 1 && !r.error);
		assert(!present("apps/cavex-recrafted/saves/big"));
		assert(!present("apps/cavex-recrafted/.migration-v1/attempt-0/payload"));
		assert(present("apps/cavex-recrafted/saves/small/level.dat"));
		assert(present("apps/cavex-recrafted/texturepacks/owned/terrain.png"));
		assert(receipt_has(pass ? "not moved: write failed " : "not moved: no space "));
		assert(ms_meta_has("space-wait.txt","saves/big") && !ms_meta_has("space-wait.txt","saves/small"));
		/* Same free space next start: not tried again. More: it moves. */
		ms_arm(false);
		assert(checked_migrate(root,home,"migspeed-write",&r,NULL));
		assert(!r.copied && !ms_passes("saves/big", -1));
		storage_migrate_test_free_space(96ll * 1024 * 1024);
		assert(checked_migrate(root,home,"migspeed-write",&r,NULL));
		ms_disarm();
		assert(r.copied == 1 && present("apps/cavex-recrafted/saves/big/region/r.0.0.mcr"));
	}
	/* c: not even the move's own folder can be made (home's .migration-v1 is
	 * a file here): the start is not refused. */
	fresh(); world("saves/ours", 5);
	text("apps/cavex-recrafted/.migration-v1","in the way");
	assert(storage_migrate(root,home,"migspeed-book",&r,NULL));
	assert(r.space_left == 1 && !r.notice_pending && !r.copied);
	unchanged("saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
	storage_migrate_test_free_space(-1);
	puts("PASS MIGSPEED 8 no_space_never_blocks: item that cannot fit is skipped unread ('not moved: no space'), others + config move, start succeeds; not retried until free space is above the recorded value and enough, then moved (complete-space-1.txt); ENOSPC / EIO mid-file = private copy removed, next item moves; bookkeeping write failure does not refuse the start");
}
/* 9 (r2, Sol R210): a FAT rename cut in half leaves the staged entry and the
 * published copy on the same clusters. Cleanup must leave that staged entry
 * alone. PC has no shared clusters: the hook makes the staged entry count as
 * such a twin (on the console the test is st_ino == st_ino, the start
 * cluster); without the hook the same leftover is removed as before. */
static void migspeed_rename_twin_is_kept(void) {
	struct storage_migration r;
	/* First start after the cut: the world is published, no receipt yet. */
	fresh(); world("saves/ours", 5); text("saves/ours/region/r.0.0.mcr","region-bytes");
	world("apps/cavex-recrafted/saves/ours", 5);
	text("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
	world("apps/cavex-recrafted/.migration-v1/attempt-0/payload", 5);
	text("apps/cavex-recrafted/.migration-v1/attempt-0/payload/region/r.0.0.mcr","region-bytes");
	text("apps/cavex-recrafted/.migration-v1/attempt-0/inventory","stale record");
	storage_migrate_test_alias("attempt-0/payload", "saves/ours");
	assert(checked_migrate(root,home,"migspeed-twin",&r,NULL));
	assert(!r.copied && !r.conflicts && receipt_has("identical "));
	unchanged("apps/cavex-recrafted/.migration-v1/attempt-0/payload/region/r.0.0.mcr","region-bytes");
	unchanged("apps/cavex-recrafted/.migration-v1/attempt-0/payload/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-0/inventory")); /* ordinary leftovers still go */
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
	assert(receipt_has("kept staged entry "));
	/* Every later start leaves it too, and still starts. */
	assert(storage_migration_notice_shown(home));
	assert(checked_migrate(root,home,"migspeed-twin",&r,NULL));
	unchanged("apps/cavex-recrafted/.migration-v1/attempt-0/payload/region/r.0.0.mcr","region-bytes");
	/* A cut receipt rename: attempt-N/receipt.txt and complete.txt. */
	text("apps/cavex-recrafted/.migration-v1/attempt-7/receipt.txt","twin of the receipt");
	storage_migrate_test_alias("attempt-7/receipt.txt", "complete.txt");
	assert(checked_migrate(root,home,"migspeed-twin",&r,NULL));
	unchanged("apps/cavex-recrafted/.migration-v1/attempt-7/receipt.txt","twin of the receipt");
	/* Not a twin (hook off): the same leftovers are removed, as before. */
	storage_migrate_test_alias(NULL, NULL);
	assert(checked_migrate(root,home,"migspeed-twin",&r,NULL));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-0"));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-7"));
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
	puts("PASS MIGSPEED 9 rename_twin_is_kept: a staged folder / receipt that shares its clusters with the published copy (simulated) is never unlinked, is written down, the move uses the next attempt-N and finishes; ordinary leftovers are still removed");
}
/* a (r3, Sol R211). */
static void migspeed_r3(void) {
	struct storage_migration r;
	/* Home's saves/ cannot be made because the card is full (ENOSPC): every
	 * world is written down as not moved, the pack and the config still move,
	 * the start is not refused. (Any other refusal of that folder still fails
	 * closed: "real filesystem refusal" test in main.) */
	fresh();
	world("saves/ours", 5); world("saves/second", 5);
	text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned");
	text("apps/CavEX/config.json",config);
	storage_migrate_test_mkdir_error("cavex-recrafted/saves", ENOSPC);
	ms_arm(false);
	assert(checked_migrate(root,home,"migspeed-folder",&r,NULL));
	ms_disarm();
	storage_migrate_test_mkdir_error(NULL, 0);
	assert(r.copied == 2 && r.space_left == 2 && r.worlds_left == 2 && !r.error);
	assert(!ms_passes("saves/ours", -1) && !ms_passes("saves/second", -1));
	assert(receipt_has("not moved: no space ") && receipt_has("copied "));
	assert(present("apps/cavex-recrafted/texturepacks/owned/terrain.png") && present("apps/cavex-recrafted/config.json"));
	assert(!present("apps/cavex-recrafted/saves"));
	unchanged("saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
	assert(ms_meta_has("space-wait.txt","saves/ours") && ms_meta_has("space-wait.txt","saves/second"));
	/* A published world whose own name starts with "attempt-" is compared
	 * like any other. */
	fresh(); world("saves/attempt-1", 5);
	assert(checked_migrate(root,home,"migspeed-twin",&r,NULL)); assert(r.copied == 1);
	assert(storage_migration_notice_shown(home));
	world("apps/cavex-recrafted/.migration-v1/attempt-3/payload", 5);
	storage_migrate_test_alias("attempt-3/payload", "saves/attempt-1");
	assert(checked_migrate(root,home,"migspeed-twin",&r,NULL));
	storage_migrate_test_alias(NULL, NULL);
	unchanged("apps/cavex-recrafted/.migration-v1/attempt-3/payload/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
	/* A published entry that cannot be looked at is not "no twin": the
	 * staged entry is kept, and the start still succeeds. */
	text("apps/cavex-recrafted/.migration-v1/attempt-5/payload/file","staged");
	storage_migrate_test_alias("attempt-5/payload", "matches-no-published-name"); /* hosts without inode numbers: make the look happen */
	storage_migrate_test_lookup_error("cavex-recrafted/saves/attempt-1");
	assert(checked_migrate(root,home,"migspeed-twin",&r,NULL));
	storage_migrate_test_lookup_error(NULL);
	storage_migrate_test_alias(NULL, NULL);
	unchanged("apps/cavex-recrafted/.migration-v1/attempt-5/payload/file","staged");
	/* Everything can be looked at and nothing is a twin: removed. */
	assert(checked_migrate(root,home,"migspeed-twin",&r,NULL));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-5"));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-3"));
	puts("PASS MIGSPEED a r3: home saves/ cannot be made (ENOSPC) -> each world 'not moved', pack + config move, start succeeds; a published world named attempt-1 is compared; a published entry that cannot be looked at keeps the staged entry; clean no-twin look removes");
}
static void migspeed(void) {
	const char* only = getenv("MIGSPEED_ONLY");
	if(!only || *only == '1') migspeed_two_reads_per_copied_file();
	if(!only || *only == '2') migspeed_size_conflict_reads_nothing();
	if(!only || *only == '3') migspeed_bad_write_never_published();
	if(!only || *only == '4') migspeed_manifest_proven_from_copy();
	if(!only || *only == '5') migspeed_phase_counters();
	if(!only || *only == '6') migspeed_staged_scan_catches_late_damage();
	if(!only || *only == '7') migspeed_occupied_slot_reads();
	if(!only || *only == '8') migspeed_no_space_never_blocks();
	if(!only || *only == '9') migspeed_rename_twin_is_kept();
	if(!only || *only == 'a') migspeed_r3();
}
/* MIGRATE-CACHE-FIX (maintainer 2026-11-28 "3.  Fix"): a simulated sector
 * cache. On the console a read of a just-written file can be answered from
 * libdvm's cache pages, so "read it back and compare" can pass while the
 * card holds other bytes. Here the files under root/ stand for what the
 * CACHED mount shows (always the bytes that were written); the card view the
 * copier asks for (storage_migrate_test_card_view) is a separate folder that
 * holds what the CARD has: the same tree, with one byte different where the
 * write never reached the card correctly. A copy may only publish when the
 * card view equals the old folder. */
static char mc_card[300];
static const char* mc_damage;       /* damage the file whose staged path contains this */
static unsigned mc_damage_top_file; /* or: the Nth view asked for a single file (config) */
static bool mc_refuse;              /* the card view cannot be made at all */
static bool mc_lost_rename;         /* r2: the card never got the published folder entry */
static bool mc_twin;                /* r2: the card still shows the private entry after publication */
static bool mc_published_only;      /* r3: mc_damage applies to the copy in home only, never the private one */
static bool mc_damage_now;
static unsigned mc_opens, mc_closes, mc_damaged, mc_top_files, mc_lost;
static void mc_copy(const char* from, const char* to, bool damage) {
	struct stat st; assert(!stat(from, &st));
	if(S_ISDIR(st.st_mode)) {
		assert(bi_mkdirs(to));
		DIR* d = opendir(from); assert(d);
		struct dirent* e;
		while((e = readdir(d))) {
			if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
			char a[1024], b[1024];
			snprintf(a, sizeof(a), "%s/%s", from, e->d_name); snprintf(b, sizeof(b), "%s/%s", to, e->d_name);
			mc_copy(a, b, false);
		}
		closedir(d); return;
	}
	if(mc_damage_now && strstr(from, mc_damage)) damage = true;
	FILE* in = fopen(from, "rb"); FILE* out = fopen(to, "wb"); assert(in && out);
	int ch; bool first = true;
	while((ch = fgetc(in)) != EOF) {
		if(first && damage) { ch ^= 0xFF; mc_damaged++; }
		first = false; assert(fputc(ch, out) != EOF);
	}
	assert(!fclose(in)); assert(!fclose(out));
}
static bool mc_open(const char* path, char* view, size_t size) {
	mc_opens++;
	if(mc_refuse) { errno = ENODEV; return false; }
	struct stat st; bool there = !stat(path, &st);
	bool private_name = strstr(path, ".migration-v1") != NULL;
	bool top_file = there && S_ISREG(st.st_mode);
	if(top_file) mc_top_files++;
	test_fixture_rm_rf(mc_card); assert(bi_mkdirs(mc_card));
	const char* base = strrchr(path, '/'); assert(base);
	int n = snprintf(view, size, "%s%s", mc_card, base); assert(n > 0 && (size_t)n < size);
	/* r2: a path the cached mount no longer shows (the private name after
	 * publication) is not on a sound card either: the view path names nothing.
	 * A rename the card never got: the published name is not there (the
	 * cached mount shows it), or the private name still is. */
	mc_damage_now = mc_damage && (!mc_published_only || !private_name);
	if(mc_lost_rename && !private_name) { mc_lost++; return true; }
	if(!there) {
		if(mc_twin && private_name) { assert(bi_mkdirs(view)); mc_lost++; }
		return true;
	}
	mc_copy(path, view, top_file && mc_damage_top_file && mc_top_files == mc_damage_top_file);
	return true;
}
static void mc_close(void) { mc_closes++; test_fixture_rm_rf(mc_card); }
static void mc_arm(const char* damage, unsigned top_file, bool refuse) {
	snprintf(mc_card, sizeof(mc_card), "%s.card", root);
	mc_damage = damage; mc_damage_top_file = top_file; mc_refuse = refuse;
	mc_opens = mc_closes = mc_damaged = mc_top_files = mc_lost = 0;
	mc_lost_rename = mc_twin = mc_published_only = false;
	storage_migrate_test_card_view(mc_open, mc_close);
}
static void mc_disarm(void) { storage_migrate_test_card_view(NULL, NULL); test_fixture_rm_rf(mc_card); }
static void mc_fixture(void) {
	fresh();
	world("saves/ours", 5); text("saves/ours/region/r.0.0.mcr","region-bytes");
	text("texturepacks/owned/terrain.png","test"); snd_manifest("texturepacks/owned");
}
/* 1: every read through the cached mount is good, the card holds one wrong
 * byte in one file. That copy must not publish. */
static void migcache_cache_served_verify_never_publishes(void) {
	static const char* const files[] = {"/level.dat", "/c.0.0.1.bin", "/r.0.0.mcr", "/terrain.png"};
	for(unsigned i = 0; i < 4; i++) {
		mc_fixture();
		mc_arm(files[i], 0, false);
		struct storage_migration r;
		bool ok = storage_migrate(root,home,"migcache",&r,NULL);
		mc_disarm();
		bool published = present(i < 3 ? "apps/cavex-recrafted/saves/ours" : "apps/cavex-recrafted/texturepacks/owned");
		if(published) {
			fprintf(stderr, "MIGCACHE 1 %s: BAD COPY PUBLISHED. Every cached read was good, the card holds a different byte; "
				"migration ok=%d, asked for the card's own bytes %u time(s), saw the damage %u time(s)\n",
				files[i], ok, mc_opens, mc_damaged);
			assert(0);
		}
		assert(!ok && r.error == EIO);
		assert(mc_opens >= 1 && mc_opens == mc_closes && mc_damaged == 1);
		/* The world is copied before the pack: its own card view was sound. */
		if(i == 3) unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
		assert(!present("apps/cavex-recrafted/.migration-v1/complete.txt"));
		unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
		unchanged("saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
		unchanged("texturepacks/owned/terrain.png","test");
		/* Next start, a card that took the bytes: the copy publishes. */
		mc_arm(NULL, 0, false);
		assert(checked_migrate(root,home,"migcache-retry",&r,NULL));
		mc_disarm();
		assert(r.copied == 2 - (i == 3) && !r.conflicts && !r.space_left);
		assert(mc_opens == mc_closes && mc_opens >= r.copied && !mc_damaged);
		unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
		unchanged("apps/cavex-recrafted/saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
		unchanged("apps/cavex-recrafted/texturepacks/owned/terrain.png","test");
	}
	puts("PASS MIGCACHE 1 cache_served_verify_never_publishes: with every cached read good and one wrong byte on the card (4 files in turn: world x3, manifest pack), nothing of that item publishes, originals untouched, the next start with a sound card copies");
}
/* 2: the card's own bytes cannot be read at all (the cache-less view cannot
 * be made). Nothing publishes unverified, and the log says so in plain words. */
static void migcache_no_card_view_never_publishes(void) {
	mc_fixture();
	char log_path[320]; snprintf(log_path, sizeof(log_path), "%s.log", root);
	FILE* log = fopen(log_path, "w+b"); assert(log);
	mc_arm(NULL, 0, true);
	struct storage_migration r;
	bool ok = storage_migrate(root,home,"migcache-noview",&r,log);
	mc_disarm();
	bool published = present("apps/cavex-recrafted/saves/ours") || present("apps/cavex-recrafted/texturepacks/owned");
	if(published) {
		fprintf(stderr, "MIGCACHE 2: UNVERIFIED COPY PUBLISHED. The card's own bytes could not be read "
			"(asked %u time(s)); migration ok=%d\n", mc_opens, ok);
		assert(0);
	}
	assert(!ok && r.error == ENODEV && mc_opens == 1 && !mc_closes);
	assert(!present("apps/cavex-recrafted/.migration-v1/complete.txt"));
	unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
	unchanged("texturepacks/owned/terrain.png","test");
	char text_log[2048]; rewind(log);
	size_t n = fread(text_log, 1, sizeof(text_log) - 1, log); text_log[n] = 0;
	assert(!fclose(log)); remove(log_path);
	assert(strstr(text_log, "not published") && strstr(text_log, "saves/ours")
		&& strstr(text_log, "could not be read back from the card itself"));
	mc_arm(NULL, 0, false);
	assert(checked_migrate(root,home,"migcache-retry",&r,NULL));
	mc_disarm();
	assert(r.copied == 2 && !r.conflicts);
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
	puts("PASS MIGCACHE 2 no_card_view_never_publishes: when the card's own bytes cannot be read, no item publishes, the log says 'not published ... could not be read back from the card itself', originals untouched, the next start copies");
}
/* 3: the config file migration rewrites (old path values) is written again
 * AFTER the copy was checked. That second write must be checked on the card
 * too, or a config whose rewrite never reached the card publishes. */
static void migcache_rewritten_config_checked_on_card(void) {
	const char* legacy = "{\"sim\":{\"scheduled_tick_budget\":128},\"lod\":{\"far_mode\":\"terrain\",\"far_view_distance\":6},\"paths\":{\"worlds\":\"sd:/apps/CaveWii_v2/saves\"}}";
	for(unsigned damaged = 0; damaged < 2; damaged++) {
		fresh(); world("saves/ours", 5);
		text("apps/CavEX/config.json", legacy);
		/* Single-file views in order: the staged config, the rewritten config. */
		mc_arm(NULL, damaged ? 2 : 0, false);
		struct storage_migration r;
		bool ok = storage_migrate(root,home,"migcache-config",&r,NULL);
		mc_disarm();
		bool published = present("apps/cavex-recrafted/config.json");
		if(!damaged) {
			/* Control: on a sound card this fixture does publish a rewritten config. */
			assert(ok && published);
			char path[1024]; snprintf(path,sizeof(path),"%s/config.json",home);
			JSON_Value* v = json_parse_file(path); assert(v);
			assert(!strcmp(json_object_dotget_string(json_object(v),"paths.worlds"),"saves"));
			json_value_free(v);
			continue;
		}
		if(published) {
			fprintf(stderr, "MIGCACHE 3: BAD CONFIG PUBLISHED. The rewritten config on the card differs from what was written; "
				"migration ok=%d, single-file card views asked %u, damage seen %u\n", ok, mc_top_files, mc_damaged);
			assert(0);
		}
		assert(!ok && r.error == EIO && mc_damaged == 1 && mc_top_files == 2 && mc_opens == mc_closes);
		unchanged("apps/CavEX/config.json", legacy);
		unchanged("apps/cavex-recrafted/saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
		mc_arm(NULL, 0, false);
		assert(checked_migrate(root,home,"migcache-retry",&r,NULL));
		mc_disarm();
		assert(present("apps/cavex-recrafted/config.json"));
	}
	puts("PASS MIGCACHE 3 rewritten_config_checked_on_card: a rewritten config whose bytes on the card differ from the bytes written does not publish; the old config is untouched and the next start publishes it");
}
/* 4, 5 (r2, Astra): publication is a rename through the cached mount. The
 * cached mount shows it done; the card never got the folder-entry write (4:
 * the published name is not on the card; 5: the private name is still on the
 * card). The item must not be counted and no completion receipt may be
 * written; the old folder is untouched and nothing is deleted. */
static void migcache_publish_checked_on_card(bool twin) {
	mc_fixture();
	char log_path[320]; snprintf(log_path, sizeof(log_path), "%s.log", root);
	FILE* log = fopen(log_path, "w+b"); assert(log);
	mc_arm(NULL, 0, false);
	if(twin) mc_twin = true; else mc_lost_rename = true;
	struct storage_migration r;
	bool ok = storage_migrate(root,home,"migcache-publish",&r,log);
	unsigned lost = mc_lost, opens = mc_opens, closes = mc_closes;
	mc_disarm();
	if(ok || r.copied || present("apps/cavex-recrafted/.migration-v1/complete.txt")) {
		fprintf(stderr, "MIGCACHE %d: PUBLICATION NEVER REACHED THE CARD BUT WAS COUNTED. The cached mount shows the rename, "
			"the card %s; migration ok=%d copied=%u, the card was asked about a published item %u time(s)\n",
			twin ? 5 : 4, twin ? "still shows the private copy" : "does not show the published folder", ok, r.copied, lost);
		assert(0);
	}
	assert(r.error == EIO && lost == 1 && opens == closes);
	char text_log[2048]; rewind(log);
	size_t n = fread(text_log, 1, sizeof(text_log) - 1, log); text_log[n] = 0;
	assert(!fclose(log)); remove(log_path);
	assert(strstr(text_log, "published but not confirmed") && strstr(text_log, "saves/ours")
		&& strstr(text_log, twin ? "the card still shows the private copy after it was published"
			: "the card does not show the published copy as it was written")
		&& strstr(text_log, "old folder kept"));
	/* Nothing was undone or deleted, on either side. */
	unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
	unchanged("saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
	unchanged("texturepacks/owned/terrain.png","test");
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
	assert(!present("apps/cavex-recrafted/texturepacks/owned"));
	/* Next start, sound card: the world is found in home with the same bytes
	 * (identical, not copied again), the pack is copied, the receipt is written. */
	mc_arm(NULL, 0, false);
	assert(checked_migrate(root,home,"migcache-retry",&r,NULL));
	mc_disarm();
	assert(r.copied == 1 && !r.conflicts && !r.space_left);
	assert(present("apps/cavex-recrafted/.migration-v1/complete.txt") && receipt_has("identical "));
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes");
	unchanged("apps/cavex-recrafted/texturepacks/owned/terrain.png","test");
	unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
	printf("PASS MIGCACHE %d publish_checked_on_card (%s): the item is not counted, no completion receipt, the log says 'published but not confirmed', nothing deleted on either side; the next start finds the world identical and finishes\n",
		twin ? 5 : 4, twin ? "the card still shows the private name after the rename" : "the card never got the published folder entry");
}
/* 6 (r3, Astra): a start published the world but could not confirm it on the
 * card. The retry finds the name in home; the cached read equals the old
 * folder, the card holds one wrong byte in a file of the right size. It must
 * not be recorded as identical: the cached read proves nothing. */
static void migcache_retry_destination_checked_on_card(void) {
	mc_fixture();
	mc_arm(NULL, 0, false); mc_lost_rename = true;
	struct storage_migration r;
	bool first_ok = storage_migrate(root,home,"migcache-retry-a",&r,NULL);
	mc_disarm();
	assert(present("apps/cavex-recrafted/saves/ours")); /* the cached mount shows it published */
	char log_path[320]; snprintf(log_path, sizeof(log_path), "%s.log", root);
	FILE* log = fopen(log_path, "w+b"); assert(log);
	/* Same session, same card: the copy in home has one wrong byte ON THE CARD. */
	mc_arm("/r.0.0.mcr", 0, false); mc_published_only = true;
	bool ok = storage_migrate(root,home,"migcache-retry-b",&r,log);
	unsigned damaged = mc_damaged, opens = mc_opens, closes = mc_closes;
	mc_disarm();
	if(ok || present("apps/cavex-recrafted/.migration-v1/complete.txt")) {
		fprintf(stderr, "MIGCACHE 6: UNCONFIRMED COPY IN HOME RECORDED AS IDENTICAL. Its cached read equals the old folder, the card "
			"holds a wrong byte of the right size; retry ok=%d (first start ok=%d), the card was asked %u time(s), damage seen %u\n",
			ok, first_ok, opens, damaged);
		assert(0);
	}
	assert(!first_ok && r.error == EIO && !r.copied && damaged == 1 && opens == closes);
	char text_log[2048]; rewind(log);
	size_t n = fread(text_log, 1, sizeof(text_log) - 1, log); text_log[n] = 0;
	assert(!fclose(log)); remove(log_path);
	assert(strstr(text_log, "found in home but not confirmed") && strstr(text_log, "saves/ours")
		&& strstr(text_log, "old folder kept"));
	unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes"); /* nothing deleted */
	assert(!present("apps/cavex-recrafted/texturepacks/owned"));
	mc_arm(NULL, 0, false);
	assert(checked_migrate(root,home,"migcache-retry-c",&r,NULL));
	mc_disarm();
	assert(r.copied == 1 && !r.conflicts && receipt_has("identical "));
	puts("PASS MIGCACHE 6 retry_destination_checked_on_card: a copy already in home whose cached read is right but whose bytes on the card are wrong (same size) is not recorded, no completion receipt, nothing deleted; with a sound card it is recorded as identical");
}
/* 7 (r3, Astra): after the rename the published name leads to other bytes of
 * the same size on the card (names and sizes all agree). Not counted. */
static void migcache_published_bytes_checked_on_card(void) {
	mc_fixture();
	char log_path[320]; snprintf(log_path, sizeof(log_path), "%s.log", root);
	FILE* log = fopen(log_path, "w+b"); assert(log);
	mc_arm("/r.0.0.mcr", 0, false); mc_published_only = true;
	struct storage_migration r;
	bool ok = storage_migrate(root,home,"migcache-published-bytes",&r,log);
	unsigned damaged = mc_damaged, opens = mc_opens, closes = mc_closes;
	mc_disarm();
	if(ok || r.copied || present("apps/cavex-recrafted/.migration-v1/complete.txt")) {
		fprintf(stderr, "MIGCACHE 7: PUBLISHED COPY WITH WRONG BYTES WAS COUNTED. After the rename the card shows the same names "
			"and sizes and one different byte; migration ok=%d copied=%u, damage seen %u\n", ok, r.copied, damaged);
		assert(0);
	}
	assert(r.error == EIO && damaged == 1 && opens == closes);
	char text_log[2048]; rewind(log);
	size_t n = fread(text_log, 1, sizeof(text_log) - 1, log); text_log[n] = 0;
	assert(!fclose(log)); remove(log_path);
	assert(strstr(text_log, "published but not confirmed") && strstr(text_log, "saves/ours")
		&& strstr(text_log, "the card does not show the published copy as it was written"));
	unchanged("saves/ours/region/r.0.0.mcr","region-bytes");
	unchanged("apps/cavex-recrafted/saves/ours/region/r.0.0.mcr","region-bytes"); /* nothing deleted */
	puts("PASS MIGCACHE 7 published_bytes_checked_on_card: a published copy whose names and sizes are right and one byte is wrong on the card is not counted, no completion receipt, nothing deleted");
}
/* MIGCACHE_ONLY=1..7 runs one case, any other value all (RED evidence: 1-3
 * against baf7134b7 + the inert hook setter only, 4-5 against 482215dfb,
 * 6-7 against d06cef101). */
static void migcache(void) {
	const char* only = getenv("MIGCACHE_ONLY");
	bool all = !only || !*only || !strchr("1234567", *only);
	if(all || *only == '6') migcache_retry_destination_checked_on_card();
	if(all || *only == '7') migcache_published_bytes_checked_on_card();
	if(all || *only == '1') migcache_cache_served_verify_never_publishes();
	if(all || *only == '2') migcache_no_card_view_never_publishes();
	if(all || *only == '3') migcache_rewritten_config_checked_on_card();
	if(all || *only == '4') migcache_publish_checked_on_card(false);
	if(all || *only == '5') migcache_publish_checked_on_card(true);
}
/* UI card 17 (round 2, D2): the two display-only fields the upgrade screen
 * reads, asserted from the real copier's reports: `kind` (which word stands
 * in front of the item name) and `step` (Getting ready / Copying / Checking). */
struct ui17_seen {
	char item[64]; int kind, last;
	unsigned events, ready, copying, checking, flips;
	bool mid_copy, checking_full;
};
static struct { struct ui17_seen item[8]; unsigned count, total; } ui17;
static void ui17_progress(const struct storage_migration_progress* p, void* user) {
	assert(user == &ui17);
	assert(p->item && p->item_index >= 1 && p->item_index <= p->item_total);
	assert(p->item_index == ui17.count || p->item_index == ui17.count + 1);
	if(p->item_index == ui17.count + 1) {
		/* A new item starts as "Getting ready" with nothing counted yet. */
		assert(ui17.count < 8);
		struct ui17_seen* fresh_item = &ui17.item[ui17.count++];
		memset(fresh_item, 0, sizeof(*fresh_item));
		snprintf(fresh_item->item, sizeof(fresh_item->item), "%s", p->item);
		fresh_item->kind = p->kind;
		assert(p->step == STORAGE_STEP_READY && !p->copied_bytes && !p->total_bytes);
	}
	struct ui17_seen* seen = &ui17.item[ui17.count - 1];
	ui17.total = p->item_total;
	/* The kind never changes inside an item; the name is the item's. */
	assert(!strcmp(seen->item, p->item) && seen->kind == p->kind);
	assert(p->copied_bytes <= p->total_bytes || !p->total_bytes);
	if(getenv("UI17_TRACE"))
		printf("UI17 item=%u/%u name=%s kind=%d step=%d copied=%llu total=%llu\n", p->item_index,
			p->item_total, p->item, p->kind, p->step, (unsigned long long)p->copied_bytes,
			(unsigned long long)p->total_bytes);
	switch(p->step) {
	case STORAGE_STEP_READY:
		/* "Getting ready" is over for good once a byte of the item is copied. */
		assert(!p->copied_bytes && !seen->copying && !seen->checking);
		seen->ready++; break;
	case STORAGE_STEP_COPYING:
		/* Copying has bytes to show: the size is known and the count runs. */
		assert(p->total_bytes && p->copied_bytes);
		if(p->copied_bytes < p->total_bytes) seen->mid_copy = true;
		if(seen->last == STORAGE_STEP_CHECKING) seen->flips++;
		seen->last = p->step; seen->copying++; break;
	case STORAGE_STEP_CHECKING:
		/* Checking is the read-back of what was just written (or a hash-only
		 * pass over an item whose size is known). */
		assert(p->total_bytes && seen->copying);
		if(p->copied_bytes == p->total_bytes) seen->checking_full = true;
		if(seen->last == STORAGE_STEP_COPYING) seen->flips++;
		seen->last = p->step; seen->checking++; break;
	default: assert(!"step is one of STORAGE_STEP_*");
	}
	seen->events++;
}
static const struct ui17_seen* ui17_item(const char* name) {
	const struct ui17_seen* found = NULL;
	for(unsigned i = 0; i < ui17.count; i++) {
		if(strcmp(ui17.item[i].item, name)) continue;
		assert(!found && "one item per name in this fixture");
		found = &ui17.item[i];
	}
	assert(found); return found;
}
static void ui17_kind_and_step(void) {
	fresh();
	text("apps/CavEX/config.json", config);                                      /* Settings */
	world("saves/ui17-world", 5);                                                 /* World, 1 MiB + small files */
	static char payload[1024 * 1024]; memset(payload, 'u', sizeof(payload));
	put("saves/ui17-world/region/r.0.0.mcr", payload, sizeof(payload));
	world("saves/CavEX Tutorial", 5);                                             /* the tutorial is a World too */
	text("texturepacks/ui17-pack/terrain.png", "test"); snd_manifest("texturepacks/ui17-pack"); /* Beta pack */
	const char* stats = "cwstats 1\nprofile ui17\nsaved 1\ns 1100 2 0\n";          /* Stats */
	char buf[512]; snprintf(buf, sizeof(buf), "%send 1 %08x\n", stats, (unsigned)crc32(0, (Bytef*)stats, strlen(stats)));
	text("stats/ui17.cwstats", buf);
	memset(&ui17, 0, sizeof(ui17));
	struct storage_migration r;
	assert(storage_migrate_with_progress(root, home, "ui17", &r, NULL, ui17_progress, &ui17));
	assert(r.copied == 5 && !r.conflicts && !r.skipped);
	assert(ui17.count == 5 && ui17.total == 5);
	static const struct { const char* name; int kind; } want[] = {
		{"config.json", STORAGE_ITEM_SETTINGS}, {"ui17-world", STORAGE_ITEM_WORLD},
		{"CavEX Tutorial", STORAGE_ITEM_WORLD}, {"ui17-pack", STORAGE_ITEM_PACK},
		{"ui17.cwstats", STORAGE_ITEM_STATS}};
	for(unsigned i = 0; i < 5; i++) {
		const struct ui17_seen* seen = ui17_item(want[i].name);
		assert(seen->kind == want[i].kind);
		/* Every copied item was seen getting ready, copying and being checked,
		 * and its last check had all its bytes. */
		assert(seen->ready && seen->copying && seen->checking && seen->checking_full);
	}
	/* The big world: the count runs while it is copied (the bar can fill), and
	 * the step goes Copying -> Checking -> Copying once per file (the reason
	 * the screen holds a step word for 500 ms). */
	const struct ui17_seen* big = ui17_item("ui17-world");
	assert(big->mid_copy && big->flips >= 3);
	puts("PASS UI17 kind+step: real copier reports Settings / World (tutorial too) / Beta pack / Stats; each item starts Getting ready at 0 bytes, Copying only with a size and bytes, Checking after a copy and last at full bytes; never Getting ready again after a copied byte; per-file Copying/Checking flips seen");
}
int main(int argc, char** argv) {
#ifdef _WIN32
    /* Depth 64 exceeds Win32's directory-path limit in a long checkout.
     * Keep this test's own PID fixture in the shorter OS temp directory. */
    /* CW_TEST_TMP (r2): a writable folder for the fixture when the OS temp
     * folder is not writable (a reviewer's read-only sandbox). Keep it short. */
    const char* temp = getenv("CW_TEST_TMP"); if(!temp || !*temp) temp = getenv("TEMP");
    if(!temp) temp = getenv("TMP");
    assert(temp);
    char base[224]; int n = snprintf(base,sizeof(base),"%s/cwm",temp);
    assert(n > 0 && (size_t)n < sizeof(base));
    test_fixture_dir(base,root,sizeof(root));
#else
    const char* temp = getenv("CW_TEST_TMP");
    if(temp && *temp) {
        char base[224]; int n = snprintf(base,sizeof(base),"%s/storage_migration",temp);
        assert(n > 0 && (size_t)n < sizeof(base));
        test_fixture_dir(base,root,sizeof(root));
    } else test_fixture_dir("storage_migration",root,sizeof(root));
#endif
    if(!bi_mkdirs(root)) {
        fprintf(stderr, "test_storage_migration: cannot create the fixture folder %s (errno=%d). "
            "Set CW_TEST_TMP to a writable folder.\n", root, errno);
        return 2;
    }
	snprintf(home,sizeof(home),"%s/apps/cavex-recrafted",root);
	/* SNDR4_ONLY=1|2|3 runs one round-4 test (RED evidence against 51d5529a1). */
	if(getenv("SNDR4_ONLY")) { sndstick_r4(getenv("SNDR4_ONLY")); test_fixture_rm_rf(root); return 0; }
	if(getenv("STATSNEW_ONLY")) { statsnewest(); test_fixture_rm_rf(root); return 0; }
	/* MIGSPEED_ONLY=1..5 runs one group (RED evidence against 63ac07c51 +
	 * the read observer only). */
	if(getenv("MIGSPEED_ONLY")) { migspeed(); test_fixture_rm_rf(root); return 0; }
	/* UI17_ONLY=1 runs the upgrade-screen kind/step group alone. */
	if(getenv("UI17_ONLY")) { ui17_kind_and_step(); test_fixture_rm_rf(root); return 0; }
	if(getenv("MIGCACHE_ONLY")) { migcache(); test_fixture_rm_rf(root); return 0; }
	legacy_tutorial();
	upgfix();
	statsnewest();
	/* A large world reports intermediate writes before publication, then
	 * exact source-byte completion; another item fixes the N/M denominator. */
	fresh();
	world("saves/progress-world", 5); world("saves/small-world", 5);
	static char payload[1024 * 1024]; memset(payload, 'p', sizeof(payload));
	put("saves/progress-world/region/r.0.0.mcr", payload, sizeof(payload));
	struct storage_migration progress_result;
	assert(storage_migrate_with_progress(root, home, "progress", &progress_result,
	    NULL, migration_progress, &progress_updates));
	assert(progress_result.copied == 2 && progress_updates > 4
	    && progress_mid_copy > 1 && progress_finished);
	struct storage_migration_progress hostile = {.item="world\x1b[2J\nname", .phase="Copying",
	    .item_index=1, .item_total=2, .copied_bytes=UINT64_C(4294967297),
	    .total_bytes=UINT64_C(8589934592)};
	char formatted[256]; storage_migration_format_progress(formatted,sizeof(formatted),&hostile);
	assert(!strchr(formatted,'\x1b') && strstr(formatted,"4294967297 of 8589934592 bytes"));
	puts("PASS B3 live multi-world callback, intermediate writes, exact bytes, console-safe 64-bit formatting");
	legacy_config_paths();
	sndstick_pack_formats();
	sndstick_r4(NULL);
	migspeed();
	migcache();
	ui17_kind_and_step();
	struct storage_migration r;
    assert(argc == 2);
    for(unsigned version = 0; version < 2; version++) {
        char path[1024], bytes[8192];
        snprintf(path,sizeof(path),"%s/config-0.1.%u.json",argv[1],version);
        FILE* f = fopen(path,"rb"); assert(f);
        size_t n = fread(bytes,1,sizeof(bytes),f); assert(!ferror(f) && feof(f)); fclose(f);
        fresh(); put("config.json",bytes,n);
        assert(checked_migrate(root,home,"fixture-build",&r,NULL)); assert(r.copied == 1);
    }
    puts("PASS original 0.1.0 and 0.1.1 typed ownership fixtures");
	config_precedence(argv[1]);
	fresh(); assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.copied == 0);
	puts("PASS fresh installation");
	/* A completed receipt makes leftover attempts housekeeping only, even
	 * when a newly supplied tutorial would otherwise start another attempt. */
	text("apps/cavex-recrafted/.migration-v1/attempt-0/partial","abandoned bytes");
	world("apps/cavex-recrafted/templates/CavEX Tutorial",0);
	storage_migrate_test_cleanup_error(EROFS);
	for(unsigned boot = 0; boot < 2; boot++) {
		FILE* progress = tmpfile(); assert(progress);
		assert(checked_migrate(root,home,"locked-completed",&r,progress));
		assert(!r.error && !r.notice_pending && !r.copied && !r.conflicts);
		assert(ftell(progress) == 0); assert(!fclose(progress));
		unchanged("apps/cavex-recrafted/.migration-v1/attempt-0/partial","abandoned bytes");
		assert(!present("apps/cavex-recrafted/saves/CavEX Tutorial"));
	}
	puts("PASS completed receipt + EROFS cleanup: boot continues without note or retry writes");
	fresh(); fixtures();
	text("apps/cavex-recrafted/.migration-v1/attempt-0/partial","abandoned bytes");
	storage_migrate_test_cleanup_error(EROFS);
	assert(!storage_migrate(root,home,"locked-incomplete",&r,NULL));
	assert(r.error == EROFS && !r.notice_pending && !r.copied);
	assert(!present("apps/cavex-recrafted/.migration-v1/complete.txt"));
	assert(!present("apps/cavex-recrafted/config.json"));
	unchanged("apps/cavex-recrafted/.migration-v1/attempt-0/partial","abandoned bytes");
	unchanged("apps/CavEX/config.json",config);
	puts("PASS no receipt + EROFS cleanup: existing failure/retry-note path retained");
    fresh();
    char invalid_marker[1024]; snprintf(invalid_marker,sizeof(invalid_marker),"%s/.migration-v1/complete.txt",home);
    assert(bi_mkdirs(invalid_marker));
    assert(!storage_migrate(root,home,"test-build",&r,NULL)); assert(r.error == EINVAL);
    puts("PASS non-file receipt refused without publication");

    fresh();
    char receipt_path[1024]; snprintf(receipt_path,sizeof(receipt_path),"%s/.migration-v1",home); assert(bi_mkdirs(receipt_path));
    strcat(receipt_path,"/complete.txt");
    FILE* receipt = fopen(receipt_path,"wb"); assert(receipt);
    fputs("ReCrafted migration 1\nbuild large-fixture\nidentical source -> destination\n",receipt);
    for(unsigned i=0;i<50000;i++)
        fputs("F 0 0000000000000000000000000000000000000000000000000000000000000000 inventory-entry\n",receipt);
    fputs("summary copied=0 conflicts=0 excluded=0\n",receipt); assert(!fclose(receipt));
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.notice_pending);
    assert(storage_migration_notice_shown(home));
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(!r.notice_pending);
    puts("PASS large receipt streams beyond metadata limit; one-time acknowledgement persists");

	fresh(); fixtures(); assert(checked_migrate(root,home,"test-build",&r,NULL));
	assert(r.copied == 4 && !r.conflicts); check_migrated();
	assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.copied == 0); check_migrated();
    assert(r.notice_pending); /* Receipt can commit before the screen is drawn. */
    assert(storage_migration_notice_shown(home));
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(!r.notice_pending);

	text("apps/cavex-recrafted/saves/ours/player-progress","normal play after clean migration");
	second_boot(&r); assert(!r.conflicts);
	unchanged("apps/cavex-recrafted/saves/ours/player-progress","normal play after clean migration");
	puts("PASS migrated, idempotent, upstream untouched, packs/stats verified; acknowledged note and played world never rescan");
	/* Every actual durable/publication boundary, including a lost final marker. */
	unsigned cuts = 0;
	for(int cut = 1; cut < 80; cut++) {
		fresh(); fixtures(); storage_migrate_test_cut_after(cut);
		bool ok = storage_migrate(root,home,"test-build",&r,NULL);
		if(ok) break;
		cuts++; storage_migrate_test_cut_after(0);
		bool restarted = storage_migrate(root,home,"test-build",&r,NULL);
		if(!restarted) fprintf(stderr, "cut restart failed: boundary=%d error=%d path=%s\n", cut, r.error, r.path);
		assert(restarted); check_migrated();
        assert(r.notice_pending);
	}
	assert(cuts > 10); printf("PASS power-cut restart at %u boundaries\n",cuts);
    fresh(); fixtures(); storage_migrate_test_cut_after(4);
    assert(!storage_migrate(root,home,"test-build",&r,NULL)); assert(r.copied == 1);
    text("apps/cavex-recrafted/saves/ours/player-progress","post-cut-user-change");
    storage_migrate_test_cut_after(0);
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.conflicts == 1);
    unchanged("apps/cavex-recrafted/saves/ours/player-progress","post-cut-user-change");
    puts("PASS lost receipt never authorizes overwriting changed destination");
    fresh(); fixtures(); text("config.json",config);
    text("apps/CaveWii_v2/config.json",config);
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.copied == 4 && !r.conflicts);
    puts("PASS identical duplicate source configs coalesce by verification");
    fresh(); fixtures();
    const char* other_config = "{\"sim\":{\"scheduled_tick_budget\":64},\"lod\":{\"far_mode\":\"terrain\",\"far_view_distance\":5}}";
    text("config.json",other_config);
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.conflicts == 1);
    unchanged("apps/cavex-recrafted/config.json",config); unchanged("config.json",other_config);
    assert(present("apps/cavex-recrafted/.migration-v1/complete.txt")); assert(r.notice_pending);
	assert(receipt_has("conflict ") && receipt_has("kept destination inventory"));
    assert(storage_migration_notice_shown(home));
    second_boot(&r); assert(r.conflicts == 1);
    text("apps/cavex-recrafted/saves/ours/player-progress","played after migration");
    second_boot(&r); assert(r.conflicts == 1);
    unchanged("apps/cavex-recrafted/saves/ours/player-progress","played after migration");
    unchanged("saves/ours/quarantine/0/c.0.0.1.bin","quarantine-byte-image");
    puts("PASS edited HBC config preferred; conflict receipt final, dismissed note and played world never rescan");
	/* Completed conflicts with no copied object also retain their one-time note. */
	fresh(); text("apps/CavEX/config.json",config);
	text("apps/cavex-recrafted/config.json","kept user config");
	assert(checked_migrate(root,home,"conflict-only",&r,NULL));
	assert(!r.copied && r.conflicts == 1 && r.notice_pending);
	assert(checked_migrate(root,home,"conflict-only",&r,NULL)); assert(r.notice_pending && r.conflicts == 1);
	assert(storage_migration_notice_shown(home)); second_boot(&r); assert(r.conflicts == 1);
	puts("PASS conflict-only receipt preserves pending note until acknowledgement, then no screen");
    const int errors[] = {ENOSPC, EROFS};
    for(unsigned i = 0; i < 2; i++) {
        fresh(); fixtures(); storage_migrate_test_error_after(1,errors[i]);
        assert(!storage_migrate(root,home,"test-build",&r,NULL)); assert(r.error == errors[i]);
        assert(!present("apps/cavex-recrafted/.migration-v1/complete.txt"));
        unchanged("apps/CavEX/config.json",config);
        storage_migrate_test_cut_after(0);
        assert(checked_migrate(root,home,"test-build",&r,NULL)); check_migrated();
    }
    puts("PASS full/read-only media refusal and retry");
	fresh(); fixtures(); storage_migrate_test_error_after(1,ENOSPC);
	assert(!storage_migrate(root,home,"full-card",&r,NULL)); assert(r.error == ENOSPC);
	assert(present("apps/cavex-recrafted/.migration-v1/attempt-0/payload"));
	text("apps/cavex-recrafted/.migration-v1/attempt-0/nested/partial","abandoned copied bytes");
	text("apps/cavex-recrafted/.migration-v1/attempt-23/payload/deep/partial","older abandoned attempt");
	/* The copier permits file depth 64 from its payload root. Cleanup
	 * starts one level higher, at attempt-N, and must reclaim that too. */
	char deepest[512] = "apps/cavex-recrafted/.migration-v1/attempt-24/payload";
	for(unsigned depth = 0; depth < 63; depth++) strcat(deepest,"/d");
	strcat(deepest,"/partial"); text(deepest,"deep abandoned bytes");
	text("apps/cavex-recrafted/.migration-v1/attempt-manual/keep","outside numeric transaction namespace");
	storage_migrate_test_error_after(1,ENOSPC);
	assert(!storage_migrate(root,home,"full-card-again",&r,NULL));
	if(r.error != ENOSPC) fprintf(stderr,"partial cleanup error=%d cause=%s path=%s\n",
		r.error,r.error == EOVERFLOW ? "EOVERFLOW" : strerror(r.error),r.path);
	assert(r.error == ENOSPC);
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-0/nested"));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-23"));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-24"));
	assert(!present("apps/cavex-recrafted/.migration-v1/attempt-1"));
	unchanged("apps/cavex-recrafted/.migration-v1/attempt-manual/keep","outside numeric transaction namespace");
	storage_migrate_test_cut_after(0);
	assert(checked_migrate(root,home,"retry-build",&r,NULL)); check_migrated();
	assert(storage_migration_notice_shown(home)); second_boot(&r);
	puts("PASS ENOSPC/power-cut partial attempts through payload depth 64 reclaimed before retry; one attempt, originals retained");
    fresh(); text("apps/cavex-recrafted/saves","blocked directory"); fixtures();
    assert(!storage_migrate(root,home,"test-build",&r,NULL));
    assert(!present("apps/cavex-recrafted/.migration-v1/complete.txt"));
    unchanged("apps/cavex-recrafted/saves","blocked directory");
    puts("PASS real filesystem refusal preserves destinations and originals");
    fresh(); assert(checked_migrate(root,home,"test-build",&r,NULL));
    world("apps/cavex-recrafted/templates/CavEX Tutorial",0);
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.copied == 1);
    text("apps/cavex-recrafted/saves/CavEX Tutorial/player-progress","kept");
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(!r.copied);
    unchanged("apps/cavex-recrafted/saves/CavEX Tutorial/player-progress","kept");
    puts("PASS tutorial template bootstrap after migration, existing progress retained");
	fresh(); fixtures(); text("apps/cavex-recrafted/config.json","existing-user-config");
	assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.conflicts == 1);
	unchanged("apps/cavex-recrafted/config.json","existing-user-config");
	assert(present("apps/cavex-recrafted/.migration-v1/complete.txt"));
	puts("PASS both-present conflict preserves destination and originals");
    fresh(); fixtures();
    const char* progress="cwstats 1\nprofile player1\nsaved 2\ns 1100 99 0\n";
    char existing_stats[256];
    snprintf(existing_stats,sizeof(existing_stats),"%send 1 %08x\n",progress,(unsigned)crc32(0,(Bytef*)progress,strlen(progress)));
    text("apps/cavex-recrafted/stats/player1.cwstats",existing_stats);
    assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(r.conflicts == 1);
    unchanged("apps/cavex-recrafted/stats/player1.cwstats",existing_stats);
    assert(storage_migration_notice_shown(home));
    second_boot(&r); assert(r.conflicts == 1 && !r.copied);
    unchanged("apps/cavex-recrafted/stats/player1.cwstats",existing_stats);
    puts("PASS conflicting stats profiles retained byte-exactly, never summed");

	fresh(); text("config.json","{\"paths\":{\"worlds\":\"saves\"},\"input\":{}}"); world("saves/upstream",0);
    text("apps/CavEX/config.json","{\"paths\":{\"worlds\":\"saves\"},\"input\":{}}");
    text("apps/CavEX/boot.dol","upstream executable");
    world("apps/CavEX/saves/upstream",0);

	assert(checked_migrate(root,home,"test-build",&r,NULL)); assert(!r.copied);
	assert(!present("apps/cavex-recrafted/config.json")); assert(!present("apps/cavex-recrafted/saves/upstream"));
    unchanged("apps/CavEX/boot.dol","upstream executable");
    unchanged("apps/CavEX/config.json","{\"paths\":{\"worlds\":\"saves\"},\"input\":{}}");
	puts("PASS upstream-only installation untouched");
	fresh(); fixtures();
	char long_home[600]; memset(long_home,'x',sizeof(long_home)-1); long_home[sizeof(long_home)-1]=0;
	assert(!storage_migrate(root,long_home,"test-build",&r,NULL));
	assert(!storage_migrate(root,"no-such-install","test-build",&r,NULL));
	puts("PASS missing installation / overlong paths fail closed");
	test_fixture_rm_rf(root); return 0;
}
