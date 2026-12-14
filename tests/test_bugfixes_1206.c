/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	RED->GREEN regression tests for overnight bug-hunt batch (2026-12-06):
	  T1: beta_import_jar.c 32-bit signed long overflow in ZIP CD, LFH offset,
	      and LFH data+csize bounds checks on PPC32 / Windows LLP64.
	  T2: hw_tel_ring.h graded pickup_row survival when save_path_io floods
	      all ordinary observer slots (FLAKES.md row 17) while preserving
	      unpaced save_path_io drop accounting and heartbeat delivery.
*/

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define CW_GETPID() ((unsigned long)_getpid())
#else
#include <unistd.h>
#define CW_GETPID() ((unsigned long)getpid())
#endif

#include "platform/beta_import_internal.h"
#include "platform/hw_tel_ring.h"

static void put_le16(uint8_t* p, uint16_t v) {
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
	p[2] = (uint8_t)((v >> 16) & 0xFFu);
	p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static bool write_bytes(const char* path, const uint8_t* data, size_t len) {
	FILE* fp = fopen(path, "wb");
	if(!fp)
		return false;
	bool ok = (fwrite(data, 1, len, fp) == len);
	fclose(fp);
	return ok;
}

static bool dummy_sink(void* user, const uint8_t* data, size_t len) {
	(void)user;
	(void)data;
	(void)len;
	return true;
}

/* T1a: ZIP EOCD with cd_off = 0x80000000u (negative when cast to 32-bit signed
 * long on Wii PPC32 / Windows LLP64) must fail with BI_ZIP_BAD_CD before any
 * malloc/fseek, never bypass the bounds check and return BI_ZIP_IO. */
static void test_zip_cd_off_signed_overflow(void) {
	char path[96];
	snprintf(path, sizeof(path), "cw_test_zip_cd_%lu.zip", CW_GETPID());
	uint8_t zip[64];
	memset(zip, 0, sizeof(zip));
	/* EOCD at offset 42 (22 bytes). */
	uint8_t* e = zip + 42;
	put_le32(e + 0, 0x06054b50u);  /* EOCD sig */
	put_le16(e + 4, 0u);           /* disk */
	put_le16(e + 6, 0u);           /* cd_disk */
	put_le16(e + 8, 1u);           /* n_disk */
	put_le16(e + 10, 1u);          /* n_total */
	put_le32(e + 12, 46u);         /* cd_size */
	put_le32(e + 16, 0x80000000u); /* cd_off: bit 31 set, != 0xFFFFFFFFu */
	put_le16(e + 20, 0u);          /* comment_len */

	assert(write_bytes(path, zip, sizeof(zip)));
	bi_zip* z = NULL;
	enum bi_zip_err err = bi_zip_open(path, &z);
	remove(path);
	assert(z == NULL);
	if(err != BI_ZIP_BAD_CD) {
		fprintf(stderr,
				"FAIL T1a: expected BI_ZIP_BAD_CD (%d), got %d "
				"(cd_off=0x80000000 bypassed signed long check!)\n",
				(int)BI_ZIP_BAD_CD, (int)err);
		exit(1);
	}
	printf("PASS T1a: ZIP cd_off=0x80000000 rejected with BI_ZIP_BAD_CD\n");
}

/* T1b: Valid ZIP CD whose entry has local_offset = 0x80000000u (negative when
 * cast to 32-bit signed long) must fail with BI_ZIP_BAD_LOCAL, never bypass
 * bounds checks and call fseek with a negative offset. */
static void test_zip_local_offset_signed_overflow(void) {
	char path[96];
	snprintf(path, sizeof(path), "cw_test_zip_lfh_%lu.zip", CW_GETPID());
	uint8_t zip[47 + 22];
	memset(zip, 0, sizeof(zip));
	/* Central directory header at offset 0 (47 bytes: 46 + 1-byte name "a"). */
	uint8_t* cd = zip;
	put_le32(cd + 0, 0x02014b50u);  /* CDH sig */
	put_le16(cd + 8, 0u);           /* flags */
	put_le16(cd + 10, 0u);          /* method = stored */
	put_le32(cd + 16, 0u);          /* crc */
	put_le32(cd + 20, 0u);          /* csize */
	put_le32(cd + 24, 0u);          /* usize */
	put_le16(cd + 28, 1u);          /* name_len */
	put_le16(cd + 30, 0u);          /* extra_len */
	put_le16(cd + 32, 0u);          /* comment_len */
	put_le32(cd + 42, 0x80000000u); /* local_offset: bit 31 set */
	cd[46] = 'a';
	/* EOCD at offset 47 (22 bytes). */
	uint8_t* e = zip + 47;
	put_le32(e + 0, 0x06054b50u);
	put_le16(e + 8, 1u);
	put_le16(e + 10, 1u);
	put_le32(e + 12, 47u); /* cd_size */
	put_le32(e + 16, 0u);  /* cd_off */

	assert(write_bytes(path, zip, sizeof(zip)));
	bi_zip* z = NULL;
	assert(bi_zip_open(path, &z) == BI_ZIP_OK && z != NULL);
	bi_zip_entry ent;
	assert(bi_zip_entry_at(z, 0, &ent));
	assert(ent.local_offset == 0x80000000u);

	enum bi_zip_err err = bi_zip_extract(z, &ent, dummy_sink, NULL, NULL);
	bi_zip_close(z);
	remove(path);
	if(err != BI_ZIP_BAD_LOCAL) {
		fprintf(stderr,
				"FAIL T1b: expected BI_ZIP_BAD_LOCAL (%d), got %d "
				"(local_offset=0x80000000 bypassed signed long check!)\n",
				(int)BI_ZIP_BAD_LOCAL, (int)err);
		exit(1);
	}
	printf("PASS T1b: ZIP local_offset=0x80000000 rejected with BI_ZIP_BAD_LOCAL\n");
}

/* T1c: Valid local_offset (0 <= LONG_MAX) and valid csize (<= file_sz) with
 * an LFH whose name_len + extra_len pushes data + csize past file_sz must
 * hit the uint64_t data bounds check and fail with BI_ZIP_BAD_LOCAL. */
static void test_zip_lfh_data_csize_overflow(void) {
	char path[96];
	snprintf(path, sizeof(path), "cw_test_zip_data_%lu.zip", CW_GETPID());
	/* LFH (31 bytes: 30 + "a") + CDH (47 bytes) + EOCD (22 bytes) = 100 bytes. */
	uint8_t zip[31 + 47 + 22];
	memset(zip, 0, sizeof(zip));
	/* LFH at offset 0. */
	uint8_t* lfh = zip;
	put_le32(lfh + 0, 0x04034b50u); /* LFH sig */
	put_le16(lfh + 26, 1u);         /* name_len */
	put_le16(lfh + 28, 0xFFFFu);    /* extra_len: pushes data past file_sz */
	lfh[30] = 'a';
	/* CDH at offset 31. */
	uint8_t* cd = zip + 31;
	put_le32(cd + 0, 0x02014b50u);
	put_le16(cd + 10, 0u);  /* method = stored */
	put_le32(cd + 20, 16u); /* csize <= file_sz */
	put_le32(cd + 24, 16u); /* usize == csize */
	put_le16(cd + 28, 1u);  /* name_len */
	put_le32(cd + 42, 0u);  /* local_offset = 0 */
	cd[46] = 'a';
	/* EOCD at offset 78. */
	uint8_t* e = zip + 78;
	put_le32(e + 0, 0x06054b50u);
	put_le16(e + 8, 1u);
	put_le16(e + 10, 1u);
	put_le32(e + 12, 47u); /* cd_size */
	put_le32(e + 16, 31u); /* cd_off */

	assert(write_bytes(path, zip, sizeof(zip)));
	bi_zip* z = NULL;
	assert(bi_zip_open(path, &z) == BI_ZIP_OK && z != NULL);
	bi_zip_entry ent;
	assert(bi_zip_entry_at(z, 0, &ent));
	assert(ent.local_offset == 0u && ent.csize == 16u);

	enum bi_zip_err err = bi_zip_extract(z, &ent, dummy_sink, NULL, NULL);
	bi_zip_close(z);
	remove(path);
	if(err != BI_ZIP_BAD_LOCAL) {
		fprintf(stderr,
				"FAIL T1c: expected BI_ZIP_BAD_LOCAL (%d), got %d "
				"(data+csize signed long overflow!)\n",
				(int)BI_ZIP_BAD_LOCAL, (int)err);
		exit(1);
	}
	printf("PASS T1c: ZIP LFH data+csize overflow rejected with BI_ZIP_BAD_LOCAL\n");
}

/* T2: FLAKES.md row 17 — graded pickup_row rows reserve slot 4 (reserve = 0u;
 * heartbeats have their own hb_line lane) so an unpaced save_path_io burst
 * (reserve = 1u) can fill only 3 slots and NEVER drops pickup_row. */
static struct cw_tel_ring s_tel_ring;

static void test_tel_ring_save_path_io_does_not_drop_pickup_row(void) {
	memset(&s_tel_ring, 0, sizeof(s_tel_ring));

	const char* diag_line
		= "{\"event\":\"save_path_io\",\"marker\":\"region_stat\","
		  "\"open_n\":1,\"open_us\":10,\"total_us\":20,\"span_us\":30,"
		  "\"cache_selects\":1,\"cache_hits\":1,\"cache_fallbacks\":0}";
	const char* pickup_line
		= "{\"event\":\"pickup_row\",\"tick\":42,\"items\":1}";

	/* Flood 6 save_path_io rows before the sender drains anything:
	 * unpaced save_path_io fills 3 ordinary slots (reserve=1) and drops 3,
	 * leaving slot 4 open so graded pickup_row is STILL admitted, and
	 * a heartbeat still succeeds via its dedicated hb_line lane. */
	for(int i = 0; i < 6; i++)
		(void)cw_tel_publish_observer(&s_tel_ring, diag_line);

	uint32_t drops_after_flood = s_tel_ring.drops;
	bool pickup_ok = cw_tel_publish_observer(&s_tel_ring, pickup_line);
	bool hb_ok = cw_tel_publish_hb(&s_tel_ring, "{\"event\":\"hb\",\"seq\":1}");
	if(!pickup_ok || !hb_ok || drops_after_flood != 3u
	   || s_tel_ring.drops != drops_after_flood) {
		fprintf(stderr,
				"FAIL T2: pickup_ok=%d hb_ok=%d drops_after_flood=%u drops=%u "
				"(save_path_io flooded graded observer slot!)\n",
				pickup_ok ? 1 : 0, hb_ok ? 1 : 0, (unsigned)drops_after_flood,
				(unsigned)s_tel_ring.drops);
		exit(1);
	}
	printf("PASS T2: save_path_io burst dropped 3/6; graded pickup_row + heartbeat both admitted (0 extra drops)\n");
}

int main(void) {
	test_zip_cd_off_signed_overflow();
	test_zip_local_offset_signed_overflow();
	test_zip_lfh_data_csize_overflow();
	test_tel_ring_save_path_io_does_not_drop_pickup_row();
	printf("ALL test_bugfixes_1206 PASSED\n");
	return 0;
}
