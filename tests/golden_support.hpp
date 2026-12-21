// Helpers for the golden tests. The oracle and each engine run the same tests.
#ifndef VENUE_CORE_TESTS_GOLDEN_SUPPORT_HPP
#define VENUE_CORE_TESTS_GOLDEN_SUPPORT_HPP

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

namespace venue_core::testing {

// Compare the events with the expected events one by one. Return the index of
// the first difference, or -1 if the two lists are equal.
inline int check_events(const std::span<const VenueEventEnvelope>& actual,
                        const std::span<const VenueEventEnvelope>& expected) {
    const auto events = std::views::zip(actual, expected);
    const auto size = events.size();
    int pos = 0;
    for (const auto& [actual_event, expected_event] : events) {
        if (actual_event == expected_event) {
            ++pos;
            continue;
        }
        return pos;
    }

    return (actual.size() > size or expected.size() > size) ? pos : -1;
}

// The configuration of one golden run. Each test runs twice: with the default
// locator reserve, and with no reserve. With no reserve, the locator starts
// with 2 buckets (libstdc++) and rehashes when the trace has more live orders.
// The events must be the same in both runs. The oracle has no locator.
inline VenueConfig golden_config(VenueConfig config = {}) {
    config.expected_live_orders =
        GENERATE(std::size_t{1} << 16U, std::size_t{0});
    return config;
}

// If the venue has audit(), check that audit() finds no fault.
template <class Venue>
void check_audit(const Venue& venue) {
    if constexpr (requires { venue.audit(); }) {
        const auto faults = venue.audit();
        INFO(faults);
        CHECK(faults.empty());
    }
}

// The expected event with venue sequence `sequence` on one channel.
inline VenueEventEnvelope private_event(std::uint64_t sequence,
                                        const VenueEvent& payload) {
    return {.sequence = VenueSequence{sequence},
            .channel = EventChannel::PrivateOrder,
            .payload = payload};
}

inline VenueEventEnvelope public_event(std::uint64_t sequence,
                                       const VenueEvent& payload) {
    return {.sequence = VenueSequence{sequence},
            .channel = EventChannel::PublicMarket,
            .payload = payload};
}

// One SubmitLimit line of a golden trace. The strong types keep the
// arguments in order: an ID cannot go where a price goes.
inline SubmitLimit submit(CommandSequence sequence, OrderId id, Side side,
                          Price price, Quantity quantity,
                          TimeInForce tif = TimeInForce::Gtc) {
    return {.command_sequence = sequence,
            .order_id = id,
            .side = side,
            .limit_price = price,
            .quantity = quantity,
            .tif = tif};
}

// One Reduce line of a golden trace.
inline Reduce reduce(CommandSequence sequence, OrderId id, Quantity new_total) {
    return {.command_sequence = sequence,
            .order_id = id,
            .new_total_quantity = new_total};
}

// One Replace line of a golden trace.
inline Replace replace(CommandSequence sequence, OrderId old_id, OrderId new_id,
                       Price new_price, Quantity new_total,
                       TimeInForce tif = TimeInForce::Gtc) {
    return {.command_sequence = sequence,
            .old_order_id = old_id,
            .new_order_id = new_id,
            .new_price = new_price,
            .new_total_quantity = new_total,
            .tif = tif};
}

// One Cancel line of a golden trace.
inline Cancel cancel(CommandSequence sequence, OrderId id) {
    return {.command_sequence = sequence, .order_id = id};
}

// One Uncross line of a golden trace.
inline Uncross uncross(CommandSequence sequence, Price reference_price) {
    return {.command_sequence = sequence, .reference_price = reference_price};
}

// The one event of a rejected SubmitLimit.
inline VenueEventEnvelope order_rejected(std::uint64_t sequence,
                                         CommandSequence command, OrderId id,
                                         RejectReason reason) {
    return private_event(sequence, OrderRejected{.command_sequence = command,
                                                 .order_id = id,
                                                 .reason = reason});
}

// The one event of a rejected Cancel or Reduce (SPEC §3).
inline VenueEventEnvelope cancel_rejected(std::uint64_t sequence,
                                          CommandSequence command, OrderId id,
                                          RejectReason reason) {
    return private_event(sequence, CancelRejected{.command_sequence = command,
                                                  .order_id = id,
                                                  .reason = reason});
}

// The one event of a rejected Replace.
inline VenueEventEnvelope replace_rejected(std::uint64_t sequence,
                                           CommandSequence command,
                                           OrderId old_id, OrderId new_id,
                                           RejectReason reason) {
    return private_event(sequence, ReplaceRejected{.command_sequence = command,
                                                   .old_order_id = old_id,
                                                   .new_order_id = new_id,
                                                   .reason = reason});
}

// The one event of a rejected Uncross.
inline VenueEventEnvelope control_rejected(std::uint64_t sequence,
                                           CommandSequence command,
                                           RejectReason reason) {
    return private_event(sequence, ControlRejected{.command_sequence = command,
                                                   .reason = reason});
}

// One command of a golden trace and its expected result.
// The label names the command in a failure message.
struct Step {
    std::string_view label;
    VenueCommand command;
    Disposition disposition{};
    std::vector<VenueEventEnvelope> events;
};

// A step that the venue rejects with one event.
inline Step rejected(std::string_view label, const VenueCommand& command,
                     const VenueEventEnvelope& event) {
    return {.label = label,
            .command = command,
            .disposition = Disposition::Rejected,
            .events = {event}};
}

// A step that the venue accepts.
inline Step accepted(std::string_view label, const VenueCommand& command,
                     std::vector<VenueEventEnvelope> events) {
    return {.label = label,
            .command = command,
            .disposition = Disposition::Accepted,
            .events = std::move(events)};
}

// Check the state text of SPEC §8.3. Catch2 shows the two texts if they are
// not equal.
template <class Venue>
void check_state(const Venue& venue, std::string_view expected) {
    std::string text;
    venue.canonical_state(text);
    CHECK(text == expected);
}

// The state text that the venue must have after the step with this label.
struct StateAfter {
    std::string_view label;
    std::string_view text;
};

// Process the steps in order. A failure gives the label of its step.
// After each step, check audit() if the venue has it, and the state text if
// `states` has the label of the step.
template <class Venue>
void run_steps(Venue& venue, const std::vector<Step>& steps,
               const std::vector<StateAfter>& states = {}) {
    std::size_t states_checked = 0;
    for (const Step& step : steps) {
        INFO(step.label);
        const ProcessResult result = venue.process(step.command);
        CHECK(result.disposition == step.disposition);
        CHECK(check_events(result.events, step.events) == -1);
        check_audit(venue);
        for (const StateAfter& state : states) {
            if (state.label == step.label) {
                check_state(venue, state.text);
                ++states_checked;
            }
        }
    }
    // A label with a typo must not skip its check.
    CHECK(states_checked == states.size());
}

}  // namespace venue_core::testing

#endif  // VENUE_CORE_TESTS_GOLDEN_SUPPORT_HPP
