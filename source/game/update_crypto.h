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

/* Compact C99 SHA-256 + SHA-512 + RFC 8032 Ed25519 cryptographic primitives
 * for signed manifest and .dol update verification.
 *
 * Pure engine-core: zero dynamic allocation, zero TLS qualifiers, zero socket
 * or platform dependencies, big-endian PowerPC (Wii Broadway) safe.
 *
 * Security notes:
 *  - cw_ed25519_verify* performs strict cofactorless verification
 *    ([S]B - [k]A == R) with canonical S < L, canonical y < p, and rejects
 *    all 8 small-order (torsion) public keys ([8]A == O); mixed-order keys
 *    follow RFC 8032 (safe because updater pubkeys are maintainer-pinned).
 *  - cw_ed25519_sign* is intended for offline release tooling and tests, not
 *    side-channel-hardened online signing, and is dead-stripped by LTO in
 *    shipping Wii builds that only call verify. */

#ifndef UPDATE_CRYPTO_H
#define UPDATE_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CW_SHA256_DIGEST_SIZE 32u
#define CW_SHA512_DIGEST_SIZE 64u
#define CW_ED25519_PUBKEY_SIZE 32u
#define CW_ED25519_SEED_SIZE 32u
#define CW_ED25519_SIG_SIZE 64u

struct cw_upd_sha256_ctx {
	uint32_t state[8];
	uint64_t total_bytes;
	uint8_t buf[64];
	size_t buf_len;
};

struct cw_sha512_ctx {
	uint64_t state[8];
	uint64_t total_lo;
	uint64_t total_hi;
	uint8_t buf[128];
	size_t buf_len;
};

/* Streaming & one-shot SHA-256 (FIPS 180-4).
 * Link symbols use cw_upd_sha256_* to avoid colliding with
 * tools/wii_stage_server/source/sha256.c in test targets that link both.
 * cw_sha256_update returns false if ctx is NULL or (data == NULL && len > 0).
 * cw_sha256 returns false and zeroes out if out is NULL or
 * (data == NULL && len > 0). */
void cw_upd_sha256_init(struct cw_upd_sha256_ctx* ctx);
bool cw_upd_sha256_update(struct cw_upd_sha256_ctx* ctx, const void* data,
						  size_t len);
void cw_upd_sha256_final(struct cw_upd_sha256_ctx* ctx,
						 uint8_t out[CW_SHA256_DIGEST_SIZE]);
bool cw_upd_sha256(const void* data, size_t len,
				   uint8_t out[CW_SHA256_DIGEST_SIZE]);

#define cw_sha256_ctx cw_upd_sha256_ctx
#define cw_sha256_init cw_upd_sha256_init
#define cw_sha256_update cw_upd_sha256_update
#define cw_sha256_final cw_upd_sha256_final
#define cw_sha256 cw_upd_sha256

/* Streaming & one-shot SHA-512 (FIPS 180-4, used by Ed25519). */
void cw_sha512_init(struct cw_sha512_ctx* ctx);
bool cw_sha512_update(struct cw_sha512_ctx* ctx, const void* data, size_t len);
void cw_sha512_final(struct cw_sha512_ctx* ctx,
					 uint8_t out[CW_SHA512_DIGEST_SIZE]);
bool cw_sha512(const void* data, size_t len,
			   uint8_t out[CW_SHA512_DIGEST_SIZE]);

/* Returns true if pubkey is NULL or all-zero (unprovisioned sentinel key). */
bool cw_ed25519_pubkey_is_zero(const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE]);

/* RFC 8032 Ed25519 signature verification.
 * Rejects non-canonical S >= L, all-zero pubkeys, invalid/non-canonical/
 * small-order public keys, and any mismatched signature. Returns true strictly
 * when valid.
 * cw_ed25519_verify_prefixed hashes (prefix || msg) without allocating a
 * combined buffer, enabling zero-copy domain separation on Wii. */
bool cw_ed25519_verify(const uint8_t sig[CW_ED25519_SIG_SIZE],
					   const uint8_t* msg, size_t msg_len,
					   const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE]);
bool cw_ed25519_verify_prefixed(const uint8_t sig[CW_ED25519_SIG_SIZE],
								const uint8_t* prefix, size_t prefix_len,
								const uint8_t* msg, size_t msg_len,
								const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE]);

/* RFC 8032 Ed25519 key derivation & signing (used by unit/integration tests
 * and release tooling; dead-stripped by LTO in game builds that only verify).
 * Return false and zero the output buffer on invalid NULL/non-zero-len args. */
bool cw_ed25519_public_from_seed(const uint8_t seed[CW_ED25519_SEED_SIZE],
								 uint8_t out_pubkey[CW_ED25519_PUBKEY_SIZE]);
bool cw_ed25519_sign(const uint8_t seed[CW_ED25519_SEED_SIZE],
					 const uint8_t* msg, size_t msg_len,
					 uint8_t out_sig[CW_ED25519_SIG_SIZE]);
bool cw_ed25519_sign_prefixed(const uint8_t seed[CW_ED25519_SEED_SIZE],
							  const uint8_t* prefix, size_t prefix_len,
							  const uint8_t* msg, size_t msg_len,
							  uint8_t out_sig[CW_ED25519_SIG_SIZE]);

/* Hex encoding/decoding helpers.
 * cw_hex_encode writes 2*len lowercase hex chars plus NUL (out_hex must hold
 * at least 2*len + 1 bytes); no-op on NULL out_hex or (NULL bytes, len > 0).
 * cw_hex_decode strictly parses exactly 2*out_len hex chars (case-insensitive),
 * rejects trailing chars or non-hex bytes, and zeroes out on any failure. */
void cw_hex_encode(const uint8_t* bytes, size_t len, char* out_hex);
bool cw_hex_decode(const char* hex, uint8_t* out, size_t out_len);

#endif
