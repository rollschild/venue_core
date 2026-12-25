// venue_tools: the command log tools (docs/DESIGN.md §3.2).
//   venue_tools gen <seed> <count>   Write <count> commands to stdout.
//   venue_tools replay <file>        Replay the file. Write the counts and
//                                    the two digests.
// Exit codes: 0 success; 1 bad arguments or a file error; 2 a line of the
// file does not parse (DESIGN.md §3.5).
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <venue_core/canonical.hpp>
#include <venue_core/parser.hpp>
#include <venue_core/replay.hpp>

#include "command_stream.hpp"

namespace {

using namespace venue_core;

constexpr int exit_bad_input = 1;
constexpr int exit_parse_error = 2;
constexpr std::size_t write_chunk = std::size_t{1} << 16U;

constexpr std::string_view usage =
    "Usage:\n"
    "  venue_tools gen <seed> <count>\n"
    "  venue_tools replay <file>\n";

// A decimal u64 with no other characters, else nullopt.
std::optional<std::uint64_t> to_u64(std::string_view text) {
    std::uint64_t value = 0;
    const char* const first = std::to_address(text.begin());
    const char* const last = std::to_address(text.end());
    const auto [ptr, ec] = std::from_chars(first, last, value);
    if (text.empty() || ec != std::errc{} || ptr != last) {
        return std::nullopt;
    }
    return value;
}

bool write_all(std::FILE* stream, std::string_view text) {
    return std::fwrite(text.data(), 1, text.size(), stream) == text.size();
}

// Read the whole file into one buffer (DESIGN.md §3.3).
std::optional<std::string> read_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0) {
        return std::nullopt;
    }
    std::string bytes(static_cast<std::size_t>(size), '\0');
    in.seekg(0, std::ios::beg);
    in.read(bytes.data(), static_cast<std::streamsize>(size));
    if (!in) {
        return std::nullopt;
    }
    return bytes;
}

// Named fields, so that the seed and the count cannot change places.
struct GenRequest {
    std::uint64_t seed;
    std::uint64_t count;
};

int gen(const GenRequest& request) {
    testing::CommandStream stream{request.seed};
    std::string out;
    for (std::uint64_t i = 0; i < request.count; ++i) {
        format_command(out, stream.next());
        out += '\n';
        if (out.size() >= write_chunk) {
            if (!write_all(stdout, out)) {
                return exit_bad_input;
            }
            out.clear();
        }
    }
    return write_all(stdout, out) ? EXIT_SUCCESS : exit_bad_input;
}

int replay(const char* path) {
    const std::optional<std::string> bytes = read_file(path);
    if (!bytes) {
        std::string message = "venue_tools: cannot read the file ";
        message += path;
        message += '\n';
        static_cast<void>(write_all(stderr, message));
        return exit_bad_input;
    }
    const auto result = replay_log(*bytes);
    if (!result) {
        std::string message = "venue_tools: line ";
        append_u64(message, result.error().line_number);
        message += ", column ";
        append_u64(message, result.error().error.column);
        message += ": ";
        message += to_string(result.error().error.code);
        message += '\n';
        static_cast<void>(write_all(stderr, message));
        return exit_parse_error;
    }
    std::string out = "commands=";
    append_u64(out, result->commands);
    out += " events=";
    append_u64(out, result->events);
    out += " event_digest=";
    append_hex64(out, result->event_digest);
    out += " state_digest=";
    append_hex64(out, result->state_digest);
    out += '\n';
    return write_all(stdout, out) ? EXIT_SUCCESS : exit_bad_input;
}

}  // namespace

int main(int argc, char** argv) {
    const std::span<char*> args{argv, static_cast<std::size_t>(argc)};
    if (args.size() == 4 && std::string_view{args[1]} == "gen") {
        const auto seed = to_u64(args[2]);
        const auto count = to_u64(args[3]);
        if (seed && count) {
            return gen(GenRequest{.seed = *seed, .count = *count});
        }
    }
    if (args.size() == 3 && std::string_view{args[1]} == "replay") {
        return replay(args[2]);
    }
    static_cast<void>(write_all(stderr, usage));
    return exit_bad_input;
}
