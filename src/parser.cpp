#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <variant>
#include <venue_core/canonical.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/parser.hpp>

#include "venue_core/types.hpp"

namespace venue_core {
namespace {

class LineReader {
   public:
    explicit LineReader(std::string_view line) noexcept : line_(line) {}

    [[nodiscard]] char type() noexcept {
        constexpr std::string_view types{"NCDRU"};
        const auto f = next_field();
        if (!f) {
            return '\0';
        }
        if (f->size() != 1 or !types.contains(f->front())) {
            // front() behaves identically to `.at(0)` except for empty string.
            // front() has no bounds checking with `std::out_of_range` exception
            // like what `.at(0)` does
            fail(ParseErrc::UnknownType, field_col_);
            return '\0';
        }

        // lvalue-to-rvalue-conversion
        return f->front();
    }

    [[nodiscard]] std::uint64_t u64() noexcept {
        return integer<std::uint64_t>();
    }

    [[nodiscard]] std::int64_t i64() noexcept {
        return integer<std::int64_t>();
    }
    [[nodiscard]] Side side() noexcept {
        const auto f = next_field();
        if (!f) {
            // error already set inside `next_field`
            return Side{};
        }
        if (*f != "B" and *f != "S") {
            fail(ParseErrc::BadSide, field_col_);
        }

        return *f == "B" ? Side::Buy : Side::Sell;
    }
    [[nodiscard]] TimeInForce tif() noexcept {
        const auto f = next_field();
        if (!f) {
            return TimeInForce{};
        }
        if (*f != "GTC" and *f != "IOC") {
            fail(ParseErrc::BadTif, field_col_);
        }

        return *f == "GTC" ? TimeInForce::Gtc : TimeInForce::Ioc;
    }

    // post-reading check after the last field
    void finish() noexcept {
        if (error()) {
            return;
        }
        if (!field_pending_) {
            return;
        }

        fail(ParseErrc::TrailingCharacters, pos_ - 1);
    }

    [[nodiscard]] const std::optional<ParseError>& error() const noexcept {
        return error_;
    }

   private:
    /**
     *  The only function that writes pos_, field_pending_ and field_col_
     */
    [[nodiscard]] std::optional<std::string_view> next_field() noexcept {
        if (error()) {
            return std::nullopt;
        }
        if (!field_pending_) {
            fail(ParseErrc::MissingField, line_.size());
            return std::nullopt;
        }

        const auto comma_pos = line_.find(',', pos_);
        if (comma_pos != std::string::npos) {
            // ","
            const auto f = line_.substr(pos_, comma_pos - pos_);
            field_col_ = pos_;
            pos_ = comma_pos + 1;
            field_pending_ = true;
            return f;
        }

        const auto f = line_.substr(pos_, line_.size() - pos_);
        field_col_ = pos_;
        pos_ = line_.size();
        field_pending_ = false;

        return f;
    }

    /**
     * u64 and i64
     */
    template <class Int>
    [[nodiscard]] Int integer() noexcept {
        const auto f = next_field();
        if (!f) {
            return Int{};
        }
        const auto col = field_col_;

        auto body = *f;
        if constexpr (std::is_signed_v<Int>) {
            if (body.starts_with('-')) {
                // skip "-"
                body = body.substr(1);
                if (body == "0") {
                    fail(ParseErrc::BadInteger, col);
                }
            }
        }
        if (body.size() > 1 and body[0] == '0') {
            fail(ParseErrc::BadInteger, col);
        }

        Int num{};
        const char* const first = std::to_address((*f).begin());
        const char* const last = std::to_address((*f).end());
        const auto [ptr, ec] = std::from_chars(first, last, num);
        const bool consumed_all = (ptr == last);
        if (ec == std::errc::invalid_argument) {
            fail(ParseErrc::BadInteger, col);
        }
        if (!consumed_all) {
            fail(ParseErrc::BadInteger, col);
        }
        if (ec == std::errc::result_out_of_range) {
            fail(ParseErrc::IntegerOutOfRange, col);
        }

        return num;
    }

    void fail(ParseErrc code, std::size_t column) noexcept {
        if (error()) {
            return;
        }

        error_ = ParseError{.code = code,
                            .column = static_cast<std::uint32_t>(column)};
    }

    std::string_view line_;
    std::size_t pos_{0};  // start pos of next field
    std::optional<ParseError> error_;
    bool field_pending_{true};
    std::size_t field_col_{0};  // where last read starts
};

SubmitLimit read_submit(LineReader& r) noexcept {
    return SubmitLimit{.command_sequence = CommandSequence{r.u64()},
                       .order_id = OrderId{r.u64()},
                       .side = r.side(),
                       .limit_price = Price{r.i64()},
                       .quantity = Quantity{r.u64()},
                       .tif = r.tif()};
}
Cancel read_cancel(LineReader& r) noexcept {
    return Cancel{.command_sequence = CommandSequence{r.u64()},
                  .order_id = OrderId{r.u64()}};
}
Reduce read_reduce(LineReader& r) noexcept {
    return Reduce{.command_sequence = CommandSequence{r.u64()},
                  .order_id = OrderId{r.u64()},
                  .new_total_quantity = Quantity{r.u64()}};
}
Replace read_replace(LineReader& r) noexcept {
    return Replace{.command_sequence = CommandSequence{r.u64()},
                   .old_order_id = OrderId{r.u64()},
                   .new_order_id = OrderId{r.u64()},
                   .new_price = Price{r.i64()},
                   .new_total_quantity = Quantity{r.u64()},
                   .tif = r.tif()};
}
Uncross read_uncross(LineReader& r) noexcept {
    return Uncross{
        .command_sequence = CommandSequence{r.u64()},
        .reference_price = Price{r.i64()},
    };
}

}  // namespace

std::string_view to_string(ParseErrc code) noexcept {
    switch (code) {
        case ParseErrc::EmptyLine:
            return "empty_line";
        case ParseErrc::UnknownType:
            return "unknown_type";
        case ParseErrc::MissingField:
            return "missing_field";
        case ParseErrc::BadInteger:
            return "bad_integer";
        case ParseErrc::IntegerOutOfRange:
            return "integer_out_of_range";
        case ParseErrc::BadSide:
            return "bad_side";
        case ParseErrc::BadTif:
            return "bad_tif";
        case ParseErrc::TrailingCharacters:
            return "trailing_characters";
    }
    return "unknown_parse_error";
}

std::expected<VenueCommand, ParseError> parse_command(
    std::string_view line) noexcept {
    // SPEC §8.1, D11: remove the '\r' of a "\r\n" line end
    if (line.ends_with('\r')) {
        line.remove_suffix(1);
    }

    // 1. An empty line: empty_line at column 0.
    if (line.empty()) {
        return std::unexpected(ParseError{.code = ParseErrc::EmptyLine});
    }
    // 2. LineReader r{line}; switch on r.type(): call the read_ function
    //    of that type.
    LineReader r{line};
    VenueCommand command;
    switch (r.type()) {
        case 'N':
            command = read_submit(r);
            break;
        case 'C':
            command = read_cancel(r);
            break;
        case 'D':
            command = read_reduce(r);
            break;
        case 'R':
            command = read_replace(r);
            break;
        case 'U':
            command = read_uncross(r);
            break;
        default:
            break;
    }
    // 3. r.finish().
    r.finish();
    // 4. If r.error() holds an error, return it. Else return the command.
    const auto& err = r.error();
    if (err) {
        return std::unexpected(*err);
    }
    return command;
}

namespace {

// One overload for each command type (SPEC §8.1).
void format(std::string& out, const SubmitLimit& c) {
    out += "N,";
    append_u64(out, c.command_sequence.value);
    out += ',';
    append_u64(out, c.order_id.value);
    out += ',';
    out += to_code(c.side);
    out += ',';
    append_i64(out, c.limit_price.value);
    out += ',';
    append_u64(out, c.quantity.value);
    out += ',';
    out += to_code(c.tif);
}
void format(std::string& out, const Cancel& c) {
    out += "C,";
    append_u64(out, c.command_sequence.value);
    out += ',';
    append_u64(out, c.order_id.value);
}
void format(std::string& out, const Reduce& c) {
    out += "D,";
    append_u64(out, c.command_sequence.value);
    out += ',';
    append_u64(out, c.order_id.value);
    out += ',';
    append_u64(out, c.new_total_quantity.value);
}
void format(std::string& out, const Replace& c) {
    out += "R,";
    append_u64(out, c.command_sequence.value);
    out += ',';
    append_u64(out, c.old_order_id.value);
    out += ',';
    append_u64(out, c.new_order_id.value);
    out += ',';
    append_i64(out, c.new_price.value);
    out += ',';
    append_u64(out, c.new_total_quantity.value);
    out += ',';
    out += to_code(c.tif);
}
void format(std::string& out, const Uncross& c) {
    out += "U,";
    append_u64(out, c.command_sequence.value);
    out += ',';
    append_i64(out, c.reference_price.value);
}

}  // namespace

void format_command(std::string& out, const VenueCommand& command) {
    std::visit([&out](const auto& c) { format(out, c); }, command);
}

}  // namespace venue_core
