#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <venue_core/canonical.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

namespace venue_core {

namespace {

// Writes the words and the " key=value" pairs of one event line.
class LineWriter {
   public:
    explicit LineWriter(std::string& out) noexcept : out_{&out} {}

    LineWriter& word(std::string_view word) {
        *out_ += ' ';
        out_->append(word);
        return *this;
    }
    LineWriter& u(std::string_view key, std::uint64_t value) {
        append_key(key);
        append_u64(*out_, value);
        return *this;
    }
    LineWriter& i(std::string_view key, std::int64_t value) {
        append_key(key);
        append_i64(*out_, value);
        return *this;
    }
    // The key is always a string literal at the call site.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    LineWriter& t(std::string_view key, std::string_view value) {
        append_key(key);
        out_->append(value);
        return *this;
    }

   private:
    void append_key(std::string_view key) {
        *out_ += ' ';
        out_->append(key);
        *out_ += '=';
    }

    std::string* out_;
};

[[nodiscard]] std::string_view to_code(Liquidity liquidity) noexcept {
    switch (liquidity) {
        case Liquidity::Maker:
            return "M";
        case Liquidity::Taker:
            return "T";
        case Liquidity::Auction:
            return "A";
    }
    return "?";
}

[[nodiscard]] std::string_view to_code(CancelReason reason) noexcept {
    return reason == CancelReason::User ? "user" : "ioc";
}

// One overload for each event type (SPEC §8.2). A new event type without an
// overload does not compile.
void write(LineWriter& w, const OrderAccepted& e) {
    w.word("ACCEPT")
        .u("id", e.order_id.value)
        .t("side", to_code(e.side))
        .i("px", e.price.value)
        .u("qty", e.quantity.value)
        .t("tif", to_code(e.tif));
}
void write(LineWriter& w, const OrderRejected& e) {
    w.word("REJECT")
        .u("cmd", e.command_sequence.value)
        .u("id", e.order_id.value)
        .t("reason", to_string(e.reason));
}
void write(LineWriter& w, const CancelRejected& e) {
    w.word("CXL_REJECT")
        .u("cmd", e.command_sequence.value)
        .u("id", e.order_id.value)
        .t("reason", to_string(e.reason));
}
void write(LineWriter& w, const ReplaceRejected& e) {
    w.word("RPL_REJECT")
        .u("cmd", e.command_sequence.value)
        .u("old", e.old_order_id.value)
        .u("new", e.new_order_id.value)
        .t("reason", to_string(e.reason));
}
void write(LineWriter& w, const ControlRejected& e) {
    w.word("CTL_REJECT")
        .u("cmd", e.command_sequence.value)
        .t("reason", to_string(e.reason));
}
void write(LineWriter& w, const OrderExecuted& e) {
    w.word("EXEC")
        .u("id", e.order_id.value)
        .u("match", e.match_id.value)
        .i("px", e.price.value)
        .u("qty", e.quantity.value)
        .u("leaves", e.leaves.value)
        .t("liq", to_code(e.liquidity));
}
void write(LineWriter& w, const OrderCanceled& e) {
    w.word("CANCELED")
        .u("id", e.order_id.value)
        .u("qty", e.canceled_quantity.value)
        .t("reason", to_code(e.reason));
}
void write(LineWriter& w, const OrderReduced& e) {
    w.word("REDUCED")
        .u("id", e.order_id.value)
        .u("total", e.new_total_quantity.value)
        .u("leaves", e.leaves.value)
        .u("removed", e.removed_quantity.value);
}
void write(LineWriter& w, const OrderReplaced& e) {
    w.word("REPLACED")
        .u("old", e.old_order_id.value)
        .u("new", e.new_order_id.value)
        .i("px", e.price.value)
        .u("total", e.new_total_quantity.value)
        .u("leaves", e.leaves.value);
}
void write(LineWriter& w, const PublicAddOrder& e) {
    w.word("ADD")
        .u("id", e.order_id.value)
        .t("side", to_code(e.side))
        .i("px", e.price.value)
        .u("qty", e.quantity.value);
}
void write(LineWriter& w, const PublicOrderExecuted& e) {
    w.word("EXEC")
        .u("id", e.order_id.value)
        .u("match", e.match_id.value)
        .u("qty", e.quantity.value);
}
void write(LineWriter& w, const PublicOrderCanceled& e) {
    w.word("CANCEL")
        .u("id", e.order_id.value)
        .u("qty", e.canceled_quantity.value);
}
void write(LineWriter& w, const PublicOrderDeleted& e) {
    w.word("DELETE").u("id", e.order_id.value);
}
void write(LineWriter& w, const PublicOrderReplaced& e) {
    w.word("REPLACE")
        .u("old", e.old_order_id.value)
        .u("new", e.new_order_id.value)
        .i("px", e.price.value)
        .u("qty", e.quantity.value);
}
void write(LineWriter& w, const PublicTrade& e) {
    w.word("TRADE")
        .u("match", e.match_id.value)
        .i("px", e.price.value)
        .u("qty", e.quantity.value)
        .t("aggr", to_code(e.aggressor));
}
void write(LineWriter& w, const PublicCross& e) {
    w.word("CROSS").i("px", e.price.value).u("qty", e.quantity.value);
}

}  // namespace

void append_event(std::string& out, const VenueEventEnvelope& envelope) {
    out += '#';
    append_u64(out, envelope.sequence.value);
    LineWriter w{out};
    w.word(envelope.channel == EventChannel::PrivateOrder ? "PRV" : "PUB");
    std::visit([&w](const auto& event) { write(w, event); }, envelope.payload);
    out += '\n';
}

}  // namespace venue_core
