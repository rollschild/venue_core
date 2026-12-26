#include "stream_check.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <venue_core/messages.hpp>

namespace venue_core::testing {

std::string book_view(std::string_view state_text) {
    std::string out;
    std::size_t from = 0;
    while (from < state_text.size()) {
        const std::size_t end = state_text.find('\n', from);
        const std::string_view line = state_text.substr(from, end - from);
        from = end == std::string_view::npos ? state_text.size() : end + 1;
        if (line.starts_with("L ")) {
            out += line;
            out += '\n';
        } else if (line.starts_with("O ")) {
            // "O <id> <leaves> <filled> <total> <priority>": keep 3 fields.
            const std::size_t id_end = line.find(' ', 2);
            const std::size_t leaves_end = line.find(' ', id_end + 1);
            out += line.substr(0, leaves_end);
            out += '\n';
        }
    }
    return out;
}

std::string StreamCheck::add(const ProcessResult& result,
                             std::string_view state_text) {
    if (const std::string fault = ledger_.add(result); !fault.empty()) {
        return "ledger: " + fault;
    }
    if (const std::string fault = feed_.apply(result.events); !fault.empty()) {
        return "feed: " + fault;
    }
    std::string rebuilt;
    feed_.append_book(rebuilt);
    if (const std::string expected = book_view(state_text);
        rebuilt != expected) {
        return "feed: the rebuilt book is not the book of the venue\n"
               "rebuilt:\n" +
               rebuilt + "venue:\n" + expected;
    }
    return {};
}

}  // namespace venue_core::testing
