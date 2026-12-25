// Tests for for_each_line (docs/DESIGN.md §3.2, D6).
// L1: a table of hand-written cases. L2: the stop when f returns false.
// L3: each buffer of two letters up to 14 bytes against a slow model.
// L4: random buffers against the model. L5: each line is a view into the
// buffer, and the lines give the buffer again. L6: the constraint on f.
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <venue_core/parser.hpp>

#include "line_gen.hpp"

using namespace venue_core;
using namespace std::string_view_literals;
using venue_core::testing::below;
using venue_core::testing::Rng;

namespace {

// What one call of for_each_line did. starts holds the byte offset of each
// line in the buffer. The model always has an empty fault.
struct Run {
    std::vector<std::string> lines;
    std::vector<std::size_t> starts;
    std::size_t count{0};
    std::string fault;
    friend bool operator==(const Run&, const Run&) = default;
};

// Call for_each_line on buf. Return false at call number stop. A stop of 0
// never returns false. The callback also finds the faults that the model
// cannot show: a call after false, and a line that does not start one byte
// after the line before it. Then it returns false before it copies the line.
// Thus a loop that does not end cannot copy more than buf.size() bytes.
Run run_fast(std::string_view buf, std::size_t stop = 0) {
    Run run;
    bool stopped = false;
    std::size_t next = 0;  // the start of the next line
    run.count = for_each_line(buf, [&](std::string_view line) {
        if (!run.fault.empty()) {
            return false;
        }
        if (stopped) {
            run.fault = "f was called after it returned false";
            return false;
        }
        // The lines are views into buf, in order, without overlap. Each line
        // starts before the end of buf.
        const auto start = std::distance(buf.begin(), line.begin());
        if (std::cmp_not_equal(start, next) || next >= buf.size() ||
            line.size() > buf.size() - next) {
            run.fault = "line " + std::to_string(run.lines.size() + 1) +
                        " does not start at byte " + std::to_string(next) +
                        " of buf, or it is not in buf";
            return false;
        }
        run.lines.emplace_back(line);
        run.starts.push_back(next);
        next += line.size() + 1;
        stopped = run.lines.size() == stop;
        return !stopped;
    });
    return run;
}

// The slow model. It reads one byte at a time and does not use find or npos.
Run run_model(std::string_view buf, std::size_t stop = 0) {
    Run run;
    std::string current;
    std::size_t start = 0;
    std::size_t i = 0;
    for (const char c : buf) {
        if (c == '\n') {
            run.lines.push_back(current);
            run.starts.push_back(start);
            current.clear();
            start = i + 1;
        } else {
            current.push_back(c);
        }
        ++i;
    }
    // Bytes after the last '\n' are a line. A '\n' at the end starts no line.
    if (!current.empty()) {
        run.lines.push_back(current);
        run.starts.push_back(start);
    }
    if (stop != 0 && run.lines.size() > stop) {
        run.lines.resize(stop);
        run.starts.resize(stop);
    }
    run.count = run.lines.size();
    return run;
}

// The buffer in a form that a log can show.
std::string shown(std::string_view buf) {
    std::string out;
    for (const char c : buf) {
        if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\0') {
            out += "\\0";
        } else {
            out += c;
        }
    }
    return out;
}

std::string describe(const Run& run) {
    std::string out = "count=" + std::to_string(run.count) + " lines=[";
    for (std::size_t k = 0; k < run.lines.size(); ++k) {
        out += "\"" + shown(run.lines[k]) + "\"@" +
               std::to_string(run.starts[k]) + " ";
    }
    out += "]";
    if (!run.fault.empty()) {
        out += " fault: " + run.fault;
    }
    return out;
}

// Lines of random length, from 0 to 13 of them, up to 4 KiB. The bytes
// include '\r', '\0' and bytes of 0x80 or more. Half of the buffers have no
// '\n' after the last line.
std::string random_buffer(Rng& rng) {
    constexpr std::string_view alphabet = "abc xyz\t\r\x80\xff\0"sv;
    std::string buf;
    const std::uint64_t lines = below(rng, 14);
    for (std::uint64_t k = 0; k < lines; ++k) {
        const std::uint64_t length = below(rng, 4) == 0 ? 0 : below(rng, 300);
        for (std::uint64_t j = 0; j < length; ++j) {
            buf.push_back(alphabet[below(rng, alphabet.size())]);
        }
        if (k + 1 < lines || below(rng, 2) == 0) {
            buf.push_back('\n');
        }
    }
    return buf;
}

// A stop of 0 (never) for half of the runs. Else a call number from 1 to
// one more than the number of lines.
std::size_t random_stop(Rng& rng, std::string_view buf) {
    if (below(rng, 2) == 0) {
        return 0;
    }
    return 1 + below(rng, run_model(buf).count + 1);
}

// L6: a call of for_each_line with a callback of type F compiles.
template <class F>
concept Accepted =
    requires(std::string_view buf, F f) { for_each_line(buf, f); };

// L1: one line of 1 MiB, with an optional '\n' at the end.
void check_long_line(bool newline) {
    constexpr std::size_t length = std::size_t{1} << 20U;
    std::string buf(length, 'x');
    if (newline) {
        buf.push_back('\n');
    }
    INFO("newline at the end: " << newline);
    const Run run = run_fast(buf);
    CHECK(run.fault.empty());
    REQUIRE(run.count == 1);
    CHECK(run.lines.front().size() == length);
    CHECK(run.starts.front() == 0);
}

// L2: one stop, and the count that the test expects. The count does not
// come from the model.
struct StopCase {
    std::size_t stop{0};
    std::size_t expected{0};
};

void check_stop(std::string_view buf, StopCase stop_case) {
    const auto [stop, expected] = stop_case;
    INFO("buf: \"" << shown(buf) << "\" stop: " << stop);
    const Run run = run_fast(buf, stop);
    INFO("got: " << describe(run));
    CHECK(run.fault.empty());
    CHECK(run.count == expected);
    CHECK(run.lines.size() == expected);
    CHECK(run == run_model(buf, stop));
}

// L3: the buffer of length bytes for a mask. Bit i selects '\n' or 'a' for
// byte i.
struct TwoLetters {
    std::size_t length{0};
    std::uint32_t mask{0};
};

std::string two_letter_buffer(TwoLetters spec) {
    const auto [length, mask] = spec;
    std::string buf;
    for (std::size_t i = 0; i < length; ++i) {
        buf.push_back(((mask >> i) & 1U) != 0 ? '\n' : 'a');
    }
    return buf;
}

// L3: the count of runs where the fast loop and the model do not agree.
// It keeps the first of them for the log.
struct Mismatches {
    std::size_t runs{0};
    std::size_t bad{0};
    std::string first_buf;
    std::size_t first_stop{0};

    void compare(std::string_view buf, std::size_t stop) {
        ++runs;
        if (run_fast(buf, stop) != run_model(buf, stop) && bad++ == 0) {
            first_buf = buf;
            first_stop = stop;
        }
    }
};

// L4: one random buffer against the model.
void check_random(Rng& rng, int i) {
    const std::string buf = random_buffer(rng);
    const std::size_t stop = random_stop(rng, buf);
    const Run fast = run_fast(buf, stop);
    const Run model = run_model(buf, stop);
    INFO("case " << i << " buf: \"" << shown(buf) << "\" stop: " << stop);
    INFO("fast:  " << describe(fast));
    INFO("model: " << describe(model));
    REQUIRE(fast == model);
}

}  // namespace

// L1
TEST_CASE("lines: the hand-written cases", "[lines]") {
    struct Row {
        std::string_view buf;
        std::vector<std::string> lines;
    };
    const std::vector<Row> rows{
        {.buf = ""sv, .lines = {}},
        {.buf = "a"sv, .lines = {"a"}},
        {.buf = "a\n"sv, .lines = {"a"}},
        {.buf = "a\nb"sv, .lines = {"a", "b"}},
        {.buf = "a\n\nb\n"sv, .lines = {"a", "", "b"}},
        {.buf = "\n"sv, .lines = {""}},
        {.buf = "\n\n"sv, .lines = {"", ""}},
        {.buf = "abc\nd"sv, .lines = {"abc", "d"}},
        // Only '\n' ends a line. A '\r' stays in the line.
        {.buf = "a\r\n"sv, .lines = {"a\r"}},
        // A '\0' is a byte as all other bytes.
        {.buf = "a\0b\n\0"sv,
         .lines = {std::string{"a\0b"sv}, std::string{"\0"sv}}},
    };
    for (const Row& row : rows) {
        INFO("buf: \"" << shown(row.buf) << "\"");
        const Run run = run_fast(row.buf);
        INFO("got: " << describe(run));
        CHECK(run.fault.empty());
        CHECK(run.lines == row.lines);
        CHECK(run.count == row.lines.size());
    }
}

// L1: a last line of 1 MiB, with and without '\n'.
TEST_CASE("lines: a line of 1 MiB", "[lines]") {
    check_long_line(false);
    check_long_line(true);
}

// L2
TEST_CASE("lines: a false from f stops the loop and its line is counted",
          "[lines]") {
    for (const std::string_view buf :
         {"a\nb\nc"sv, "a\nb\nc\n"sv, "\n\n\n"sv}) {
        for (std::size_t stop = 1; stop <= 4; ++stop) {
            // Each buffer has 3 lines. A stop after them has no effect.
            check_stop(buf, {.stop = stop, .expected = stop < 3 ? stop : 3});
        }
    }
}

// L2: an empty buffer has no line, thus f is not called.
TEST_CASE("lines: an empty buffer does not call f", "[lines]") {
    std::size_t calls = 0;
    const std::size_t count = for_each_line(""sv, [&calls](std::string_view) {
        ++calls;
        return true;
    });
    CHECK(count == 0);
    CHECK(calls == 0);
}

// L3
TEST_CASE(
    "lines: each buffer of two letters up to 14 bytes agrees with the model",
    "[lines]") {
    constexpr std::size_t max_length = 14;
    Mismatches mismatches;
    for (std::size_t n = 0; n <= max_length; ++n) {
        for (std::uint32_t mask = 0; mask < (1U << n); ++mask) {
            const std::string buf =
                two_letter_buffer({.length = n, .mask = mask});
            const std::size_t lines = run_model(buf).count;
            mismatches.compare(buf, 0);
            mismatches.compare(buf, lines == 0 ? 1 : 1 + (mask % lines));
        }
    }
    const std::string& buf = mismatches.first_buf;
    const std::size_t stop = mismatches.first_stop;
    INFO("first bad buf: \"" << shown(buf) << "\" stop: " << stop);
    INFO("fast:  " << describe(run_fast(buf, stop)));
    INFO("model: " << describe(run_model(buf, stop)));
    CHECK(mismatches.runs == 2 * ((std::size_t{1} << (max_length + 1)) - 1));
    REQUIRE(mismatches.bad == 0);
}

// L4
TEST_CASE("lines: random buffers agree with the model", "[lines]") {
    Rng rng{31};
    for (int i = 0; i < 2000; ++i) {
        check_random(rng, i);
    }
}

// L5
TEST_CASE("lines: each line is a view into buf and the lines give buf again",
          "[lines]") {
    Rng rng{32};
    for (int i = 0; i < 2000; ++i) {
        const std::string buf = random_buffer(rng);
        const Run run = run_fast(buf);
        INFO("case " << i << " buf: \"" << shown(buf) << "\"");
        REQUIRE(run.fault.empty());
        std::string joined;
        for (std::size_t k = 0; k < run.lines.size(); ++k) {
            if (k != 0) {
                joined.push_back('\n');
            }
            joined += run.lines[k];
        }
        if (!buf.empty() && buf.back() == '\n') {
            joined.push_back('\n');
        }
        REQUIRE(joined == buf);
    }
}

// L6: f must take a std::string_view and give a value that converts to bool.
// for_each_line calls f as an lvalue, thus a mutable lambda is correct.
TEST_CASE("lines: the constraint on f", "[lines]") {
    using MutableCounter =
        decltype([n = 0](std::string_view) mutable { return ++n < 3; });
    STATIC_REQUIRE(Accepted<bool (*)(std::string_view)>);
    STATIC_REQUIRE(Accepted<MutableCounter>);
    STATIC_REQUIRE_FALSE(Accepted<void (*)(std::string_view)>);
    STATIC_REQUIRE_FALSE(Accepted<bool (*)(int)>);
    STATIC_REQUIRE_FALSE(Accepted<std::string (*)(std::string_view)>);
}
