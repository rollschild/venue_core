#include <expected>
#include <string_view>
#include <venue_core/replay.hpp>
#include <venue_core/types.hpp>

namespace venue_core {

std::expected<ReplayResult, ReplayError> replay_log(std::string_view log,
                                                    const VenueConfig& config) {
    // TODO (Ph5 step 4, the second piece): the loop of ARCHITECTURE.md F5.1.
    // Until then, replay runs no command.
    static_cast<void>(log);
    static_cast<void>(config);
    return ReplayResult{};
}

}  // namespace venue_core
