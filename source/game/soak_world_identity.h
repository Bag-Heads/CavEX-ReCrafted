/* Read-only admission for named planned-soak saves. Deliberately bypasses
 * level_archive_create's recovery/rename path: a refused world stays untouched.
 */
#ifndef GAME_SOAK_WORLD_IDENTITY_H
#define GAME_SOAK_WORLD_IDENTITY_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "../cNBT/nbt.h"
#include "../platform/beta_import_internal.h"
#include "soak_waypoint.h"

enum soak_world_identity {
	SOAK_WORLD_MATCH = 0,
	SOAK_WORLD_PRIMARY_UNREADABLE,
	SOAK_WORLD_SEED_MISSING,
	SOAK_WORLD_SEED_MISMATCH,
	SOAK_WORLD_MANIFEST_REFUSED,
	SOAK_WORLD_ROUTE_REFUSED,
	SOAK_WORLD_PAYLOAD_REFUSED,
	SOAK_WORLD_TREE_REFUSED,
};

static inline enum soak_world_identity soak_world_seed_check(const char* primary,
	int64_t expected) {
	nbt_node* root=nbt_parse_path(primary);
	if(!root) return SOAK_WORLD_PRIMARY_UNREADABLE;
	nbt_node* seed=nbt_find_by_path(root,".Data.RandomSeed");
	enum soak_world_identity result=!seed || seed->type != TAG_LONG
		? SOAK_WORLD_SEED_MISSING : seed->payload.tag_long == expected
		? SOAK_WORLD_MATCH : SOAK_WORLD_SEED_MISMATCH;
	nbt_free(root);
	return result;
}

/* Named soaks admit only frozen run copies produced by the natural-fixture
 * pipeline. A generator tag cannot distinguish previously saved debug-flat
 * chunks. This verifier runs synchronously before any archive recovery/workers;
 * it never repairs, renames or writes a payload. Bounds refuse, never truncate. */
#define SOAK_WORLD_MANIFEST_BYTES (8u*1024u*1024u)
#define SOAK_WORLD_FILES 4096u
#define SOAK_WORLD_ENTRIES 8192u
#define SOAK_WORLD_RELATIVE 511u
#define SOAK_WORLD_DEPTH 32u
#define SOAK_WORLD_PATH 1024u

static inline unsigned char soak_world_lower(unsigned char c) {
	return c >= 'A' && c <= 'Z' ? (unsigned char)(c-'A'+'a') : c;
}
static inline int soak_world_fold_compare(const char* a, const char* b) {
	while(*a && soak_world_lower((unsigned char)*a) == soak_world_lower((unsigned char)*b)) { a++; b++; }
	return (int)soak_world_lower((unsigned char)*a)-(int)soak_world_lower((unsigned char)*b);
}
static inline int soak_world_nibble(unsigned char c) {
	return c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 : -1;
}
static inline bool soak_world_decode(const char* token, char* out, size_t capacity) {
	size_t length=strlen(token);
	if(!length || length%2 || length/2 >= capacity) return false;
	for(size_t i=0; i<length/2; i++) {
		int high=soak_world_nibble((unsigned char)token[i*2]);
		int low=soak_world_nibble((unsigned char)token[i*2+1]);
		if(high < 0 || low < 0 || !(high || low)) return false;
		out[i]=(char)(high*16+low);
	}
	out[length/2]=0; return true;
}
static inline bool soak_world_digest_token(const char* token) {
	if(strlen(token) != 64) return false;
	for(unsigned i=0; i<64; i++) if(soak_world_nibble((unsigned char)token[i]) < 0) return false;
	return true;
}
static inline bool soak_world_reserved(const char* name) {
	char stem[9]; size_t n=0;
	while(name[n] && name[n] != '.' && n < sizeof(stem)-1) { stem[n]=(char)soak_world_lower((unsigned char)name[n]); n++; }
	stem[n]=0;
	return !strcmp(stem,"con") || !strcmp(stem,"prn") || !strcmp(stem,"aux") || !strcmp(stem,"nul")
		|| (n == 4 && (!memcmp(stem,"com",3) || !memcmp(stem,"lpt",3)) && stem[3] >= '1' && stem[3] <= '9');
}
static inline bool soak_world_leaf(const char* leaf) {
	size_t length=strlen(leaf);
	if(!length || length > 63 || !strcmp(leaf,".") || !strcmp(leaf,"..") || soak_world_reserved(leaf)) return false;
	for(size_t i=0; i<length; i++) {
		unsigned char c=(unsigned char)leaf[i];
		if(c < 32 || c == 127 || strchr("/\\:<>\"|?*",c)) return false;
		if(c < 128) continue;
		unsigned following=c >= 0xc2 && c <= 0xdf ? 1 : c >= 0xe0 && c <= 0xef ? 2 : c >= 0xf0 && c <= 0xf4 ? 3 : 0;
		if(!following || i+following >= length) return false;
		unsigned char second=(unsigned char)leaf[i+1];
		if((c == 0xe0 && second < 0xa0) || (c == 0xed && second > 0x9f)
		   || (c == 0xf0 && second < 0x90) || (c == 0xf4 && second > 0x8f)) return false;
		for(unsigned n=0; n<following; n++) {
			unsigned char next=(unsigned char)leaf[++i];
			if(next < 0x80 || next > 0xbf) return false;
		}
	}
	return leaf[length-1] != '.' && leaf[length-1] != ' ';
}
static inline bool soak_world_component(const char* component) {
	size_t length=strlen(component);
	if(!length || length > 255 || !strcmp(component,".") || !strcmp(component,"..") || component[length-1] == '.') return false;
	for(size_t i=0; i<length; i++) {
		unsigned char c=(unsigned char)component[i];
		if(!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
	}
	return !soak_world_reserved(component);
}
static inline bool soak_world_relative(const char* relative) {
	size_t length=strlen(relative), start=0; unsigned depth=0;
	if(!length || length > SOAK_WORLD_RELATIVE) return false;
	for(size_t i=0; i<=length; i++) if(!relative[i] || relative[i] == '/') {
		char component[256]; size_t n=i-start;
		if(n >= sizeof component) return false;
		memcpy(component,relative+start,n); component[n]=0;
		if(!soak_world_component(component)) return false;
		if(relative[i] && ++depth > SOAK_WORLD_DEPTH) return false;
		start=i+1;
	}
	return true;
}

static inline bool soak_world_info(const char* path, bool* directory, uint64_t* bytes) {
#ifdef _WIN32
	HANDLE handle=CreateFileA(path,0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,
		OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,NULL);
	if(handle == INVALID_HANDLE_VALUE) return false;
	BY_HANDLE_FILE_INFORMATION info;
	bool ok=GetFileInformationByHandle(handle,&info) != 0;
	if(!CloseHandle(handle)) ok=false;
	if(!ok || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE))) return false;
	*directory=(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	if(!*directory && info.nNumberOfLinks != 1) return false;
	*bytes=((uint64_t)info.nFileSizeHigh<<32)|info.nFileSizeLow;
	return true;
#else
	struct stat st;
#ifdef PLATFORM_WII
	/* libfat has no symbolic or hard links. */
	if(stat(path,&st)) return false;
#else
	if(lstat(path,&st)) return false;
#endif
	if(!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) return false;
	*directory=S_ISDIR(st.st_mode);
#ifndef PLATFORM_WII
	if(!*directory && st.st_nlink != 1) return false;
#endif
	if(st.st_size < 0) return false;
	*bytes=(uint64_t)st.st_size; return true;
#endif
}

/* Check every existing ancestor, including those outside the save tree. Root
 * paths may use the platform separator; manifest relative paths may only '/'. */
static inline bool soak_world_exact_entry(const char* parent, const char* name);
static inline bool soak_world_absolute(const char* path, char out[SOAK_WORLD_PATH]) {
	if(!*path) return false;
	const char* colon=strchr(path,':'); const char* slash=strpbrk(path,"/\\");
	bool absolute=*path == '/' || *path == '\\' || (colon && (!slash || colon < slash));
	int length;
	if(absolute) {
		char cwd[SOAK_WORLD_PATH]; const char* device=NULL;
		if((*path == '/' || *path == '\\') && !colon) {
			if(!getcwd(cwd,sizeof cwd)) return false;
			device=strchr(cwd,':');
		}
		/* A rooted path on Windows/libfat uses the current device. Make it
		 * comparable with an explicitly device-qualified companion path. */
		length=device ? snprintf(out,SOAK_WORLD_PATH,"%.*s%s",(int)(device-cwd+1),cwd,path)
			: snprintf(out,SOAK_WORLD_PATH,"%s",path);
	}
	else {
		char cwd[SOAK_WORLD_PATH];
		if(!getcwd(cwd,sizeof cwd)) return false;
		size_t n=strlen(cwd);
		length=snprintf(out,SOAK_WORLD_PATH,"%s%s%s",cwd,n && (cwd[n-1] == '/' || cwd[n-1] == '\\') ? "" : "/",path);
	}
	if(length <= 0 || length >= (int)SOAK_WORLD_PATH) return false;
	for(int i=0; i<length; i++) if(out[i] == '\\') out[i]='/';
	return true;
}
static inline bool soak_world_ancestors(const char* path, bool want_directory) {
	char copy[SOAK_WORLD_PATH]; size_t start=0;
	if(!soak_world_absolute(path,copy)) return false;
	size_t length=strlen(copy);
	if(copy[0] == '/') start=1;
	for(size_t i=0; i<=length; i++) if(copy[i] == '/' || !copy[i]) {
		if(i == 0) continue;
		if(i == start) return false;
		size_t component=i-start;
		if((component == 1 && copy[start] == '.') || (component == 2 && copy[start] == '.' && copy[start+1] == '.')) return false;
		char end=copy[i]; copy[i]=0;
		bool directory; uint64_t bytes;
		/* Device roots need their slash for both Windows and libfat. */
		bool drive=copy[i-1] == ':' && end == '/';
		if(drive) { copy[i]='/'; char next=copy[i+1]; copy[i+1]=0;
			bool ok;
#ifdef _WIN32
			DWORD attributes=GetFileAttributesA(copy);
			ok=attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE));
			directory=(attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
			ok=soak_world_info(copy,&directory,&bytes);
#endif
			copy[i+1]=next;
			if(!ok || !directory) return false;
		} else {
			bool want=end ? true : want_directory;
#ifdef _WIN32
			if(want) {
				/* Inspect outer parents without requiring directory-list rights.
				 * GetFileAttributes reports the link's reparse bit itself. */
				DWORD attributes=GetFileAttributesA(copy);
				if(attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)
				   || (attributes & (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE))) return false;
			} else
#endif
			if(!soak_world_info(copy,&directory,&bytes) || directory != want) return false;
		}
		copy[i]=end; start=i+1;
	}
	return true;
}

static inline bool soak_world_final_entry(const char* path) {
	char full[SOAK_WORLD_PATH], name[SOAK_WORLD_PATH];
	if(!soak_world_absolute(path,full)) return false;
	char* slash=strrchr(full,'/');
	if(!slash || !slash[1]) return false;
	strcpy(name,slash+1); slash[1]=0;
	return soak_world_exact_entry(full,name);
}

static inline bool soak_world_hash(const char* path, char hex[65], uint64_t* bytes) {
	bool directory; uint64_t expected;
	if(!soak_world_info(path,&directory,&expected) || directory) return false;
	FILE* file=fopen(path,"rb"); if(!file) return false;
	bi_sha256 sha; bi_sha256_init(&sha); *bytes=0;
	/* This startup-only routine is synchronous, never called during traversal
 * recursion. Keep payloads streamed and scratch off the small Wii stack. */
	static unsigned char buffer[8192]; size_t count;
	while((count=fread(buffer,1,sizeof buffer,file)) != 0) {
		if(UINT64_MAX-*bytes < count) { fclose(file); return false; }
		bi_sha256_update(&sha,buffer,count); *bytes += count;
	}
	bool ok=!ferror(file) && *bytes == expected;
	if(fclose(file)) ok=false;
	unsigned char digest[32]; bi_sha256_final(&sha,digest);
	static const char digits[]="0123456789abcdef";
	for(unsigned i=0; i<32; i++) { hex[i*2]=digits[digest[i]>>4]; hex[i*2+1]=digits[digest[i]&15]; }
	hex[64]=0; return ok;
}

/* fopen on FAT/Windows accepts case aliases. Require one exact enumerated
 * spelling and no casefold sibling alias, including directory components. */
static inline bool soak_world_exact_entry(const char* parent, const char* name) {
	DIR* dir=opendir(parent); if(!dir) return false;
	unsigned matches=0, entries=0; bool exact=false, ok=true; struct dirent* entry;
	errno=0;
	while((entry=readdir(dir))) {
		if(!strcmp(entry->d_name,".") || !strcmp(entry->d_name,"..")) continue;
		if(++entries > SOAK_WORLD_ENTRIES) { ok=false; break; }
		if(!soak_world_fold_compare(entry->d_name,name)) { matches++; exact |= !strcmp(entry->d_name,name); }
	}
	if(errno) ok=false;
	if(closedir(dir)) ok=false;
	return ok && exact && matches == 1;
}
static inline bool soak_world_lookup(const char* root, const char* relative, char full[SOAK_WORLD_PATH]) {
	size_t length=strlen(root), start=0, relative_length=strlen(relative);
	if(length+relative_length+2 > SOAK_WORLD_PATH) return false;
	memcpy(full,root,length+1);
	for(size_t i=0; i<=relative_length; i++) if(!relative[i] || relative[i] == '/') {
		char component[256]; size_t n=i-start;
		if(n >= sizeof component) return false;
		memcpy(component,relative+start,n); component[n]=0;
		if(!soak_world_exact_entry(full,component)) return false;
		full[length++]='/'; memcpy(full+length,component,n+1); length += n;
		bool directory; uint64_t bytes;
		if(!soak_world_info(full,&directory,&bytes) || directory != (relative[i] != 0)) return false;
		start=i+1;
	}
	return true;
}

static inline bool soak_world_count_tree(char full[SOAK_WORLD_PATH], char relative[SOAK_WORLD_RELATIVE+1],
	unsigned depth, unsigned* entries, unsigned* files) {
	DIR* dir=opendir(full); if(!dir) return false;
	size_t base=strlen(full), relative_base=strlen(relative); bool ok=true; struct dirent* entry;
	for(;;) {
		errno=0; entry=readdir(dir);
		if(!entry) { if(errno) ok=false; break; }
		if(!strcmp(entry->d_name,".") || !strcmp(entry->d_name,"..")) continue;
		size_t n=strlen(entry->d_name);
		if(++*entries > SOAK_WORLD_ENTRIES || !soak_world_component(entry->d_name)
		   || base+n+2 > SOAK_WORLD_PATH || relative_base+n+(relative_base ? 1 : 0) > SOAK_WORLD_RELATIVE) { ok=false; break; }
		char name[256]; memcpy(name,entry->d_name,n+1);
		full[base]='/'; memcpy(full+base+1,name,n+1);
		size_t at=relative_base;
		if(at) relative[at++]='/';
		memcpy(relative+at,name,n+1);
		bool directory; uint64_t bytes;
		if(!soak_world_info(full,&directory,&bytes)) ok=false;
		else if(directory) {
			full[base]=0;
			if(!soak_world_exact_entry(full,name)) ok=false;
			full[base]='/';
			if(ok && (depth >= SOAK_WORLD_DEPTH || !soak_world_count_tree(full,relative,depth+1,entries,files))) ok=false;
		} else if(++*files > SOAK_WORLD_FILES) ok=false;
		full[base]=0; relative[relative_base]=0;
		if(!ok) break;
	}
	if(closedir(dir)) ok=false;
	return ok;
}
static inline bool soak_world_unsigned(FILE* file, uint64_t* value) {
	char token[24];
	if(!soak_waypoint_token(file,token,sizeof token)) return false;
	uint64_t result=0;
	for(size_t i=0; token[i]; i++) {
		if(token[i] < '0' || token[i] > '9') return false;
		unsigned digit=(unsigned)(token[i]-'0');
		if(result > (UINT64_MAX-digit)/10) return false;
		result=result*10+digit;
	}
	*value=result; return true;
}

static inline enum soak_world_identity soak_world_provenance_check(const char* world_dir,
	const char* prefix, const char* build, int64_t seed, unsigned actors, const char* leaf) {
	char path[SOAK_WORLD_PATH];
	if(!soak_world_leaf(leaf) || actors < 1 || actors > 2 || !soak_world_ancestors(world_dir,true)
	   || !soak_world_final_entry(world_dir)) return SOAK_WORLD_TREE_REFUSED;
	const char* last=world_dir;
	for(const char* at=world_dir; *at; at++) if(*at == '/' || *at == '\\') last=at+1;
	if(strcmp(last,leaf)) return SOAK_WORLD_TREE_REFUSED;
	int length=snprintf(path,sizeof path,"%s.world",prefix);
	if(length < 0 || (size_t)length >= sizeof path || !soak_world_ancestors(path,false)
	   || !soak_world_final_entry(path)) return SOAK_WORLD_MANIFEST_REFUSED;
	char absolute_world[SOAK_WORLD_PATH], absolute_manifest[SOAK_WORLD_PATH];
	if(!soak_world_absolute(world_dir,absolute_world) || !soak_world_absolute(path,absolute_manifest)) return SOAK_WORLD_MANIFEST_REFUSED;
	size_t common=0;
	while(absolute_world[common] && soak_world_lower((unsigned char)absolute_world[common]) == soak_world_lower((unsigned char)absolute_manifest[common])) common++;
	if(!absolute_world[common] && (absolute_manifest[common] == '/' || !absolute_manifest[common])) return SOAK_WORLD_MANIFEST_REFUSED;
	bool directory; uint64_t bytes;
	if(!soak_world_info(path,&directory,&bytes) || directory || bytes > SOAK_WORLD_MANIFEST_BYTES) return SOAK_WORLD_MANIFEST_REFUSED;
	FILE* file=fopen(path,"rb"); if(!file) return SOAK_WORLD_MANIFEST_REFUSED;
	enum soak_world_identity result=SOAK_WORLD_MANIFEST_REFUSED;
	const char* check="manifest_header"; int64_t record=-1;
	char magic[24], actual_build[96], token[SOAK_WORLD_RELATIVE*2+1], actual_leaf[64];
	int64_t version, actual_seed, actual_actors, actual_files;
	if(!soak_waypoint_token(file,magic,sizeof magic) || strcmp(magic,"CWSOAK_WORLD")
	   || !soak_waypoint_integer(file,1,1,&version) || !soak_waypoint_token(file,actual_build,sizeof actual_build)
	   || strcmp(actual_build,build) || !soak_waypoint_integer(file,INT64_MIN,INT64_MAX,&actual_seed) || actual_seed != seed
	   || !soak_waypoint_token(file,token,sizeof token) || !soak_world_decode(token,actual_leaf,sizeof actual_leaf) || strcmp(actual_leaf,leaf)
	   || !soak_waypoint_integer(file,1,2,&actual_actors) || actual_actors != actors
	   || !soak_waypoint_integer(file,1,SOAK_WORLD_FILES,&actual_files)) goto done;
	for(unsigned actor=0; actor<actors; actor++) {
		int64_t index; char expected[65], actual[65]; uint64_t size;
		check="route_binding"; record=actor;
		result=SOAK_WORLD_ROUTE_REFUSED;
		if(!soak_waypoint_integer(file,0,1,&index) || index != actor || !soak_waypoint_token(file,expected,sizeof expected)
		   || !soak_world_digest_token(expected)) goto done;
		length=snprintf(path,sizeof path,"%s.p%u.route",prefix,actor);
		if(length < 0 || (size_t)length >= sizeof path || !soak_world_ancestors(path,false) || !soak_world_final_entry(path)
		   || !soak_world_hash(path,actual,&size) || strcmp(expected,actual)) goto done;
	}
	char previous[SOAK_WORLD_RELATIVE+1]={0}, relative[SOAK_WORLD_RELATIVE+1];
	for(int64_t index=0; index<actual_files; index++) {
		char expected[65], actual[65]; uint64_t expected_size, actual_size;
		check="payload_record"; record=index; result=SOAK_WORLD_MANIFEST_REFUSED;
		if(!soak_waypoint_token(file,token,sizeof token) || !soak_world_decode(token,relative,sizeof relative)
		   || !soak_world_relative(relative) || (index && soak_world_fold_compare(previous,relative) >= 0)
		   || !soak_world_unsigned(file,&expected_size) || !soak_waypoint_token(file,expected,sizeof expected)
		   || !soak_world_digest_token(expected)) goto done;
		check="payload_path"; result=SOAK_WORLD_TREE_REFUSED;
		if(!soak_world_lookup(world_dir,relative,path)) goto done;
		check="payload_bytes"; result=SOAK_WORLD_PAYLOAD_REFUSED;
		if(!soak_world_hash(path,actual,&actual_size) || actual_size != expected_size || strcmp(actual,expected)) goto done;
		memcpy(previous,relative,strlen(relative)+1);
	}
	check="manifest_trailer"; record=-1; result=SOAK_WORLD_MANIFEST_REFUSED;
	int extra;
	do { extra=fgetc(file); } while(extra != EOF && isspace((unsigned char)extra));
	if(extra != EOF || ferror(file)) goto done;
	check="actual_file_set"; result=SOAK_WORLD_TREE_REFUSED;
	length=snprintf(path,sizeof path,"%s",world_dir); relative[0]=0;
	unsigned entries=0, files=0;
	if(length < 0 || (size_t)length >= sizeof path || !soak_world_count_tree(path,relative,0,&entries,&files) || files != (unsigned)actual_files) goto done;
	result=SOAK_WORLD_MATCH;
done:
	if(fclose(file)) { result=SOAK_WORLD_MANIFEST_REFUSED; check="manifest_close"; }
	if(result != SOAK_WORLD_MATCH) fprintf(stderr,"[soak_world] REFUSED reason=%u check=%s record=%lld\n",(unsigned)result,check,(long long)record);
	return result;
}
#endif
