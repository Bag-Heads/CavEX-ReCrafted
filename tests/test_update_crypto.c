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

/* Known-Answer Tests (KATs) and adversarial negative cases for
 * source/game/update_crypto.[hc]:
 *  - FIPS 180-4 SHA-256 (empty, 1-block, 2-block, 55/63/64/128B boundaries,
 *    chunked streaming, NULL/0-len & NULL/nonzero-len guards)
 *  - FIPS 180-4 SHA-512 (empty, 1-block, exact 111/112/127/128/257B padding
 *    boundaries, FIPS 112-byte 2-block vector, chunked streaming, NULL guards)
 *  - RFC 8032 section 7.1 Ed25519 Tests 1-3 + multi-block 70-byte & 1024-byte
 *    messages exercising >128-byte SHA-512 inside r and k
 *  - Domain-separated cw_ed25519_{sign,verify}_prefixed equivalence & isolation
 *  - Negative tests: all 8 small-order torsion pubkeys with crafted k%8==0
 *    messages (proving [8]A==O rejects them directly), non-canonical y >= p,
 *    x==0 with sign=1, non-canonical R, non-canonical S >= L, single-bit flips,
 *    NULL-seed/NULL-prefix rejection, hex error-zeroing & edge cases */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game/update_crypto.h"

static void expect_sha256(const void* data, size_t len, const char* exp_hex) {
	uint8_t digest[CW_SHA256_DIGEST_SIZE];
	char hex[CW_SHA256_DIGEST_SIZE * 2u + 1u];
	assert(cw_sha256(data, len, digest));
	cw_hex_encode(digest, sizeof(digest), hex);
	assert(strcmp(hex, exp_hex) == 0);

	/* Streaming equivalence with prime-sized chunks (1, 7, 13 bytes). */
	const size_t steps[] = {1u, 7u, 13u};
	for(size_t s = 0; s < sizeof(steps) / sizeof(steps[0]); s++) {
		struct cw_sha256_ctx ctx;
		cw_sha256_init(&ctx);
		const uint8_t* p = (const uint8_t*)data;
		size_t off = 0;
		while(off < len) {
			size_t n = (len - off < steps[s]) ? (len - off) : steps[s];
			assert(cw_sha256_update(&ctx, p + off, n));
			off += n;
		}
		uint8_t stream_digest[CW_SHA256_DIGEST_SIZE];
		cw_sha256_final(&ctx, stream_digest);
		assert(memcmp(digest, stream_digest, sizeof(digest)) == 0);
	}
}

static void expect_sha512(const void* data, size_t len, const char* exp_hex) {
	uint8_t digest[CW_SHA512_DIGEST_SIZE];
	char hex[CW_SHA512_DIGEST_SIZE * 2u + 1u];
	assert(cw_sha512(data, len, digest));
	cw_hex_encode(digest, sizeof(digest), hex);
	assert(strcmp(hex, exp_hex) == 0);

	/* Streaming equivalence with 1-byte, 7-byte, and 63-byte chunks. */
	const size_t steps[] = {1u, 7u, 63u};
	for(size_t s = 0; s < sizeof(steps) / sizeof(steps[0]); s++) {
		struct cw_sha512_ctx ctx;
		cw_sha512_init(&ctx);
		const uint8_t* p = (const uint8_t*)data;
		size_t off = 0;
		while(off < len) {
			size_t n = (len - off < steps[s]) ? (len - off) : steps[s];
			assert(cw_sha512_update(&ctx, p + off, n));
			off += n;
		}
		uint8_t stream_digest[CW_SHA512_DIGEST_SIZE];
		cw_sha512_final(&ctx, stream_digest);
		assert(memcmp(digest, stream_digest, sizeof(digest)) == 0);
	}
}

static void test_sha256_kats(void) {
	static const char empty_hex[] =
		"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
	expect_sha256("", 0u, empty_hex);
	expect_sha256(NULL, 0u, empty_hex);
	expect_sha256("abc", 3u,
		"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	/* FIPS 180-4 2-block 56-byte vector. */
	static const char msg56[] =
		"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
	expect_sha256(msg56, sizeof(msg56) - 1u,
		"248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

	/* Exact 55 / 63 / 64 / 128-byte padding and block boundaries. */
	uint8_t buf[128];
	memset(buf, 'A', sizeof(buf));
	expect_sha256(buf, 55u,
		"8963cc0afd622cc7574ac2011f93a3059b3d65548a77542a1559e3d202e6ab00");
	expect_sha256(buf, 63u,
		"1b58d00f5b1fbd2a1884d666a2be33c2fa7463dff32cd60ef200c0f750a6b70f");
	expect_sha256(buf, 64u,
		"d53eda7a637c99cc7fb566d96e9fa109bf15c478410a3f5eb4d4c4e26cd081f6");
	expect_sha256(buf, 128u,
		"b6ac3cc10386331c765f04f041c147d0f278f2aed8eaa021e2d0057fc6f6ff9e");

	/* Invalid (NULL, nonzero_len) must fail and zero out. */
	uint8_t out[CW_SHA256_DIGEST_SIZE];
	memset(out, 0xA5, sizeof(out));
	assert(!cw_sha256(NULL, 5u, out));
	for(size_t i = 0; i < sizeof(out); i++)
		assert(out[i] == 0);
	assert(!cw_sha256("abc", 3u, NULL));

	struct cw_sha256_ctx ctx;
	cw_sha256_init(&ctx);
	assert(!cw_sha256_update(NULL, "a", 1u));
	assert(!cw_sha256_update(&ctx, NULL, 1u));
	assert(cw_sha256_update(&ctx, NULL, 0u));
}

static void test_sha512_kats(void) {
	static const char empty_hex[] =
		"cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
		"47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e";
	expect_sha512("", 0u, empty_hex);
	expect_sha512(NULL, 0u, empty_hex);
	expect_sha512("abc", 3u,
		"ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
		"2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
	/* FIPS 180-4 112-byte 2-block test vector. */
	static const char msg112[] =
		"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
		"ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
	expect_sha512(msg112, sizeof(msg112) - 1u,
		"8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
		"501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");

	/* Exact 111 / 112 / 127 / 128 / 257-byte padding & multi-block boundaries. */
	uint8_t buf[257];
	memset(buf, 'A', sizeof(buf));
	expect_sha512(buf, 111u,
		"ec9c8ac688af410e33264ba659dbc7bb652971831680ea2062576d394d298f58"
		"b3ccd9a1f39a3b40bc6c73609c976f71524efcd45abbf1a98b3f15dccf0b0b9f");
	expect_sha512(buf, 112u,
		"1a008b0480a4eb64d292db671d4f43f46fc57e077b72ad3ec0a3b0b63b320357"
		"a11418ea916038e9b659ccf39ae574ef8a8f683f1eff954788591c13022fcd81");
	expect_sha512(buf, 127u,
		"a9b159065acda6e2eee883409f5dc796afae042237ace277514f72152a480465"
		"ed44877cc5f8267434ce9187fcdfe8f8a4f69314a60815513a6b6c63287f5e29");
	expect_sha512(buf, 128u,
		"6486a74d95f54812a76071f6c6344ab6d34df3da685ec70dc78d9c5804b4ee3c"
		"449d9e68a6b52491f8275b838c2cd9102c3c223a620bbee2671edbff2611594e");
	expect_sha512(buf, 257u,
		"f73a3e7c67d6f3fe9e60e4d20964f79d1ff2760d3b07f1b11c8ae4d37a43641c"
		"a9cc349295ec9dfc88aeeff9f300b61faff494ab65fb8fd1a316e4a1a8c33eb7");

	/* Invalid (NULL, nonzero_len) must fail and zero out. */
	uint8_t out[CW_SHA512_DIGEST_SIZE];
	memset(out, 0xA5, sizeof(out));
	assert(!cw_sha512(NULL, 5u, out));
	for(size_t i = 0; i < sizeof(out); i++)
		assert(out[i] == 0);
	assert(!cw_sha512("abc", 3u, NULL));

	struct cw_sha512_ctx ctx;
	cw_sha512_init(&ctx);
	assert(!cw_sha512_update(NULL, "a", 1u));
	assert(!cw_sha512_update(&ctx, NULL, 1u));
	assert(cw_sha512_update(&ctx, NULL, 0u));
}

static void check_ed25519_kat(const char* seed_hex, const char* exp_pk_hex,
							  const uint8_t* msg, size_t msg_len,
							  const char* exp_sig_hex) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t exp_pk[CW_ED25519_PUBKEY_SIZE];
	uint8_t exp_sig[CW_ED25519_SIG_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	uint8_t sig[CW_ED25519_SIG_SIZE];

	assert(cw_hex_decode(seed_hex, seed, sizeof(seed)));
	assert(cw_hex_decode(exp_pk_hex, exp_pk, sizeof(exp_pk)));
	assert(cw_hex_decode(exp_sig_hex, exp_sig, sizeof(exp_sig)));

	assert(cw_ed25519_public_from_seed(seed, pk));
	assert(memcmp(pk, exp_pk, sizeof(pk)) == 0);
	assert(!cw_ed25519_pubkey_is_zero(pk));

	assert(cw_ed25519_sign(seed, msg, msg_len, sig));
	assert(memcmp(sig, exp_sig, sizeof(sig)) == 0);
	assert(cw_ed25519_verify(sig, msg, msg_len, pk));

	/* Flipping 1 bit in signature or pubkey must fail verification. */
	uint8_t bad_sig[CW_ED25519_SIG_SIZE];
	memcpy(bad_sig, sig, sizeof(sig));
	bad_sig[0] ^= 0x01u;
	assert(!cw_ed25519_verify(bad_sig, msg, msg_len, pk));

	memcpy(bad_sig, sig, sizeof(sig));
	bad_sig[63] ^= 0x01u;
	assert(!cw_ed25519_verify(bad_sig, msg, msg_len, pk));

	if(msg_len > 0) {
		uint8_t bad_msg[1024];
		assert(msg_len <= sizeof(bad_msg));
		memcpy(bad_msg, msg, msg_len);
		bad_msg[msg_len - 1u] ^= 0x80u;
		assert(!cw_ed25519_verify(sig, bad_msg, msg_len, pk));
	}
}

static void test_ed25519_kats(void) {
	/* RFC 8032 section 7.1 Test 1: empty message (both "" and NULL/0). */
	check_ed25519_kat(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
		(const uint8_t*)"", 0u,
		"e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
		"5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
	check_ed25519_kat(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
		NULL, 0u,
		"e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
		"5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");

	/* RFC 8032 section 7.1 Test 2: 1-byte message 0x72. */
	static const uint8_t msg1[1] = {0x72u};
	check_ed25519_kat(
		"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
		"3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
		msg1, sizeof(msg1),
		"92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
		"085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");

	/* RFC 8032 section 7.1 Test 3: 2-byte message 0xaf 0x82. */
	static const uint8_t msg2[2] = {0xafu, 0x82u};
	check_ed25519_kat(
		"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
		"fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
		msg2, sizeof(msg2),
		"6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
		"18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a");

	/* Multi-block SHA-512 inside Ed25519: 70-byte msg (R||A||M = 134 bytes). */
	uint8_t msg70[70];
	for(size_t i = 0; i < sizeof(msg70); i++)
		msg70[i] = (uint8_t)i;
	check_ed25519_kat(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
		msg70, sizeof(msg70),
		"c59d84b2393e9125cf29b080f8b264e69167fad9d31b17a8e76eb4b403298798"
		"1a290b11fa8219047426613a5873337433b629aa46972fa85ef8567ccbf89101");

	/* Multi-block SHA-512 inside Ed25519: 1024-byte msg (9 SHA-512 blocks). */
	uint8_t msg1024[1024];
	for(size_t i = 0; i < sizeof(msg1024); i++)
		msg1024[i] = (uint8_t)(i & 0xffu);
	check_ed25519_kat(
		"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
		"fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
		msg1024, sizeof(msg1024),
		"132a314be95bea331ee5714c5f43d73339c40735c70c7d42dc9a7126ea875ea2"
		"5b6d2d658cb00d1282233ddad396b57dd52271e4696f57e26fe40a5f25bdc20e");
}

static void test_ed25519_prefixed_domain_separation(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	assert(cw_hex_decode(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		seed, sizeof(seed)));
	assert(cw_ed25519_public_from_seed(seed, pk));

	static const uint8_t dom1[] = "cavex-upd-v1"; /* 13 bytes incl. NUL */
	static const uint8_t dom2[] = "cavex-upd-v2";
	static const uint8_t payload[] = "{\"schema_version\":1,\"release_seq\":7}";
	const size_t payload_len = sizeof(payload) - 1u;

	uint8_t sig_pref[CW_ED25519_SIG_SIZE];
	assert(cw_ed25519_sign_prefixed(seed, dom1, sizeof(dom1), payload,
									payload_len, sig_pref));

	/* Must match signing the concatenated buffer byte-for-byte. */
	uint8_t concat[sizeof(dom1) + sizeof(payload)];
	memcpy(concat, dom1, sizeof(dom1));
	memcpy(concat + sizeof(dom1), payload, payload_len);
	uint8_t sig_concat[CW_ED25519_SIG_SIZE];
	assert(cw_ed25519_sign(seed, concat, sizeof(dom1) + payload_len,
						   sig_concat));
	assert(memcmp(sig_pref, sig_concat, sizeof(sig_pref)) == 0);

	/* Prefixed verify succeeds with matching domain, fails with wrong/no domain. */
	assert(cw_ed25519_verify_prefixed(sig_pref, dom1, sizeof(dom1), payload,
									  payload_len, pk));
	assert(!cw_ed25519_verify_prefixed(sig_pref, dom2, sizeof(dom2), payload,
									   payload_len, pk));
	assert(!cw_ed25519_verify(sig_pref, payload, payload_len, pk));
	assert(!cw_ed25519_verify_prefixed(sig_pref, NULL, 1u, payload, payload_len,
									   pk));

	/* (NULL, 0) prefix and (NULL, 0) msg work symmetrically with sign/verify. */
	uint8_t sig_empty[CW_ED25519_SIG_SIZE];
	assert(cw_ed25519_sign_prefixed(seed, NULL, 0u, NULL, 0u, sig_empty));
	assert(cw_ed25519_verify_prefixed(sig_empty, NULL, 0u, NULL, 0u, pk));

	/* NULL seed / NULL prefix with len>0 / NULL msg with len>0 must fail & zero. */
	memset(sig_empty, 0xA5, sizeof(sig_empty));
	assert(!cw_ed25519_sign_prefixed(NULL, dom1, sizeof(dom1), payload,
									 payload_len, sig_empty));
	for(size_t i = 0; i < sizeof(sig_empty); i++)
		assert(sig_empty[i] == 0);

	memset(sig_empty, 0xA5, sizeof(sig_empty));
	assert(!cw_ed25519_sign_prefixed(seed, NULL, 1u, payload, payload_len,
									 sig_empty));
	for(size_t i = 0; i < sizeof(sig_empty); i++)
		assert(sig_empty[i] == 0);

	memset(sig_empty, 0xA5, sizeof(sig_empty));
	assert(!cw_ed25519_sign_prefixed(seed, dom1, sizeof(dom1), NULL, 1u,
									 sig_empty));
	for(size_t i = 0; i < sizeof(sig_empty); i++)
		assert(sig_empty[i] == 0);

	uint8_t bad_pk[CW_ED25519_PUBKEY_SIZE];
	memset(bad_pk, 0xA5, sizeof(bad_pk));
	assert(!cw_ed25519_public_from_seed(NULL, bad_pk));
	for(size_t i = 0; i < sizeof(bad_pk); i++)
		assert(bad_pk[i] == 0);
	assert(!cw_ed25519_public_from_seed(seed, NULL));
}

static void test_ed25519_negatives(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	uint8_t sig[CW_ED25519_SIG_SIZE];
	assert(cw_hex_decode(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		seed, sizeof(seed)));
	assert(cw_ed25519_public_from_seed(seed, pk));
	static const uint8_t msg[] = "cavex";
	assert(cw_ed25519_sign(seed, msg, 5u, sig));

	/* All-zero pubkey helper and rejection. */
	uint8_t zero_pk[CW_ED25519_PUBKEY_SIZE];
	memset(zero_pk, 0, sizeof(zero_pk));
	assert(cw_ed25519_pubkey_is_zero(zero_pk));
	assert(cw_ed25519_pubkey_is_zero(NULL));
	assert(!cw_ed25519_verify(sig, msg, 5u, zero_pk));
	assert(!cw_ed25519_verify(NULL, msg, 5u, pk));
	assert(!cw_ed25519_verify(sig, NULL, 5u, pk));
	assert(!cw_ed25519_verify(sig, msg, 5u, NULL));

	/* Non-canonical S == L and S > L must be rejected (RFC 8032 section 5.1.7). */
	static const uint8_t ed_l[32] = {
		0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
		0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
	};
	uint8_t bad_sig[CW_ED25519_SIG_SIZE];
	memcpy(bad_sig, sig, sizeof(sig));
	memcpy(bad_sig + 32, ed_l, 32u);
	assert(!cw_ed25519_verify(bad_sig, msg, 5u, pk));

	/* Adding L to valid S produces a malleable non-canonical S >= L -> reject. */
	uint16_t carry = 0;
	for(size_t i = 0; i < 32u; i++) {
		uint16_t sum = (uint16_t)sig[32u + i] + (uint16_t)ed_l[i] + carry;
		bad_sig[32u + i] = (uint8_t)(sum & 0xffu);
		carry = (uint16_t)(sum >> 8);
	}
	assert(!cw_ed25519_verify(bad_sig, msg, 5u, pk));

	/* Non-canonical R in signature (y = p and x == 0 with sign = 1). */
	memcpy(bad_sig, sig, sizeof(sig));
	assert(cw_hex_decode(
		"edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
		bad_sig, 32u));
	assert(!cw_ed25519_verify(bad_sig, msg, 5u, pk));
	assert(cw_hex_decode(
		"0100000000000000000000000000000000000000000000000000000000000080",
		bad_sig, 32u));
	assert(!cw_ed25519_verify(bad_sig, msg, 5u, pk));

	/* All 8 small-order (torsion) public keys on Ed25519.
	 * Each msg_byte was chosen so k = SHA512(R=(0,1) || A || msg_byte) mod L
	 * satisfies k % 8 == 0; thus [0]B + [k](-A) == (0,1) == R holds
	 * mathematically, proving ONLY the [8]A == O / zero-key check rejects it. */
	static const struct {
		const char* pk_hex;
		uint8_t msg_byte;
	} torsion_cases[8] = {
		{"0100000000000000000000000000000000000000000000000000000000000000", 6u},  /* ord 1 */
		{"ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", 1u},  /* ord 2 */
		{"0000000000000000000000000000000000000000000000000000000000000000", 4u},  /* ord 4 (all-zero) */
		{"0000000000000000000000000000000000000000000000000000000000000080", 7u},  /* ord 4 */
		{"c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a", 13u}, /* ord 8 */
		{"c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac03fa", 0u},  /* ord 8 */
		{"26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05", 8u},  /* ord 8 */
		{"26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc85", 2u},  /* ord 8 */
	};
	uint8_t forged_sig[CW_ED25519_SIG_SIZE];
	memset(forged_sig, 0, sizeof(forged_sig));
	forged_sig[0] = 0x01u; /* R = identity (0, 1), S = 0 */
	for(size_t i = 0; i < 8u; i++) {
		uint8_t tpk[CW_ED25519_PUBKEY_SIZE];
		assert(cw_hex_decode(torsion_cases[i].pk_hex, tpk, sizeof(tpk)));
		uint8_t m = torsion_cases[i].msg_byte;
		assert(!cw_ed25519_verify(forged_sig, &m, 1u, tpk));
	}

	/* Non-canonical encoded pubkey coordinates: y = p, y = p + 1,
	 * y = 2^255 - 1, and x == 0 with sign = 1 at both y = 1 and y = -1. */
	static const char* const noncanon_pks[] = {
		"edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", /* y = p */
		"eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", /* y = p + 1 */
		"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", /* y = 2^255 - 1 */
		"0100000000000000000000000000000000000000000000000000000000000080", /* (0, 1) sign=1 */
		"ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", /* (0,-1) sign=1 */
	};
	for(size_t i = 0; i < sizeof(noncanon_pks) / sizeof(noncanon_pks[0]); i++) {
		uint8_t npk[CW_ED25519_PUBKEY_SIZE];
		assert(cw_hex_decode(noncanon_pks[i], npk, sizeof(npk)));
		assert(!cw_ed25519_verify(forged_sig, msg, 5u, npk));
	}
}

static void test_hex_helpers(void) {
	uint8_t out[4];
	char encoded[9];
	assert(cw_hex_decode("01aBfe90", out, 4u));
	assert(out[0] == 0x01u && out[1] == 0xabu && out[2] == 0xfeu
		   && out[3] == 0x90u);
	cw_hex_encode(out, 4u, encoded);
	assert(strcmp(encoded, "01abfe90") == 0);

	/* len == 0 encode writes empty NUL-terminated string; NULL guards safe. */
	encoded[0] = 'X';
	cw_hex_encode(NULL, 0u, encoded);
	assert(encoded[0] == '\0');
	cw_hex_encode(out, 4u, NULL);
	cw_hex_encode(NULL, 4u, encoded);

	/* Trailing garbage, short input, odd length, non-hex must fail & zero out. */
	static const char* const bad_hex[] = {
		"01abfe900", "01abfe90 ", "01abfe9", "01abfe9g", "zz001122",
	};
	for(size_t i = 0; i < sizeof(bad_hex) / sizeof(bad_hex[0]); i++) {
		memset(out, 0xCC, sizeof(out));
		assert(!cw_hex_decode(bad_hex[i], out, 4u));
		for(size_t j = 0; j < sizeof(out); j++)
			assert(out[j] == 0);
	}
	memset(out, 0xCC, sizeof(out));
	assert(!cw_hex_decode(NULL, out, 4u));
	for(size_t j = 0; j < sizeof(out); j++)
		assert(out[j] == 0);
	assert(!cw_hex_decode("01abfe90", NULL, 4u));
	assert(cw_hex_decode("", NULL, 0u));
}

int main(void) {
	test_sha256_kats();
	test_sha512_kats();
	test_ed25519_kats();
	test_ed25519_prefixed_domain_separation();
	test_ed25519_negatives();
	test_hex_helpers();
	printf("test_update_crypto: PASS\n");
	return 0;
}
