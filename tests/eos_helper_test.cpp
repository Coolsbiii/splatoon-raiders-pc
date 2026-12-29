// Offline unit tests for tools/eos_bridge/spr_eos_bridge.cpp primitives (SHA-256, HMAC-SHA256, PBKDF2-HMAC-SHA256,
// load_config, SlotMap, PeerReasm, PipeQueues) without Epic's EOS SDK.
#define SPR_EOS_UNIT_TEST 1
#include "../tools/eos_bridge/spr_eos_bridge.cpp"

#include <cstdio>
#include <filesystem>

namespace {

#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "eos_helper_test failed at line %d: %s\n", __LINE__, #expr); \
        std::exit(1); \
    } \
} while (0)

std::string sha_hex(const void *p, size_t n) {
    auto d = sha256_bytes(p, n);
    return hex_lower(d.data(), d.size());
}

std::string hmac_hex(const void *k, size_t kl, const void *m, size_t ml) {
    auto d = hmac_sha256_raw(k, kl, m, ml);
    return hex_lower(d.data(), d.size());
}

std::string pbkdf2_hex(const std::string &pass, const char *salt, uint32_t iters) {
    auto d = pbkdf2_sha256_32(pass, salt, iters);
    return hex_lower(d.data(), d.size());
}

void test_crypto_vectors() {
    // FIPS 180-4 SHA-256 vectors.
    CHECK(sha_hex("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha_hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const char *two_blk = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
                          "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    CHECK(sha_hex(two_blk, std::strlen(two_blk)) ==
          "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");

    // RFC 4231 HMAC-SHA256 test cases 1, 2, 3, and 6 (key > 64 bytes).
    std::vector<uint8_t> k1(20, 0x0bu);
    CHECK(hmac_hex(k1.data(), k1.size(), "Hi There", 8) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    CHECK(hmac_hex("Jefe", 4, "what do ya want for nothing?", 28) ==
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    std::vector<uint8_t> k3(20, 0xaa), d3(50, 0xdd);
    CHECK(hmac_hex(k3.data(), k3.size(), d3.data(), d3.size()) ==
          "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    std::vector<uint8_t> k6(131, 0xaa);
    const char *m6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    CHECK(hmac_hex(k6.data(), k6.size(), m6, std::strlen(m6)) ==
          "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");

    // RFC 7914 / PBKDF2-HMAC-SHA256 vectors (including password > 64 bytes).
    CHECK(pbkdf2_hex("password", "salt", 1) ==
          "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
    CHECK(pbkdf2_hex("password", "salt", 2) ==
          "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
    CHECK(pbkdf2_hex("password", "salt", 4096) ==
          "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
    std::string long_pw = "passwordPASSWORDpassword";
    long_pw = long_pw + long_pw + long_pw;
    CHECK(pbkdf2_hex(long_pw, "saltSALTsaltSALTsaltSALTsaltSALTsalt", 4096) ==
          "54f1e83aac97884547137ccb9fd85c512913cc2ab466a16572d9b23ca6c99f5b");

    // Constant-time equality and room-code generator.
    CHECK(const_time_eq("abcdef", "abcdef"));
    CHECK(!const_time_eq("abcdef", "abcdeg"));
    CHECK(!const_time_eq("abcdef", "abcde"));

    char code[SPRB_CODE_LEN + 1]{};
    CHECK(generate_room_code(code));
    CHECK(std::strlen(code) == SPRB_CODE_LEN);
    for (int i = 0; i < SPRB_CODE_LEN; ++i) CHECK(sprb_code_char_ok(code[i]));
}

void write_file(const std::filesystem::path &p, const std::string &bytes) {
    FILE *f = std::fopen(p.string().c_str(), "wb");
    CHECK(f != nullptr);
    if (!bytes.empty()) CHECK(std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size());
    CHECK(std::fclose(f) == 0);
}

void test_load_config(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    fs::path prev = fs::current_path();
    fs::create_directories(dir);
    fs::current_path(dir);
    fs::path ini = dir / "eos_config.ini";

    // Missing file fails.
    fs::remove(ini);
    EosConfig cfg;
    CHECK(!load_config(cfg));

    // Valid config with UTF-8 BOM, section header, comments, quotes, and 64-hex encryption key.
    std::string good_key(64, 'a');
    std::string good = "\xef\xbb\xbf"
                       "[eos]\r\n"
                       "# comment\r\n"
                       "; another comment\r\n"
                       "product_id = \"prod-001\"\r\n"
                       "sandbox_id = sand-001\r\n"
                       "deployment_id = dep-001\r\n"
                       "client_id = cid-001\r\n"
                       "client_secret = csec-001\r\n"
                       "product_name = SPR Test\r\n"
                       "product_version = 1.0\r\n"
                       "encryption_key = " + good_key + "\r\n";
    write_file(ini, good);
    cfg = EosConfig{};
    CHECK(load_config(cfg));
    CHECK(cfg.product_id == "prod-001");
    CHECK(cfg.sandbox_id == "sand-001");
    CHECK(cfg.deployment_id == "dep-001");
    CHECK(cfg.client_id == "cid-001");
    CHECK(cfg.client_secret == "csec-001");
    CHECK(cfg.product_name == "SPR Test");
    CHECK(cfg.product_version == "1.0");
    CHECK(cfg.encryption_key == good_key);

    // Reject placeholder, unknown key, duplicate key, bad encryption key, NUL byte, oversized file.
    const std::string base = "product_id = p\nsandbox_id = s\ndeployment_id = d\nclient_id = c\nclient_secret = k\n";
    write_file(ini, "product_id = <YOUR_ID>\nsandbox_id = s\ndeployment_id = d\nclient_id = c\nclient_secret = k\n");
    CHECK(!load_config(cfg));
    write_file(ini, "product_id = YOUR_PRODUCT\nsandbox_id = s\ndeployment_id = d\nclient_id = c\nclient_secret = k\n");
    CHECK(!load_config(cfg));
    write_file(ini, base + "unknown_key = 1\n");
    CHECK(!load_config(cfg));
    write_file(ini, base + "product_id = dup\n");
    CHECK(!load_config(cfg));
    write_file(ini, base + "encryption_key = nothex\n");
    CHECK(!load_config(cfg));
    write_file(ini, base + std::string(1, '\0'));
    CHECK(!load_config(cfg));
    write_file(ini, base + std::string(kMaxConfigBytes + 16, ' '));
    CHECK(!load_config(cfg));

    fs::remove(ini);
    fs::current_path(prev);
}

void test_slot_map() {
    SlotMap m{};
    m.epoch = 7;
    m.slots[0] = 0x1111222233334444ull;
    m.slots[1] = 0x5555666677778888ull;
    m.slots[2] = 0;
    m.slots[3] = 0x9999aaaabbbbccccull;
    std::string enc = m.encode();
    SlotMap dec{};
    CHECK(SlotMap::decode(enc.c_str(), dec));
    CHECK(dec.epoch == m.epoch);
    CHECK(std::memcmp(dec.slots, m.slots, sizeof m.slots) == 0);
    CHECK(dec.valid(m.slots[1], m.slots[0]));
    CHECK(!dec.valid(0xdeadbeefull, m.slots[0]));

    // Incompatible slot shift rejected, departure/arrival accepted.
    SlotMap next = m;
    next.epoch = 8;
    next.slots[1] = 0;
    next.slots[2] = 0x1234ull;
    CHECK(next.slots_compatible(m));
    next.slots[2] = m.slots[3];
    next.slots[3] = 0;
    CHECK(!next.slots_compatible(m));

    // Malformed strings: wrong version, epoch 0, duplicate slot, truncated.
    SlotMap bad{};
    CHECK(!SlotMap::decode(nullptr, bad));
    CHECK(!SlotMap::decode("1|00000001|0000000000000001|0000000000000000|0000000000000000|0000000000000000", bad));
    CHECK(!SlotMap::decode("2|00000000|0000000000000001|0000000000000000|0000000000000000|0000000000000000", bad));
    CHECK(!SlotMap::decode("2|00000001|0000000000000001|0000000000000001|0000000000000000|0000000000000000", bad));
    CHECK(!SlotMap::decode("2|00000001|0000000000000001", bad));
}

std::vector<uint8_t> make_frag(uint32_t epoch, uint32_t seq, uint16_t total, uint8_t idx, uint8_t cnt,
                               const uint8_t *payload, size_t plen) {
    std::vector<uint8_t> pkt(kFragHeader + plen);
    sprb_w32(pkt.data(), kFragMagic);
    sprb_w32(pkt.data() + 4, epoch);
    sprb_w32(pkt.data() + 8, seq);
    sprb_w16(pkt.data() + 12, total);
    pkt[14] = idx;
    pkt[15] = cnt;
    if (plen) std::memcpy(pkt.data() + kFragHeader, payload, plen);
    return pkt;
}

void test_reassembler() {
    PeerReasm r;
    auto t0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> out;

    // Single-fragment message.
    const uint8_t small[5] = {1, 2, 3, 4, 5};
    auto p1 = make_frag(1, 10, 5, 0, 1, small, 5);
    CHECK(r.accept(1, p1.data(), p1.size(), t0, out));
    CHECK(out.size() == 5 && std::memcmp(out.data(), small, 5) == 0);

    // Max-size 4,108-byte message across 5 fragments delivered out of order.
    std::vector<uint8_t> big(SPRB_DATA_MAX);
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xffu);
    const uint8_t order[5] = {4, 1, 3, 0, 2};
    for (int k = 0; k < 5; ++k) {
        uint8_t idx = order[k];
        size_t off = size_t(idx) * kFragPayloadMax;
        size_t chunk = std::min(kFragPayloadMax, big.size() - off);
        auto pkt = make_frag(2, 20, static_cast<uint16_t>(big.size()), idx, 5, big.data() + off, chunk);
        bool done = r.accept(2, pkt.data(), pkt.size(), t0, out);
        if (k < 4) {
            CHECK(!done);
            // Duplicate fragment rejected.
            CHECK(!r.accept(2, pkt.data(), pkt.size(), t0, out));
        } else {
            CHECK(done && out == big);
        }
    }

    // Wrong epoch, wrong magic, wrong count, oversized total_len, mismatched chunk length all rejected.
    auto bad_ep = make_frag(9, 30, 5, 0, 1, small, 5);
    CHECK(!r.accept(2, bad_ep.data(), bad_ep.size(), t0, out));
    auto bad_magic = p1;
    bad_magic[0] ^= 0xffu;
    CHECK(!r.accept(1, bad_magic.data(), bad_magic.size(), t0, out));
    auto bad_cnt = make_frag(1, 31, 5, 0, 2, small, 5);
    CHECK(!r.accept(1, bad_cnt.data(), bad_cnt.size(), t0, out));
    auto bad_len = make_frag(1, 32, SPRB_DATA_MAX + 1, 0, 5, big.data(), kFragPayloadMax);
    CHECK(!r.accept(1, bad_len.data(), bad_len.size(), t0, out));

    // Expiry after kReasmExpiryMs discards stale half-assembled message.
    auto f0 = make_frag(3, 40, 1500, 0, 2, big.data(), kFragPayloadMax);
    auto f1 = make_frag(3, 40, 1500, 1, 2, big.data() + kFragPayloadMax, 1500 - kFragPayloadMax);
    CHECK(!r.accept(3, f0.data(), f0.size(), t0, out));
    auto t_late = t0 + std::chrono::milliseconds(kReasmExpiryMs + 10);
    CHECK(!r.accept(3, f1.data(), f1.size(), t_late, out));   // f0 expired, f1 starts fresh
    CHECK(r.accept(3, f0.data(), f0.size(), t_late, out));    // now completes
    CHECK(out.size() == 1500 && std::memcmp(out.data(), big.data(), 1500) == 0);
}

void test_pipe_queues() {
    PipeQueues q;
    uint8_t frame[16]{};
    // Fill data up to data limit; extra data drops silently (returns true), control still fits until kMaxOutQueue.
    for (size_t i = 0; i < kMaxOutQueue - kOutReserved; ++i)
        CHECK(q.push_out(frame, sizeof frame, false));
    CHECK(q.push_out(frame, sizeof frame, false));   // dropped data packet is not a fatal control failure
    CHECK(q.out_q.size() == kMaxOutQueue - kOutReserved);
    for (size_t i = 0; i < kOutReserved; ++i)
        CHECK(q.push_out(frame, sizeof frame, true));
    CHECK(!q.push_out(frame, sizeof frame, true));   // control frame overflow signals fatal stop
}

} // namespace

int main(int argc, char **argv) {
    std::filesystem::path dir = argc > 1 ? std::filesystem::path(argv[1])
                                         : (std::filesystem::temp_directory_path() / "spr-eos-helper-test");
    test_crypto_vectors();
    test_load_config(dir);
    test_slot_map();
    test_reassembler();
    test_pipe_queues();
    std::puts("eos helper offline unit tests passed");
    return 0;
}
