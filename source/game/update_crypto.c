/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "update_crypto.h"

#include <string.h>

/* ---- Endian-safe byte & wipe helpers (PowerPC BE & x86 LE) -------------- */

/* Volatile byte wipe immune to dead-store elimination under -O3 / -flto. */
static void secure_zero(void* p, size_t n) {
	volatile uint8_t* vp = (volatile uint8_t*)p;
	while(n--)
		*vp++ = 0;
}

static uint32_t load_be32(const uint8_t* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void store_be32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint64_t load_be64(const uint8_t* p) {
	return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48)
		| ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32)
		| ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16)
		| ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}

static void store_be64(uint8_t* p, uint64_t v) {
	p[0] = (uint8_t)(v >> 56);
	p[1] = (uint8_t)(v >> 48);
	p[2] = (uint8_t)(v >> 40);
	p[3] = (uint8_t)(v >> 32);
	p[4] = (uint8_t)(v >> 24);
	p[5] = (uint8_t)(v >> 16);
	p[6] = (uint8_t)(v >> 8);
	p[7] = (uint8_t)v;
}

static uint32_t rotr32(uint32_t x, unsigned n) {
	return (x >> n) | (x << (32u - n));
}

static uint64_t rotr64(uint64_t x, unsigned n) {
	return (x >> n) | (x << (64u - n));
}

static bool ct_memeq(const uint8_t* a, const uint8_t* b, size_t n) {
	uint8_t diff = 0;
	for(size_t i = 0; i < n; i++)
		diff |= (uint8_t)(a[i] ^ b[i]);
	return diff == 0;
}

/* Standard C99 floor-division by 2^shift without UB on negative right-shift. */
static int64_t floor_div_pow2(int64_t x, unsigned shift) {
	if(x >= 0)
		return x >> shift;
	return -(((-x - 1) >> shift) + 1);
}

/* ---- SHA-256 (FIPS 180-4) ----------------------------------------------- */

static const uint32_t SHA256_K[64] = {
	0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
	0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
	0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
	0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
	0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
	0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
	0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
	0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
	0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
	0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
	0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
	0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
	0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
	0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
	0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
	0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static void sha256_compress(uint32_t state[8], const uint8_t block[64]) {
	uint32_t w[64];
	for(unsigned i = 0; i < 16u; i++)
		w[i] = load_be32(block + i * 4u);
	for(unsigned i = 16u; i < 64u; i++) {
		uint32_t s0 = rotr32(w[i - 15u], 7u) ^ rotr32(w[i - 15u], 18u)
			^ (w[i - 15u] >> 3);
		uint32_t s1 = rotr32(w[i - 2u], 17u) ^ rotr32(w[i - 2u], 19u)
			^ (w[i - 2u] >> 10);
		w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
	}

	uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
	uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

	for(unsigned i = 0; i < 64u; i++) {
		uint32_t S1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
		uint32_t ch = (e & f) ^ ((~e) & g);
		uint32_t t1 = h + S1 + ch + SHA256_K[i] + w[i];
		uint32_t S0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t t2 = S0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;
	secure_zero(w, sizeof(w));
}

void cw_sha256_init(struct cw_sha256_ctx* ctx) {
	if(!ctx)
		return;
	ctx->state[0] = 0x6a09e667u;
	ctx->state[1] = 0xbb67ae85u;
	ctx->state[2] = 0x3c6ef372u;
	ctx->state[3] = 0xa54ff53au;
	ctx->state[4] = 0x510e527fu;
	ctx->state[5] = 0x9b05688cu;
	ctx->state[6] = 0x1f83d9abu;
	ctx->state[7] = 0x5be0cd19u;
	ctx->total_bytes = 0;
	ctx->buf_len = 0;
}

bool cw_sha256_update(struct cw_sha256_ctx* ctx, const void* data, size_t len) {
	if(!ctx)
		return false;
	if(len == 0)
		return true;
	if(!data)
		return false;
	const uint8_t* p = (const uint8_t*)data;
	ctx->total_bytes += (uint64_t)len;

	if(ctx->buf_len > 0) {
		size_t need = 64u - ctx->buf_len;
		if(len < need) {
			memcpy(ctx->buf + ctx->buf_len, p, len);
			ctx->buf_len += len;
			return true;
		}
		memcpy(ctx->buf + ctx->buf_len, p, need);
		sha256_compress(ctx->state, ctx->buf);
		p += need;
		len -= need;
		ctx->buf_len = 0;
	}

	while(len >= 64u) {
		sha256_compress(ctx->state, p);
		p += 64u;
		len -= 64u;
	}

	if(len > 0) {
		memcpy(ctx->buf, p, len);
		ctx->buf_len = len;
	}
	return true;
}

void cw_sha256_final(struct cw_sha256_ctx* ctx,
					 uint8_t out[CW_SHA256_DIGEST_SIZE]) {
	if(!ctx || !out)
		return;
	uint64_t total_bits = ctx->total_bytes << 3;
	ctx->buf[ctx->buf_len++] = 0x80u;
	if(ctx->buf_len > 56u) {
		memset(ctx->buf + ctx->buf_len, 0, 64u - ctx->buf_len);
		sha256_compress(ctx->state, ctx->buf);
		ctx->buf_len = 0;
	}
	memset(ctx->buf + ctx->buf_len, 0, 56u - ctx->buf_len);
	store_be64(ctx->buf + 56u, total_bits);
	sha256_compress(ctx->state, ctx->buf);

	for(unsigned i = 0; i < 8u; i++)
		store_be32(out + i * 4u, ctx->state[i]);
	secure_zero(ctx, sizeof(*ctx));
}

bool cw_sha256(const void* data, size_t len,
			   uint8_t out[CW_SHA256_DIGEST_SIZE]) {
	if(!out)
		return false;
	if(!data && len > 0) {
		memset(out, 0, CW_SHA256_DIGEST_SIZE);
		return false;
	}
	struct cw_sha256_ctx ctx;
	cw_sha256_init(&ctx);
	if(!cw_sha256_update(&ctx, data, len)) {
		secure_zero(&ctx, sizeof(ctx));
		memset(out, 0, CW_SHA256_DIGEST_SIZE);
		return false;
	}
	cw_sha256_final(&ctx, out);
	return true;
}

/* ---- SHA-512 (FIPS 180-4) ----------------------------------------------- */

static const uint64_t SHA512_K[80] = {
	UINT64_C(0x428a2f98d728ae22), UINT64_C(0x7137449123ef65cd),
	UINT64_C(0xb5c0fbcfec4d3b2f), UINT64_C(0xe9b5dba58189dbbc),
	UINT64_C(0x3956c25bf348b538), UINT64_C(0x59f111f1b605d019),
	UINT64_C(0x923f82a4af194f9b), UINT64_C(0xab1c5ed5da6d8118),
	UINT64_C(0xd807aa98a3030242), UINT64_C(0x12835b0145706fbe),
	UINT64_C(0x243185be4ee4b28c), UINT64_C(0x550c7dc3d5ffb4e2),
	UINT64_C(0x72be5d74f27b896f), UINT64_C(0x80deb1fe3b1696b1),
	UINT64_C(0x9bdc06a725c71235), UINT64_C(0xc19bf174cf692694),
	UINT64_C(0xe49b69c19ef14ad2), UINT64_C(0xefbe4786384f25e3),
	UINT64_C(0x0fc19dc68b8cd5b5), UINT64_C(0x240ca1cc77ac9c65),
	UINT64_C(0x2de92c6f592b0275), UINT64_C(0x4a7484aa6ea6e483),
	UINT64_C(0x5cb0a9dcbd41fbd4), UINT64_C(0x76f988da831153b5),
	UINT64_C(0x983e5152ee66dfab), UINT64_C(0xa831c66d2db43210),
	UINT64_C(0xb00327c898fb213f), UINT64_C(0xbf597fc7beef0ee4),
	UINT64_C(0xc6e00bf33da88fc2), UINT64_C(0xd5a79147930aa725),
	UINT64_C(0x06ca6351e003826f), UINT64_C(0x142929670a0e6e70),
	UINT64_C(0x27b70a8546d22ffc), UINT64_C(0x2e1b21385c26c926),
	UINT64_C(0x4d2c6dfc5ac42aed), UINT64_C(0x53380d139d95b3df),
	UINT64_C(0x650a73548baf63de), UINT64_C(0x766a0abb3c77b2a8),
	UINT64_C(0x81c2c92e47edaee6), UINT64_C(0x92722c851482353b),
	UINT64_C(0xa2bfe8a14cf10364), UINT64_C(0xa81a664bbc423001),
	UINT64_C(0xc24b8b70d0f89791), UINT64_C(0xc76c51a30654be30),
	UINT64_C(0xd192e819d6ef5218), UINT64_C(0xd69906245565a910),
	UINT64_C(0xf40e35855771202a), UINT64_C(0x106aa07032bbd1b8),
	UINT64_C(0x19a4c116b8d2d0c8), UINT64_C(0x1e376c085141ab53),
	UINT64_C(0x2748774cdf8eeb99), UINT64_C(0x34b0bcb5e19b48a8),
	UINT64_C(0x391c0cb3c5c95a63), UINT64_C(0x4ed8aa4ae3418acb),
	UINT64_C(0x5b9cca4f7763e373), UINT64_C(0x682e6ff3d6b2b8a3),
	UINT64_C(0x748f82ee5defb2fc), UINT64_C(0x78a5636f43172f60),
	UINT64_C(0x84c87814a1f0ab72), UINT64_C(0x8cc702081a6439ec),
	UINT64_C(0x90befffa23631e28), UINT64_C(0xa4506cebde82bde9),
	UINT64_C(0xbef9a3f7b2c67915), UINT64_C(0xc67178f2e372532b),
	UINT64_C(0xca273eceea26619c), UINT64_C(0xd186b8c721c0c207),
	UINT64_C(0xeada7dd6cde0eb1e), UINT64_C(0xf57d4f7fee6ed178),
	UINT64_C(0x06f067aa72176fba), UINT64_C(0x0a637dc5a2c898a6),
	UINT64_C(0x113f9804bef90dae), UINT64_C(0x1b710b35131c471b),
	UINT64_C(0x28db77f523047d84), UINT64_C(0x32caab7b40c72493),
	UINT64_C(0x3c9ebe0a15c9bebc), UINT64_C(0x431d67c49c100d4c),
	UINT64_C(0x4cc5d4becb3e42b6), UINT64_C(0x597f299cfc657e2a),
	UINT64_C(0x5fcb6fab3ad6faec), UINT64_C(0x6c44198c4a475817),
};

static void sha512_compress(uint64_t state[8], const uint8_t block[128]) {
	uint64_t w[80];
	for(unsigned i = 0; i < 16u; i++)
		w[i] = load_be64(block + i * 8u);
	for(unsigned i = 16u; i < 80u; i++) {
		uint64_t s0 = rotr64(w[i - 15u], 1u) ^ rotr64(w[i - 15u], 8u)
			^ (w[i - 15u] >> 7);
		uint64_t s1 = rotr64(w[i - 2u], 19u) ^ rotr64(w[i - 2u], 61u)
			^ (w[i - 2u] >> 6);
		w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
	}

	uint64_t a = state[0], b = state[1], c = state[2], d = state[3];
	uint64_t e = state[4], f = state[5], g = state[6], h = state[7];

	for(unsigned i = 0; i < 80u; i++) {
		uint64_t S1 = rotr64(e, 14u) ^ rotr64(e, 18u) ^ rotr64(e, 41u);
		uint64_t ch = (e & f) ^ ((~e) & g);
		uint64_t t1 = h + S1 + ch + SHA512_K[i] + w[i];
		uint64_t S0 = rotr64(a, 28u) ^ rotr64(a, 34u) ^ rotr64(a, 39u);
		uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint64_t t2 = S0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;
	secure_zero(w, sizeof(w));
}

void cw_sha512_init(struct cw_sha512_ctx* ctx) {
	if(!ctx)
		return;
	ctx->state[0] = UINT64_C(0x6a09e667f3bcc908);
	ctx->state[1] = UINT64_C(0xbb67ae8584caa73b);
	ctx->state[2] = UINT64_C(0x3c6ef372fe94f82b);
	ctx->state[3] = UINT64_C(0xa54ff53a5f1d36f1);
	ctx->state[4] = UINT64_C(0x510e527fade682d1);
	ctx->state[5] = UINT64_C(0x9b05688c2b3e6c1f);
	ctx->state[6] = UINT64_C(0x1f83d9abfb41bd6b);
	ctx->state[7] = UINT64_C(0x5be0cd19137e2179);
	ctx->total_lo = 0;
	ctx->total_hi = 0;
	ctx->buf_len = 0;
}

bool cw_sha512_update(struct cw_sha512_ctx* ctx, const void* data, size_t len) {
	if(!ctx)
		return false;
	if(len == 0)
		return true;
	if(!data)
		return false;
	const uint8_t* p = (const uint8_t*)data;

	uint64_t add_bits = (uint64_t)len << 3;
	uint64_t prev_lo = ctx->total_lo;
	ctx->total_lo += add_bits;
	if(ctx->total_lo < prev_lo)
		ctx->total_hi++;
	ctx->total_hi += (uint64_t)len >> 61;

	if(ctx->buf_len > 0) {
		size_t need = 128u - ctx->buf_len;
		if(len < need) {
			memcpy(ctx->buf + ctx->buf_len, p, len);
			ctx->buf_len += len;
			return true;
		}
		memcpy(ctx->buf + ctx->buf_len, p, need);
		sha512_compress(ctx->state, ctx->buf);
		p += need;
		len -= need;
		ctx->buf_len = 0;
	}

	while(len >= 128u) {
		sha512_compress(ctx->state, p);
		p += 128u;
		len -= 128u;
	}

	if(len > 0) {
		memcpy(ctx->buf, p, len);
		ctx->buf_len = len;
	}
	return true;
}

void cw_sha512_final(struct cw_sha512_ctx* ctx,
					 uint8_t out[CW_SHA512_DIGEST_SIZE]) {
	if(!ctx || !out)
		return;
	ctx->buf[ctx->buf_len++] = 0x80u;
	if(ctx->buf_len > 112u) {
		memset(ctx->buf + ctx->buf_len, 0, 128u - ctx->buf_len);
		sha512_compress(ctx->state, ctx->buf);
		ctx->buf_len = 0;
	}
	memset(ctx->buf + ctx->buf_len, 0, 112u - ctx->buf_len);
	store_be64(ctx->buf + 112u, ctx->total_hi);
	store_be64(ctx->buf + 120u, ctx->total_lo);
	sha512_compress(ctx->state, ctx->buf);

	for(unsigned i = 0; i < 8u; i++)
		store_be64(out + i * 8u, ctx->state[i]);
	secure_zero(ctx, sizeof(*ctx));
}

bool cw_sha512(const void* data, size_t len,
			   uint8_t out[CW_SHA512_DIGEST_SIZE]) {
	if(!out)
		return false;
	if(!data && len > 0) {
		memset(out, 0, CW_SHA512_DIGEST_SIZE);
		return false;
	}
	struct cw_sha512_ctx ctx;
	cw_sha512_init(&ctx);
	if(!cw_sha512_update(&ctx, data, len)) {
		secure_zero(&ctx, sizeof(ctx));
		memset(out, 0, CW_SHA512_DIGEST_SIZE);
		return false;
	}
	cw_sha512_final(&ctx, out);
	return true;
}

/* ---- Ed25519 (RFC 8032) over F_(2^255 - 19) ----------------------------- */

typedef int64_t gf[16];

/* Extended twisted Edwards coordinates: (X, Y, Z, T) with x=X/Z, y=Y/Z,
 * xy=T/Z. Wrapped in a struct so `const struct ge_ext*` is clean ISO C99/C11
 * without array-pointer qualifier conversions (-Wpedantic clean). */
struct ge_ext {
	gf c[4];
};

static const gf GF_ZERO = {0};
static const gf GF_ONE = {1};
static const gf GF_D = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141,
						0x0a4d, 0x0070, 0xe898, 0x7779, 0x4079, 0x8cc7,
						0xfe73, 0x2b6f, 0x6cee, 0x5203};
static const gf GF_D2 = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283,
						 0x149a, 0x00e0, 0xd130, 0xeef3, 0x80f2, 0x198e,
						 0xfce7, 0x56df, 0xd9dc, 0x2406};
static const gf GF_BX = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525,
						 0xc760, 0x692c, 0xdc5c, 0xfdd6, 0xe231, 0xc0a4,
						 0x53fe, 0xcd6e, 0x36d3, 0x2169};
static const gf GF_BY = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
						 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
						 0x6666, 0x6666, 0x6666, 0x6666};
static const gf GF_SQRT_M1 = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f,
							  0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x0099, 0x2b4d,
							  0xdf0b, 0x4fc1, 0x2480, 0x2b83};

/* Group order L = 2^252 + 27742317777372353535851937790883648493 (LE).
 * Note: bytes [16..30] are 0x00, which sc_mod_l relies on when iterating
 * j in [i-32, i-12) (indices 0..19 of ED25519_L). */
static const uint8_t ED25519_L[32] = {
	0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
	0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
};

static void fe_copy(gf o, const gf a) {
	for(int i = 0; i < 16; i++)
		o[i] = a[i];
}

static void fe_carry(gf o) {
	for(int i = 0; i < 16; i++) {
		o[i] += INT64_C(65536);
		int64_t c = floor_div_pow2(o[i], 16u);
		if(i < 15)
			o[i + 1] += c - 1;
		else
			o[0] += 38 * (c - 1);
		o[i] -= c * INT64_C(65536);
	}
}

static void fe_cswap(gf p, gf q, uint8_t b) {
	int64_t mask = -(int64_t)(b & 1u);
	for(int i = 0; i < 16; i++) {
		int64_t t = (p[i] ^ q[i]) & mask;
		p[i] ^= t;
		q[i] ^= t;
	}
}

static void fe_add(gf o, const gf a, const gf b) {
	for(int i = 0; i < 16; i++)
		o[i] = a[i] + b[i];
}

static void fe_sub(gf o, const gf a, const gf b) {
	for(int i = 0; i < 16; i++)
		o[i] = a[i] - b[i];
}

static void fe_mul(gf o, const gf a, const gf b) {
	int64_t t[31];
	for(int i = 0; i < 31; i++)
		t[i] = 0;
	for(int i = 0; i < 16; i++) {
		for(int j = 0; j < 16; j++)
			t[i + j] += a[i] * b[j];
	}
	for(int i = 0; i < 15; i++)
		t[i] += 38 * t[i + 16];
	for(int i = 0; i < 16; i++)
		o[i] = t[i];
	fe_carry(o);
	fe_carry(o);
}

static void fe_sq(gf o, const gf a) {
	fe_mul(o, a, a);
}

/* o = a^(p-2) mod p (modular inverse). */
static void fe_inv(gf o, const gf a) {
	gf c;
	fe_copy(c, a);
	for(int i = 253; i >= 0; i--) {
		fe_sq(c, c);
		if(i != 2 && i != 4)
			fe_mul(c, c, a);
	}
	fe_copy(o, c);
}

/* o = a^((p-5)/8) mod p = a^(2^252 - 3) mod p. */
static void fe_pow2523(gf o, const gf a) {
	gf c;
	fe_copy(c, a);
	for(int i = 250; i >= 0; i--) {
		fe_sq(c, c);
		if(i != 1)
			fe_mul(c, c, a);
	}
	fe_copy(o, c);
}

/* Reduce field element strictly into [0, p-1] and pack to 32 LE bytes. */
static void fe_pack(uint8_t o[32], const gf n) {
	gf m, t;
	fe_copy(t, n);
	fe_carry(t);
	fe_carry(t);
	fe_carry(t);

	for(int j = 0; j < 2; j++) {
		m[0] = t[0] - 0xffed;
		for(int i = 1; i < 15; i++) {
			m[i] = t[i] - 0xffff - ((m[i - 1] < 0) ? 1 : 0);
			m[i - 1] &= 0xffff;
		}
		m[15] = t[15] - 0x7fff - ((m[14] < 0) ? 1 : 0);
		uint8_t borrow = (m[15] < 0) ? 1u : 0u;
		m[14] &= 0xffff;
		fe_cswap(t, m, (uint8_t)(1u - borrow));
	}

	for(int i = 0; i < 16; i++) {
		o[2 * i] = (uint8_t)(t[i] & 0xff);
		o[2 * i + 1] = (uint8_t)((t[i] >> 8) & 0xff);
	}
}

static bool fe_eq(const gf a, const gf b) {
	uint8_t sa[32], sb[32];
	fe_pack(sa, a);
	fe_pack(sb, b);
	return ct_memeq(sa, sb, 32u);
}

static bool fe_is_zero(const gf a) {
	uint8_t s[32];
	fe_pack(s, a);
	uint8_t acc = 0;
	for(int i = 0; i < 32; i++)
		acc |= s[i];
	return acc == 0;
}

static uint8_t fe_parity(const gf a) {
	uint8_t s[32];
	fe_pack(s, a);
	return (uint8_t)(s[0] & 1u);
}

static void fe_unpack_y(gf o, const uint8_t s[32]) {
	for(int i = 0; i < 16; i++)
		o[i] = (int64_t)s[2 * i] + ((int64_t)s[2 * i + 1] << 8);
	o[15] &= 0x7fff;
}

/* Reject non-canonical encoded y >= 2^255 - 19 (RFC 8032 section 5.1.3). */
static bool encoded_y_is_canonical(const uint8_t s[32]) {
	uint8_t top = (uint8_t)(s[31] & 0x7fu);
	if(top < 0x7fu)
		return true;
	for(int i = 30; i >= 1; i--) {
		if(s[i] < 0xffu)
			return true;
	}
	return s[0] < 0xedu;
}

static bool scalar_is_canonical(const uint8_t s[32]) {
	for(int i = 31; i >= 0; i--) {
		if(s[i] < ED25519_L[i])
			return true;
		if(s[i] > ED25519_L[i])
			return false;
	}
	return false;
}

static void ge_add(struct ge_ext* p, const struct ge_ext* q) {
	gf a, b, c, d, t, e, f, g, h;
	fe_sub(a, p->c[1], p->c[0]);
	fe_sub(t, q->c[1], q->c[0]);
	fe_mul(a, a, t);
	fe_add(b, p->c[0], p->c[1]);
	fe_add(t, q->c[0], q->c[1]);
	fe_mul(b, b, t);
	fe_mul(c, p->c[3], q->c[3]);
	fe_mul(c, c, GF_D2);
	fe_mul(d, p->c[2], q->c[2]);
	fe_add(d, d, d);
	fe_sub(e, b, a);
	fe_sub(f, d, c);
	fe_add(g, d, c);
	fe_add(h, b, a);

	fe_mul(p->c[0], e, f);
	fe_mul(p->c[1], h, g);
	fe_mul(p->c[2], g, f);
	fe_mul(p->c[3], e, h);
}

static void ge_cswap(struct ge_ext* p, struct ge_ext* q, uint8_t b) {
	for(int i = 0; i < 4; i++)
		fe_cswap(p->c[i], q->c[i], b);
}

static void ge_pack(uint8_t r[32], const struct ge_ext* p) {
	gf tx, ty, zi;
	fe_inv(zi, p->c[2]);
	fe_mul(tx, p->c[0], zi);
	fe_mul(ty, p->c[1], zi);
	fe_pack(r, ty);
	r[31] ^= (uint8_t)(fe_parity(tx) << 7);
}

static void ge_scalarmult(struct ge_ext* p, const struct ge_ext* q,
						  const uint8_t s[32]) {
	struct ge_ext qwork;
	fe_copy(p->c[0], GF_ZERO);
	fe_copy(p->c[1], GF_ONE);
	fe_copy(p->c[2], GF_ONE);
	fe_copy(p->c[3], GF_ZERO);

	for(int i = 0; i < 4; i++)
		fe_copy(qwork.c[i], q->c[i]);

	for(int i = 255; i >= 0; i--) {
		uint8_t b = (uint8_t)((s[i / 8] >> (i & 7)) & 1u);
		ge_cswap(p, &qwork, b);
		ge_add(&qwork, p);
		ge_add(p, p);
		ge_cswap(p, &qwork, b);
	}
}

static void ge_scalarmult_base(struct ge_ext* p, const uint8_t s[32]) {
	struct ge_ext q;
	fe_copy(q.c[0], GF_BX);
	fe_copy(q.c[1], GF_BY);
	fe_copy(q.c[2], GF_ONE);
	fe_mul(q.c[3], GF_BX, GF_BY);
	ge_scalarmult(p, &q, s);
}

/* Decode compressed Ed25519 point strictly per RFC 8032 section 5.1.3. */
static bool ge_unpack(struct ge_ext* r, const uint8_t s[32]) {
	if(!encoded_y_is_canonical(s))
		return false;

	gf y, y2, u, v, v3, v7, x, chk, neg_u;
	fe_unpack_y(y, s);
	fe_sq(y2, y);
	fe_sub(u, y2, GF_ONE);      /* u = y^2 - 1 */
	fe_mul(v, y2, GF_D);
	fe_add(v, v, GF_ONE);       /* v = d*y^2 + 1 */

	fe_sq(v3, v);
	fe_mul(v3, v3, v);          /* v^3 */
	fe_sq(v7, v3);
	fe_mul(v7, v7, v);          /* v^7 */

	fe_mul(x, u, v7);
	fe_pow2523(x, x);           /* (u * v^7)^((p-5)/8) */
	fe_mul(x, x, u);
	fe_mul(x, x, v3);           /* candidate x = u * v^3 * (u*v^7)^((p-5)/8) */

	fe_sq(chk, x);
	fe_mul(chk, chk, v);        /* v * x^2 */
	if(!fe_eq(chk, u)) {
		fe_sub(neg_u, GF_ZERO, u);
		if(!fe_eq(chk, neg_u))
			return false;
		fe_mul(x, x, GF_SQRT_M1);
		fe_sq(chk, x);
		fe_mul(chk, chk, v);
		if(!fe_eq(chk, u))
			return false;
	}

	uint8_t sign = (uint8_t)(s[31] >> 7);
	if(fe_is_zero(x)) {
		if(sign != 0)
			return false; /* RFC 8032: x == 0 with sign bit 1 is invalid */
	} else if(fe_parity(x) != sign) {
		fe_sub(x, GF_ZERO, x);
	}

	fe_copy(r->c[0], x);
	fe_copy(r->c[1], y);
	fe_copy(r->c[2], GF_ONE);
	fe_mul(r->c[3], x, y);
	return true;
}

/* Reduce 64-byte little-endian integer x[64] modulo group order L into r[32].
 * Relies on ED25519_L[16..30] == 0 so only j in [i-32, i-12) contribute
 * non-zero products during high-byte reduction. */
static void sc_mod_l(uint8_t r[32], int64_t x[64]) {
	for(int i = 63; i >= 32; i--) {
		int64_t carry = 0;
		for(int j = i - 32; j < i - 12; j++) {
			x[j] += carry - 16 * x[i] * (int64_t)ED25519_L[j - (i - 32)];
			carry = floor_div_pow2(x[j] + 128, 8u);
			x[j] -= carry * 256;
		}
		x[i - 12] += carry;
		x[i] = 0;
	}

	int64_t carry = 0;
	int64_t q31 = floor_div_pow2(x[31], 4u);
	for(int j = 0; j < 32; j++) {
		x[j] += carry - q31 * (int64_t)ED25519_L[j];
		carry = floor_div_pow2(x[j], 8u);
		x[j] &= 255;
	}
	for(int j = 0; j < 32; j++)
		x[j] -= carry * (int64_t)ED25519_L[j];

	for(int i = 0; i < 32; i++) {
		if(i + 1 < 32)
			x[i + 1] += floor_div_pow2(x[i], 8u);
		r[i] = (uint8_t)(x[i] & 255);
	}
}

static void sc_reduce64(uint8_t r[32], const uint8_t in[64]) {
	int64_t x[64];
	for(int i = 0; i < 64; i++)
		x[i] = (int64_t)in[i];
	sc_mod_l(r, x);
	secure_zero(x, sizeof(x));
}

bool cw_ed25519_pubkey_is_zero(const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE]) {
	if(!pubkey)
		return true;
	uint8_t acc = 0;
	for(size_t i = 0; i < CW_ED25519_PUBKEY_SIZE; i++)
		acc |= pubkey[i];
	return acc == 0;
}

bool cw_ed25519_verify_prefixed(const uint8_t sig[CW_ED25519_SIG_SIZE],
								const uint8_t* prefix, size_t prefix_len,
								const uint8_t* msg, size_t msg_len,
								const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE]) {
	if(!sig || !pubkey || (!prefix && prefix_len > 0) || (!msg && msg_len > 0))
		return false;

	/* RFC 8032 section 5.1.7: S must be strictly less than L. */
	if(!scalar_is_canonical(sig + 32))
		return false;

	/* Reject all-zero sentinel pubkey explicitly before decoding. */
	if(cw_ed25519_pubkey_is_zero(pubkey))
		return false;

	struct ge_ext a_pt;
	if(!ge_unpack(&a_pt, pubkey))
		return false;

	/* Reject small-order (torsion) public keys: [8]A must not be the neutral
	 * identity element (0, 1). */
	{
		struct ge_ext t;
		for(int i = 0; i < 4; i++)
			fe_copy(t.c[i], a_pt.c[i]);
		ge_add(&t, &t);
		ge_add(&t, &t);
		ge_add(&t, &t);
		uint8_t t_enc[32];
		ge_pack(t_enc, &t);
		static const uint8_t neutral[32] = {1u};
		if(ct_memeq(t_enc, neutral, 32u))
			return false;
	}

	/* Negate A -> -A = (-X, Y, Z, -T) so we compute [S]B + [k](-A) == R. */
	fe_sub(a_pt.c[0], GF_ZERO, a_pt.c[0]);
	fe_sub(a_pt.c[3], GF_ZERO, a_pt.c[3]);

	/* k = SHA512(R || A || prefix || M) mod L. */
	struct cw_sha512_ctx sha;
	uint8_t h[CW_SHA512_DIGEST_SIZE];
	cw_sha512_init(&sha);
	cw_sha512_update(&sha, sig, 32u);
	cw_sha512_update(&sha, pubkey, 32u);
	if(prefix_len > 0)
		cw_sha512_update(&sha, prefix, prefix_len);
	if(msg_len > 0)
		cw_sha512_update(&sha, msg, msg_len);
	cw_sha512_final(&sha, h);

	uint8_t k[32];
	sc_reduce64(k, h);

	struct ge_ext p, q;
	ge_scalarmult_base(&p, sig + 32);
	ge_scalarmult(&q, &a_pt, k);
	ge_add(&p, &q);

	uint8_t r_check[32];
	ge_pack(r_check, &p);
	return ct_memeq(r_check, sig, 32u);
}

bool cw_ed25519_verify(const uint8_t sig[CW_ED25519_SIG_SIZE],
					   const uint8_t* msg, size_t msg_len,
					   const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE]) {
	return cw_ed25519_verify_prefixed(sig, NULL, 0u, msg, msg_len, pubkey);
}

bool cw_ed25519_public_from_seed(const uint8_t seed[CW_ED25519_SEED_SIZE],
								 uint8_t out_pubkey[CW_ED25519_PUBKEY_SIZE]) {
	if(!out_pubkey)
		return false;
	if(!seed) {
		memset(out_pubkey, 0, CW_ED25519_PUBKEY_SIZE);
		return false;
	}
	struct cw_sha512_ctx sha;
	uint8_t az[CW_SHA512_DIGEST_SIZE];
	cw_sha512_init(&sha);
	cw_sha512_update(&sha, seed, CW_ED25519_SEED_SIZE);
	cw_sha512_final(&sha, az);

	az[0] &= 248u;
	az[31] &= 127u;
	az[31] |= 64u;

	struct ge_ext a_pt;
	ge_scalarmult_base(&a_pt, az);
	ge_pack(out_pubkey, &a_pt);
	secure_zero(az, sizeof(az));
	return true;
}

bool cw_ed25519_sign_prefixed(const uint8_t seed[CW_ED25519_SEED_SIZE],
							  const uint8_t* prefix, size_t prefix_len,
							  const uint8_t* msg, size_t msg_len,
							  uint8_t out_sig[CW_ED25519_SIG_SIZE]) {
	if(!out_sig)
		return false;
	if(!seed || (!prefix && prefix_len > 0) || (!msg && msg_len > 0)) {
		memset(out_sig, 0, CW_ED25519_SIG_SIZE);
		return false;
	}
	struct cw_sha512_ctx sha;
	uint8_t az[CW_SHA512_DIGEST_SIZE];
	cw_sha512_init(&sha);
	cw_sha512_update(&sha, seed, CW_ED25519_SEED_SIZE);
	cw_sha512_final(&sha, az);

	az[0] &= 248u;
	az[31] &= 127u;
	az[31] |= 64u;

	uint8_t pubkey[32];
	struct ge_ext a_pt;
	ge_scalarmult_base(&a_pt, az);
	ge_pack(pubkey, &a_pt);

	/* r = SHA512(az[32..63] || prefix || M) mod L. */
	uint8_t r_hash[CW_SHA512_DIGEST_SIZE];
	cw_sha512_init(&sha);
	cw_sha512_update(&sha, az + 32, 32u);
	if(prefix_len > 0)
		cw_sha512_update(&sha, prefix, prefix_len);
	if(msg_len > 0)
		cw_sha512_update(&sha, msg, msg_len);
	cw_sha512_final(&sha, r_hash);

	uint8_t r_sc[32];
	sc_reduce64(r_sc, r_hash);

	struct ge_ext r_pt;
	ge_scalarmult_base(&r_pt, r_sc);
	ge_pack(out_sig, &r_pt);

	/* k = SHA512(R || A || prefix || M) mod L. */
	uint8_t k_hash[CW_SHA512_DIGEST_SIZE];
	cw_sha512_init(&sha);
	cw_sha512_update(&sha, out_sig, 32u);
	cw_sha512_update(&sha, pubkey, 32u);
	if(prefix_len > 0)
		cw_sha512_update(&sha, prefix, prefix_len);
	if(msg_len > 0)
		cw_sha512_update(&sha, msg, msg_len);
	cw_sha512_final(&sha, k_hash);

	uint8_t k_sc[32];
	sc_reduce64(k_sc, k_hash);

	/* S = (r + k * a) mod L. */
	int64_t x[64];
	for(int i = 0; i < 64; i++)
		x[i] = 0;
	for(int i = 0; i < 32; i++)
		x[i] = (int64_t)r_sc[i];
	for(int i = 0; i < 32; i++) {
		for(int j = 0; j < 32; j++)
			x[i + j] += (int64_t)k_sc[i] * (int64_t)az[j];
	}
	sc_mod_l(out_sig + 32, x);
	secure_zero(az, sizeof(az));
	secure_zero(r_hash, sizeof(r_hash));
	secure_zero(k_hash, sizeof(k_hash));
	secure_zero(r_sc, sizeof(r_sc));
	secure_zero(k_sc, sizeof(k_sc));
	secure_zero(x, sizeof(x));
	return true;
}

bool cw_ed25519_sign(const uint8_t seed[CW_ED25519_SEED_SIZE],
					 const uint8_t* msg, size_t msg_len,
					 uint8_t out_sig[CW_ED25519_SIG_SIZE]) {
	return cw_ed25519_sign_prefixed(seed, NULL, 0u, msg, msg_len, out_sig);
}

/* ---- Hex helpers -------------------------------------------------------- */

void cw_hex_encode(const uint8_t* bytes, size_t len, char* out_hex) {
	if(!out_hex || (!bytes && len > 0))
		return;
	static const char HEX[] = "0123456789abcdef";
	for(size_t i = 0; i < len; i++) {
		out_hex[2u * i] = HEX[(bytes[i] >> 4) & 0x0Fu];
		out_hex[2u * i + 1u] = HEX[bytes[i] & 0x0Fu];
	}
	out_hex[2u * len] = '\0';
}

static int hex_nibble(char c) {
	if(c >= '0' && c <= '9')
		return c - '0';
	if(c >= 'a' && c <= 'f')
		return 10 + (c - 'a');
	if(c >= 'A' && c <= 'F')
		return 10 + (c - 'A');
	return -1;
}

bool cw_hex_decode(const char* hex, uint8_t* out, size_t out_len) {
	if(out_len > SIZE_MAX / 2u)
		return false;
	if(!hex || (!out && out_len > 0)) {
		if(out && out_len > 0)
			memset(out, 0, out_len);
		return false;
	}
	for(size_t i = 0; i < out_len; i++) {
		int hi = hex_nibble(hex[2u * i]);
		if(hi < 0) {
			memset(out, 0, out_len);
			return false;
		}
		int lo = hex_nibble(hex[2u * i + 1u]);
		if(lo < 0) {
			memset(out, 0, out_len);
			return false;
		}
		out[i] = (uint8_t)((hi << 4) | lo);
	}
	if(hex[2u * out_len] != '\0') {
		if(out && out_len > 0)
			memset(out, 0, out_len);
		return false;
	}
	return true;
}
