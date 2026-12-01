#ifndef _UECC_H_
#define _UECC_H_
/*
 * The two micro-ecc calls src/crypto/anker_crypto.c makes, on PSA Crypto
 * (secp256r1). Same contract as micro-ecc: keys are big-endian, a public key
 * is X||Y (64 bytes, no 0x04), the secret is the X coordinate of d*Q, and the
 * return value is 1 on success and 0 on failure.
 */
#include <stdint.h>

/* NimBLE links TinyCrypt, which exports uECC_* with other signatures. */
#define uECC_compute_public_key btgw_uECC_compute_public_key
#define uECC_shared_secret btgw_uECC_shared_secret

int uECC_compute_public_key(const uint8_t *private_key, uint8_t *public_key);
int uECC_shared_secret(const uint8_t *public_key, const uint8_t *private_key, uint8_t *secret);

#endif
