// Tests for the digest and its text (docs/SPEC.md §8.4, docs/DESIGN.md §3.2).
// D1: the vectors at compile time. D2: each byte value and random bytes
// against a slow model. D3: chaining at each split point. D4: a change of one
// bit always changes the digest. D5: the hexadecimal text of a digest.
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <venue_core/canonical.hpp>

#include "line_gen.hpp"

using namespace venue_core;
using venue_core::testing::below;
using venue_core::testing::Rng;

namespace {

using Bytes = std::vector<std::uint8_t>;

// The slow model. It reads std::uint8_t values, thus a byte cannot have a
// sign. It uses its own copy of the constants of SPEC §8.4.
std::uint64_t model_fnv1a64(const Bytes& bytes,
                            std::uint64_t hash = 0xcbf29ce484222325ULL) {
    for (const std::uint8_t byte : bytes) {
        hash ^= byte;
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

// Random bytes, all 256 values. About half of them are 0x80 or more, thus
// they are negative as a char on x86-64.
Bytes gen_bytes(Rng& rng, std::size_t size) {
    Bytes bytes(size);
    for (std::uint8_t& byte : bytes) {
        byte = static_cast<std::uint8_t>(below(rng, 256));
    }
    return bytes;
}

std::string to_text(const Bytes& bytes) {
    std::string text;
    text.reserve(bytes.size());
    for (const std::uint8_t byte : bytes) {
        text.push_back(static_cast<char>(byte));
    }
    return text;
}

std::string hex(std::uint64_t value) {
    std::string out;
    append_hex64(out, value);
    return out;
}

// Read the hexadecimal digits back. If the text is not one hexadecimal
// number, a check fails.
std::uint64_t read_hex(const std::string& text) {
    std::uint64_t value = 0;
    const char* const last = std::to_address(text.cend());
    const auto [ptr, ec] = std::from_chars(text.data(), last, value, 16);
    CHECK(ec == std::errc{});
    CHECK(ptr == last);
    return value;
}

constexpr int random_cases = 20'000;
constexpr std::size_t max_random_size = 64;

}  // namespace

// ---- D1: the vectors. STATIC_REQUIRE also proves that fnv1a64 is constexpr.

TEST_CASE("digest: the SPEC vectors, at compile time", "[digest]") {
    STATIC_REQUIRE(fnv1a64("") == 0xcbf29ce484222325ULL);
    STATIC_REQUIRE(fnv1a64("a") == 0xaf63dc4c8601ec8cULL);
    // The published FNV-1a 64 vector. FNV-1 (multiply, then XOR) gives
    // 340d8765a4dda9c2.
    STATIC_REQUIRE(fnv1a64("foobar") == 0x85944171f73967e8ULL);
    STATIC_REQUIRE(fnv1a64("bar", fnv1a64("foo")) == fnv1a64("foobar"));
    STATIC_REQUIRE(noexcept(fnv1a64("")));
}

TEST_CASE("digest: a byte of 0x80 or more is not sign-extended", "[digest]") {
    // A char 0xff is -1. Without the unsigned char cast, the XOR changes
    // all 64 bits: 0xff gives 509c41b379fe466e, 0x80 gives 509c0cb379fdec5f.
    STATIC_REQUIRE(fnv1a64("\xff") == 0xaf64724c8602eb6eULL);
    STATIC_REQUIRE(fnv1a64("\x80") == 0xaf643d4c8602915fULL);
}

// ---- D2: the model.

TEST_CASE("digest: each byte value agrees with the model", "[digest]") {
    for (unsigned value = 0; value <= 0xffU; ++value) {
        const Bytes one{static_cast<std::uint8_t>(value)};
        INFO("byte " << value);
        CHECK(fnv1a64(to_text(one)) == model_fnv1a64(one));
    }
}

TEST_CASE("digest: random bytes and random seeds agree with the model",
          "[digest]") {
    Rng rng{21};
    for (int i = 0; i < random_cases; ++i) {
        const Bytes bytes = gen_bytes(rng, below(rng, max_random_size + 1));
        const std::uint64_t seed = rng();
        INFO("case " << i);
        REQUIRE(fnv1a64(to_text(bytes)) == model_fnv1a64(bytes));
        REQUIRE(fnv1a64(to_text(bytes), seed) == model_fnv1a64(bytes, seed));
    }
}

TEST_CASE("digest: 1 MiB agrees with the model", "[digest]") {
    Rng rng{22};
    const Bytes bytes = gen_bytes(rng, std::size_t{1} << 20U);
    CHECK(fnv1a64(to_text(bytes)) == model_fnv1a64(bytes));
}

// ---- D3: chaining. fnv1a64(b, fnv1a64(a, s)) == fnv1a64(a + b, s). Replay
// uses it: it hashes the event lines of one command at a time.

TEST_CASE("digest: chaining gives the same digest at each split point",
          "[digest]") {
    Rng rng{23};
    for (int i = 0; i < random_cases; ++i) {
        const std::string text =
            to_text(gen_bytes(rng, below(rng, max_random_size + 1)));
        const std::string_view all{text};
        // Odd cases start from a random seed, not from the offset basis.
        const std::uint64_t seed = i % 2 == 0 ? fnv_offset_basis : rng();
        const std::uint64_t whole = fnv1a64(all, seed);
        for (std::size_t k = 0; k <= all.size(); ++k) {
            INFO("case " << i << ", split at " << k);
            REQUIRE(fnv1a64(all.substr(k), fnv1a64(all.substr(0, k), seed)) ==
                    whole);
        }
    }
}

TEST_CASE("digest: chaining over 1 MiB in 4 KiB parts", "[digest]") {
    Rng rng{24};
    const std::string text = to_text(gen_bytes(rng, std::size_t{1} << 20U));
    const std::string_view all{text};
    constexpr std::size_t part = 4096;
    std::uint64_t hash = fnv_offset_basis;
    for (std::size_t at = 0; at < all.size(); at += part) {
        hash = fnv1a64(all.substr(at, part), hash);
    }
    CHECK(hash == fnv1a64(all));
}

// ---- D4: each step is a bijection on 64 bits (XOR with a byte, multiply by
// an odd number mod 2^64). Thus two texts of the same length that differ in
// one byte always give different digests. An even prime or a lost byte
// fails here.

TEST_CASE("digest: a change of one bit changes the digest", "[digest]") {
    Rng rng{25};
    for (int i = 0; i < random_cases / 10; ++i) {
        const Bytes bytes = gen_bytes(rng, 1 + below(rng, 32));
        const std::string text = to_text(bytes);
        const std::uint64_t digest = fnv1a64(text);
        for (std::size_t k = 0; k < bytes.size(); ++k) {
            for (unsigned bit = 0; bit < 8; ++bit) {
                Bytes changed = bytes;
                changed.at(k) ^= static_cast<std::uint8_t>(1U << bit);
                INFO("case " << i << ", byte " << k << ", bit " << bit);
                REQUIRE(fnv1a64(to_text(changed)) != digest);
            }
        }
    }
}

// ---- D5: the text of a digest. SPEC §8.4: 16 lowercase hexadecimal digits.

TEST_CASE("digest text: 16 lowercase digits with leading zeros", "[digest]") {
    CHECK(hex(0) == "0000000000000000");
    CHECK(hex(1) == "0000000000000001");
    CHECK(hex(0xfULL) == "000000000000000f");
    CHECK(hex(0x10ULL) == "0000000000000010");
    CHECK(hex(0x0123456789abcdefULL) == "0123456789abcdef");
    CHECK(hex(fnv_offset_basis) == "cbf29ce484222325");
    CHECK(hex(std::numeric_limits<std::uint64_t>::max()) == "ffffffffffffffff");
}

TEST_CASE("digest text: appends to the text that is there", "[digest]") {
    std::string out = "event=";
    append_hex64(out, fnv1a64("a"));
    CHECK(out == "event=af63dc4c8601ec8c");
}

TEST_CASE("digest text: random values read back to the same value",
          "[digest]") {
    Rng rng{26};
    for (int i = 0; i < random_cases; ++i) {
        // Small values too, so that most of the digits are leading zeros.
        const std::uint64_t value = rng() >> below(rng, 64);
        const std::string text = hex(value);
        INFO("value " << value << ", text " << text);
        REQUIRE(text.size() == 16);
        REQUIRE(text.find_first_not_of("0123456789abcdef") ==
                std::string::npos);
        REQUIRE(read_hex(text) == value);
    }
}
