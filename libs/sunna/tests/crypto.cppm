export module sunna_tests.crypto;
import std;
import madi;
import sunna;

namespace sunna_tests::crypto {
constexpr std::byte nibble(char c) {
    return static_cast<std::byte>(c <= '9' ? c - '0' : c - 'a' + 10);
}
template <std::size_t N> constexpr std::array<std::byte, N> hex(std::string_view s) {
    std::array<std::byte, N> out{};
    for (std::size_t i = 0; i < N; ++i)
        out[i] = (nibble(s[2 * i]) << 4) | nibble(s[2 * i + 1]);
    return out;
}
constexpr auto rfc_key = hex<16>("2b7e151628aed2a6abf7158809cf4f3c");
constexpr auto rfc_msg = hex<64>("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
                                 "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
}

export namespace sunna_tests::crypto {
[[=madi::Suite{"crypto", "aes128 fips-197"}]] void aes() {
    const sunna::aes128 k{hex<16>("000102030405060708090a0b0c0d0e0f")};
    madi::EXPECT!(k.encrypt(hex<16>("00112233445566778899aabbccddeeff")) == hex<16>("69c4e0d86a7b0430d8cdb78070b4c55a"));
}

[[=madi::Suite{"crypto", "cmac rfc 4493"}]] void cmac() {
    const sunna::cmac128 mac{rfc_key};
    const std::span<const std::byte> m{rfc_msg};
    madi::EXPECT!(mac(m.first(0)) == hex<16>("bb1d6929e95937287fa37d129b756746"));
    madi::EXPECT!(mac(m.first(16)) == hex<16>("070a16b46b4d4144f79bdd9dd04a287c"));
    madi::EXPECT!(mac(m.first(40)) == hex<16>("dfa66747de9ae63030ca32611497c827"));
    madi::EXPECT!(mac(m.first(64)) == hex<16>("51f0bebf7e3b9d92fc49741779363cfe"));
}

[[=madi::Suite{"crypto", "gcm nist vectors"}]] void gcm_vectors() {
    using g = sunna::aes128_gcm;
    {
        const g k{hex<16>("00000000000000000000000000000000")};
        const g::nonce iv{};
        g::tag t;
        k.seal(iv, {}, {}, {}, t);
        madi::EXPECT!(t == hex<16>("58e2fccefa7e3061367f1d57a4e7455a"));
        const std::array<std::byte, 16> p{};
        std::array<std::byte, 16> c{};
        k.seal(iv, {}, p, c, t);
        madi::EXPECT!(c == hex<16>("0388dace60b6a392f328c2b971b2fe78"));
        madi::EXPECT!(t == hex<16>("ab6e47d42cec13bdf53a67b21257bddf"));
    }
    const g k{hex<16>("feffe9928665731c6d6a8f9467308308")};
    const auto iv = hex<12>("cafebabefacedbaddecaf888");
    const auto p = hex<64>("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
                           "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b391aafd255");
    const auto c = hex<64>("42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
                           "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091473f5985");
    std::array<std::byte, 64> out{};
    g::tag t;
    k.seal(iv, {}, p, out, t);
    madi::EXPECT!(out == c);
    madi::EXPECT!(t == hex<16>("4d5c2af327cd64a62cf35abd2ba6fab4"));
    const auto aad = hex<20>("feedfacedeadbeeffeedfacedeadbeefabaddad2");
    std::array<std::byte, 60> out60{};
    k.seal(iv, aad, std::span(p).first(60), out60, t);
    madi::EXPECT!(std::ranges::equal(out60, std::span(c).first(60)));
    madi::EXPECT!(t == hex<16>("5bc94fbc3221a5db94fae95ae7121a47"));
    std::array<std::byte, 60> back{};
    madi::EXPECT!(k.open(iv, aad, out60, t, back));
    madi::EXPECT!(std::ranges::equal(back, std::span(p).first(60)));
}

[[=madi::Suite{"crypto", "gcm against cng"}]] void gcm_cng() {
    sunna::random_stream r{rfc_key};
    std::vector<std::byte> plain(1300), ours(1300), theirs(1300), back(1300), aad(40);
    for (auto &b : plain)
        b = static_cast<std::byte>(r.next());
    for (auto &b : aad)
        b = static_cast<std::byte>(r.next());
    sunna::block128 key;
    for (auto &b : key)
        b = static_cast<std::byte>(r.next());
    const sunna::aes128_gcm k{key};
    for (std::size_t n = 0; n <= plain.size(); n += (n < 200 ? 1 : 37)) {
        sunna::aes128_gcm::nonce iv;
        for (auto &b : iv)
            b = static_cast<std::byte>(r.next());
        const std::span<const std::byte> a = std::span(aad).first(n % 41);
        sunna::aes128_gcm::tag t1, t2;
        k.seal(iv, a, std::span(plain).first(n), std::span(ours).first(n), t1);
        madi::REQUIRE_MATCH!(sunna::reference::aes128_gcm_seal(key, iv, a, std::span(plain).first(n), std::span(theirs).first(n), t2),
                             {.value});
        madi::EXPECT!(std::ranges::equal(std::span(ours).first(n), std::span(theirs).first(n)));
        madi::EXPECT!(t1 == t2);
        madi::EXPECT!(k.open(iv, a, std::span(ours).first(n), t1, std::span(back).first(n)));
        madi::EXPECT!(std::ranges::equal(std::span(back).first(n), std::span(plain).first(n)));
    }
}

[[=madi::Suite{"crypto", "gcm rejects tampering"}]] void gcm_tamper() {
    const sunna::aes128_gcm k{rfc_key};
    const auto iv = hex<12>("000102030405060708090a0b");
    std::array<std::byte, 100> c{}, back{};
    sunna::aes128_gcm::tag t;
    k.seal(iv, std::span(rfc_msg).first(24), std::span(rfc_msg).first(64), std::span(c).first(64), t);
    const auto open = [&](auto iv2, std::span<const std::byte> aad, std::span<const std::byte> ct, auto tag) {
        return k.open(iv2, aad, ct, tag, std::span(back).first(ct.size()));
    };
    madi::EXPECT!(open(iv, std::span(rfc_msg).first(24), std::span(c).first(64), t));
    auto bad = c;
    bad[63] ^= std::byte{1};
    madi::EXPECT!(!open(iv, std::span(rfc_msg).first(24), std::span(bad).first(64), t));
    auto t2 = t;
    t2[0] ^= std::byte{0x80};
    madi::EXPECT!(!open(iv, std::span(rfc_msg).first(24), std::span(c).first(64), t2));
    madi::EXPECT!(!open(iv, std::span(rfc_msg).first(23), std::span(c).first(64), t)); // AAD
    auto iv2 = iv;
    iv2[11] ^= std::byte{1};
    madi::EXPECT!(!open(iv2, std::span(rfc_msg).first(24), std::span(c).first(64), t));
    madi::EXPECT!(!open(iv, std::span(rfc_msg).first(24), std::span(c).first(63), t)); // truncated
}

[[=madi::Suite{"crypto", "directional session keys"}]] void derivation() {
    sunna::block128 salt{};
    sunna::shared_secret shared{};
    sunna::public_key client{}, server{};
    for (unsigned i = 0; i < salt.size(); ++i)
        salt[i] = std::byte(i);
    for (unsigned i = 0; i < shared.size(); ++i)
        shared[i] = std::byte(i);
    for (unsigned i = 0; i < client.size(); ++i) {
        client[i] = std::byte(i);
        server[i] = std::byte(i + 64);
    }
    auto keys = sunna::derive_session_keys(salt, shared, client, server);
    madi::EXPECT!(keys.first == hex<16>("9f850f21a7c5891529f2cd6ae826212a"));
    madi::EXPECT!(keys.second == hex<16>("7decd1c87de885467fd12825286e8dc9"));
    madi::EXPECT!(keys != sunna::derive_session_keys(salt, shared, server, client));
}

[[=madi::Suite{"crypto", "ecdh p-256"}]] void ecdh() {
    auto a = sunna::ecdh_key::generate();
    auto b = sunna::ecdh_key::generate();
    madi::REQUIRE!(a.has_value() && b.has_value());
    auto ab = a->agree(b->public_bytes());
    auto ba = b->agree(a->public_bytes());
    madi::REQUIRE!(ab.has_value() && ba.has_value());
    madi::EXPECT!(*ab == *ba);
    madi::EXPECT!(a->public_bytes() != b->public_bytes());
    auto saved = a->save();
    madi::REQUIRE!(saved.has_value());
    auto again = sunna::ecdh_key::load(*saved);
    madi::REQUIRE!(again.has_value());
    madi::EXPECT!(again->public_bytes() == a->public_bytes());
    madi::EXPECT!(again->agree(b->public_bytes()) == ab);
    auto off = b->public_bytes();
    off[63] ^= std::byte{1};
    madi::EXPECT_MATCH!(a->agree(off), {.error: sunna::error::crypto_failed});
}

[[=madi::Suite{"crypto", "random stream"}]] void stream() {
    sunna::random_stream a{rfc_key}, b{rfc_key};
    std::array<std::uint64_t, 64> xs{};
    for (auto &x : xs)
        x = a.next();
    for (auto x : xs)
        madi::EXPECT!(x == b.next()); // keyed: same key, same stream
    std::ranges::sort(xs);
    madi::EXPECT!(std::ranges::adjacent_find(xs) == xs.end());
    auto seeded = sunna::random_stream::seeded();
    madi::REQUIRE!(seeded.has_value());
    madi::EXPECT!(seeded->next() != sunna::random_stream{rfc_key}.next());
    for (int i = 0; i < 1000; ++i)
        madi::EXPECT!(a.next_tag() != 0u);
}

[[=madi::Suite{"crypto", "effects"}]] void effects() {
    const sunna::cmac128 mac{rfc_key};
    sunna::random_stream r{rfc_key};
    constexpr auto forbid = madi::forbid{madi::allocate, madi::io, madi::blocking, madi::throws};
    madi::EXPECT_EFFECTS!(mac(rfc_msg), forbid);
    madi::EXPECT_EFFECTS!(r.next(), forbid);
    const sunna::aes128_gcm g{rfc_key};
    const sunna::aes128_gcm::nonce iv{};
    sunna::aes128_gcm::tag t;
    std::array<std::byte, 64> out{};
    madi::EXPECT_EFFECTS!((g.seal(iv, rfc_msg, rfc_msg, out, t), 0), forbid);
    madi::EXPECT_EFFECTS!(g.open(iv, rfc_msg, rfc_msg, t, out), forbid);
}
}
