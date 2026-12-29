// Noise_NKpsk0_25519_ChaChaPoly_BLAKE2b vector from Cacophony (public domain, Unlicense).
// https://github.com/haskell-cryptography/cacophony/blob/8ee9d41e34a1a596cfa3ab12aa4069ff87dc1247/vectors/cacophony.txt
#include <assert.h>
#include <stdio.h>
#include "../runtime/direct/direct_noise.c"

static size_t hex(uint8_t *p, const char *s) {
    size_t n = strlen(s) / 2;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        assert(sscanf(s + 2 * i, "%2x", &v) == 1);
        p[i] = (uint8_t)v;
    }
    return n;
}

int main(void) {
    uint8_t pub[32], sec[32], ie[32], re[32], psk[32], prologue[16], hash[64];
    hex(pub, "31e0303fd6418d2f8c0e78b91f22e8caed0fbe48656dcf4767e4834f701b8f62");
    hex(sec, "4a3acbfdb163dec651dfa3194dece676d437029c62a408b4c5ea9114246e4893");
    hex(ie, "893e28b9dc6ca8d611ab664754b8ceb7bac5117349a4439a6b0569da977c464a");
    hex(re, "bbdb4cdbd309f1a1f2e1456967fe288cadd6f712d65dc7b7793d5e63da6b375b");
    hex(psk, "54686973206973206d7920417573747269616e20706572737065637469766521");
    size_t len = hex(prologue, "4a6f686e2047616c74");
    hex(hash, "a32c665fae82ea979751627b098c45e755574719a147af4bd6bb92a790dc6dc64b33f09424aa7d21"
        "ae70c46207b5d103c7150cdc6df02dc2aa470c76647da0e0");
    uint8_t plain[6][32], wire[6][80], out[80];
    size_t n[6];
    n[0] = hex(plain[0], "4c756477696720766f6e204d69736573");
    hex(wire[0], "ca35def5ae56cec33dc2036731ab14896bc4c75dbb07a61f879f8e3afa4c794432c362f61a0162a9"
        "3280a9e1c53edb8ce7487fd12a4d1731495a24051a5afca8");
    n[1] = hex(plain[1], "4d757272617920526f746862617264");
    hex(wire[1], "95ebc60d2b1fa672c1f46a8aa265ef51bfe38e7ccb39ec5be34069f1448088430e8d0924ed6525d4"
        "045188c3b225604c254ac2d8d33a8a3b0c7f5eb1975ba4");
    n[2] = hex(plain[2], "462e20412e20486179656b");
    hex(wire[2], "4781e2a7bef65e0ae3da3508cf44a8b7a92880077b8e73afaef494");
    n[3] = hex(plain[3], "4361726c204d656e676572");
    hex(wire[3], "f14b1feb6ff970fc3993f1c2383f33fa48138bfc5aa2ee89e40107");
    n[4] = hex(plain[4], "4a65616e2d426170746973746520536179");
    hex(wire[4], "4ab72fba875b34dbc38da46b09fe1ad4d72faeb3514180d39a57b6cf22d646fcfa");
    n[5] = hex(plain[5], "457567656e2042f6686d20766f6e2042617765726b");
    hex(wire[5], "1ca4c48531c304d8d1472124d5e082e29332d9527a743ac875b3bea0fb372f1d08168561b1");

    DirectNoise a, b;
    DirectKeys x, y;
    noise_start(&a, pub, psk, prologue, len);
    b = a;
    assert(noise_write1(&a, pub, ie, out, plain[0], n[0]) && !memcmp(out, wire[0], n[0] + 48));
    assert(noise_read1(&b, sec, out, wire[0], n[0]) && !memcmp(out, plain[0], n[0]));
    assert(noise_write2(&b, &y, re, out, plain[1], n[1]) && !memcmp(out, wire[1], n[1] + 48));
    assert(noise_read2(&a, &x, out, wire[1], n[1]) && !memcmp(out, plain[1], n[1]));
    assert(!memcmp(hash, a.h, 64) && !memcmp(hash, b.h, 64));
    assert(x.code == 204966 && y.code == x.code);
    for (int i = 5; i >= 2; i--) {
        uint64_t counter = (i - 2) / 2;
        noise_seal(out, i % 2 ? y.tx : x.tx, counter, NULL, 0, plain[i], n[i]);
        assert(!memcmp(out, wire[i], n[i] + 16));
        assert(noise_open(out, i % 2 ? x.rx : y.rx, counter, NULL, 0, wire[i], n[i]));
        assert(!memcmp(out, plain[i], n[i]));
    }
    uint8_t zero[32] = {0};
    noise_start(&a, zero, psk, prologue, len);
    assert(!noise_write1(&a, zero, ie, out, plain[0], n[0]));
    memset(wire[0], 0, 32);
    assert(!noise_read1(&b, sec, out, wire[0], n[0]));

    // The Python driver checks these digests independently, including both sides of block boundaries.
    uint8_t msg[257];
    for (int i = 0; i < 257; i++) msg[i] = (uint8_t)i;
    for (int i = 0; i <= 257; i++) {
        hmac(hash, msg, msg, i);
        for (int j = 0; j < 64; j++) printf("%02x", hash[j]);
        puts("");
    }
    return 0;
}
