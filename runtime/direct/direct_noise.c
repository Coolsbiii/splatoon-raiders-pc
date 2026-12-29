// Noise NKpsk0 for the direct helper. Each handshake message ends with a DH and a single payload at nonce 0.
#include "direct_noise.h"
#include "../third_party/monocypher/monocypher.h"
#include "../platform/steam_bridge_proto.h"

static void cipher(crypto_aead_ctx *ctx, const uint8_t key[32], uint64_t counter) {
    uint8_t nonce[12] = {0};
    sprb_w64(nonce + 4, counter);
    crypto_aead_init_ietf(ctx, key, nonce);
}

void noise_seal(uint8_t *out, const uint8_t key[32], uint64_t counter, const uint8_t *ad, size_t ad_len,
                const uint8_t *in, size_t n) {
    crypto_aead_ctx ctx;
    cipher(&ctx, key, counter);
    crypto_aead_write(&ctx, out, out + n, ad, ad_len, in, n);
    crypto_wipe(&ctx, sizeof ctx);
}

int noise_open(uint8_t *out, const uint8_t key[32], uint64_t counter, const uint8_t *ad, size_t ad_len,
               const uint8_t *in, size_t n) {
    crypto_aead_ctx ctx;
    cipher(&ctx, key, counter);
    int ok = !crypto_aead_read(&ctx, out, in + n, ad, ad_len, in, n);
    crypto_wipe(&ctx, sizeof ctx);
    return ok;
}

static void hash2(uint8_t out[64], const uint8_t *a, size_t m, const uint8_t *b, size_t n) {
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, 64);
    crypto_blake2b_update(&ctx, a, m);
    if (n) crypto_blake2b_update(&ctx, b, n);
    crypto_blake2b_final(&ctx, out);
    crypto_wipe(&ctx, sizeof ctx);
}

// Noise HMAC keys are always HASHLEN bytes.
static void hmac(uint8_t out[64], const uint8_t key[64], const uint8_t *p, size_t n) {
    uint8_t pad[128] = {0};
    memcpy(pad, key, 64);
    for (int i = 0; i < 128; i++) pad[i] ^= 0x36;
    hash2(out, pad, 128, p, n);
    for (int i = 0; i < 128; i++) pad[i] ^= 0x36 ^ 0x5c;
    hash2(out, pad, 128, out, 64);
    crypto_wipe(pad, sizeof pad);
}

// Extract and expand with empty info. Only MixKeyAndHash needs the third output.
static void hkdf(const uint8_t ck[64], const uint8_t *ikm, size_t n, uint8_t a[64], uint8_t b[64], uint8_t *c) {
    uint8_t prk[64], t[65] = {1};
    hmac(prk, ck, ikm, n);
    hmac(a, prk, t, 1);
    memcpy(t, a, 64);
    t[64] = 2;
    hmac(b, prk, t, 65);
    if (c) {
        memcpy(t, b, 64);
        t[64] = 3;
        hmac(c, prk, t, 65);
    }
    crypto_wipe(t, sizeof t);
    crypto_wipe(prk, sizeof prk);
}

static void mix_hash(DirectNoise *s, const uint8_t *p, size_t n) {
    hash2(s->h, s->h, 64, p, n);
}

void noise_start(DirectNoise *s, const uint8_t pub[32], const uint8_t psk[32], const uint8_t *prologue, size_t n) {
    static const uint8_t name[64] = "Noise_NKpsk0_25519_ChaChaPoly_BLAKE2b";
    uint8_t hash[64], key[64];
    memcpy(s->h, name, 64);
    memcpy(s->ck, name, 64);
    mix_hash(s, prologue, n);
    mix_hash(s, pub, 32);
    hkdf(s->ck, psk, 32, s->ck, hash, key);
    mix_hash(s, hash, 64);
    crypto_wipe(hash, sizeof hash);
    crypto_wipe(key, sizeof key);
}

static int message(DirectNoise *s, const uint8_t secret[32], const uint8_t peer[32], int writing,
                   uint8_t *out, const uint8_t *in, size_t n) {
    uint8_t dh[32], key[64];
    const uint8_t *wire = writing ? out : in;
    mix_hash(s, wire, 32);
    hkdf(s->ck, wire, 32, s->ck, key, NULL);   // the e token in a PSK pattern
    crypto_x25519(dh, secret, peer);
    int ok = crypto_verify32(dh, (const uint8_t[32]){0}) != 0;
    if (ok) {
        hkdf(s->ck, dh, 32, s->ck, key, NULL);
        if (writing) noise_seal(out + 32, key, 0, s->h, 64, in, n);
        else ok = noise_open(out, key, 0, s->h, 64, in + 32, n);
        if (ok) mix_hash(s, wire + 32, n + 16);
    }
    crypto_wipe(key, sizeof key);
    crypto_wipe(dh, sizeof dh);
    return ok;
}

int noise_write1(DirectNoise *s, const uint8_t pub[32], const uint8_t e[32], uint8_t *out, const uint8_t *in, size_t n) {
    memcpy(s->e, e, 32);
    crypto_x25519_public_key(out, e);
    return message(s, e, pub, 1, out, in, n);
}

int noise_read1(DirectNoise *s, const uint8_t secret[32], uint8_t *out, const uint8_t *in, size_t n) {
    memcpy(s->e, in, 32);
    return message(s, secret, s->e, 0, out, in, n);
}

static void split(DirectNoise *s, DirectKeys *keys, int initiator) {
    uint8_t a[64], b[64];
    hkdf(s->ck, NULL, 0, a, b, NULL);
    memcpy(keys->tx, initiator ? a : b, 32);
    memcpy(keys->rx, initiator ? b : a, 32);
    crypto_blake2b_keyed(a, 32, s->h, 64, (const uint8_t *)"SPRD1 code", 10);
    keys->code = sprb_r64(a) % 1000000;
    crypto_wipe(a, sizeof a);
    crypto_wipe(b, sizeof b);
}

int noise_write2(DirectNoise *s, DirectKeys *keys, const uint8_t e[32], uint8_t *out, const uint8_t *in, size_t n) {
    crypto_x25519_public_key(out, e);
    if (!message(s, e, s->e, 1, out, in, n)) return 0;
    split(s, keys, 0);
    return 1;
}

int noise_read2(DirectNoise *s, DirectKeys *keys, uint8_t *out, const uint8_t *in, size_t n) {
    if (!message(s, s->e, in, 0, out, in, n)) return 0;
    split(s, keys, 1);
    return 1;
}
