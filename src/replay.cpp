#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <venue_core/canonical.hpp>
#include <venue_core/engine.hpp>
#include <venue_core/parser.hpp>
#include <venue_core/replay.hpp>
#include <venue_core/types.hpp>

namespace venue_core {

std::expected<ReplayResult, ReplayError> replay_log(std::string_view log,
                                                    const VenueConfig& config,
                                                    ReplayTexts* texts) {
    ReplayResult res{};
    std::optional<ReplayError> err{};
    auto hash = fnv_offset_basis;
    auto engine = MapEngine(config);
    std::string text{};

    const auto replay_line = [&res, &engine, &err, &hash, &text,
                              texts](std::string_view line) -> bool {
        auto c = parse_command(line);
        if (!c) {
            err = ReplayError{.error = c.error()};
            return false;
        }
        // `*c` _NEVER_ throws;
        // might be UB if c does not hold a value but we already checked in the
        // if above.
        // `c.value()` checks value again and might throw
        const auto processed = engine.process(*c);
        for (const auto& event : processed.events) {
            res.events++;
            append_event(text, event);
        }
        hash = fnv1a64(text, hash);
        if (texts) {
            texts->events += text;
        }
        text.clear();
        return true;
    };

    const auto count = for_each_line(log, replay_line);
    if (err.has_value()) {
        err->line_number = count;
        // CTAD: class template argument deduction
        return std::unexpected(*err);
    }

    std::string state{};
    engine.canonical_state(state);
    if (texts != nullptr) {
        texts->state += state;
    }
    res.event_digest = hash;
    res.state_digest = fnv1a64(state);
    res.commands = count;

    return res;
}

}  // namespace venue_core
