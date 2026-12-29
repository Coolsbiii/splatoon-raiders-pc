// Noise_NKpsk0_25519_ChaChaPoly_BLAKE2b. Caller supplies fresh private ephemerals and wipes handshake state.
// The lengths below count plaintext bytes. Handshake records add 48 bytes and transport adds 16.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t ck[64], h[64], e[32];    // initiator keeps its private e, responder keeps the public one
} DirectNoise;

typedef struct {
    uint8_t tx[32], rx[32];
    uint32_t code;
} DirectKeys;

void noise_start(DirectNoise *s, const uint8_t pub[32], const uint8_t psk[32], const uint8_t *prologue, size_t n);
int noise_write1(DirectNoise *s, const uint8_t pub[32], const uint8_t e[32], uint8_t *out, const uint8_t *in, size_t n);
int noise_read1(DirectNoise *s, const uint8_t secret[32], uint8_t *out, const uint8_t *in, size_t n);
int noise_write2(DirectNoise *s, DirectKeys *keys, const uint8_t e[32], uint8_t *out, const uint8_t *in, size_t n);
int noise_read2(DirectNoise *s, DirectKeys *keys, uint8_t *out, const uint8_t *in, size_t n);

void noise_seal(uint8_t *out, const uint8_t key[32], uint64_t counter, const uint8_t *ad, size_t ad_len,
                const uint8_t *in, size_t n);
int noise_open(uint8_t *out, const uint8_t key[32], uint64_t counter, const uint8_t *ad, size_t ad_len,
               const uint8_t *in, size_t n);
