// Engine tests. The golden tests in test_golden.cpp run on each engine. This
// file has the tests of the engine parts (docs/DESIGN.md §1.6, §2).
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <venue_core/engine.hpp>
#include <venue_core/id_maps.hpp>
#include <venue_core/side_books.hpp>
#include <venue_core/types.hpp>

// Compile each member function now, also the functions that no test calls.
template class venue_core::MapSideBook<venue_core::Side::Buy>;
template class venue_core::MapSideBook<venue_core::Side::Sell>;
template class venue_core::Engine<venue_core::MapSideBook>;
template class venue_core::StdIdMap<int>;

using namespace venue_core;

namespace {

// The value of entry `id` is 10 times `id`. Thus a wrong entry is easy to see.
int value_of(std::uint64_t id) { return static_cast<int>(id) * 10; }

}  // namespace

TEST_CASE("id map: no rehash inside the reserve", "[id_map]") {
    // reserve(n) makes room for n entries. A rehash before n entries is a
    // latency spike that the reserve must prevent.
    StdIdMap<int> map;
    map.reserve(64);
    for (std::uint64_t id = 1; id <= 64; ++id) {
        map.emplace(OrderId{id}, value_of(id));
    }
    CHECK(map.size() == 64);
    CHECK(map.rehashes() == 0);
}

TEST_CASE("id map: rehashes are counted and entries stay correct", "[id_map]") {
    // 1000 entries into a reserve of 4: the map rehashes many times.
    // After that, each entry must have its own value.
    StdIdMap<int> map;
    map.reserve(4);
    for (std::uint64_t id = 1; id <= 1000; ++id) {
        map.emplace(OrderId{id}, value_of(id));
    }
    CHECK(map.size() == 1000);
    CHECK(map.rehashes() >= 3);

    std::uint64_t found = 0;
    for (std::uint64_t id = 1; id <= 1000; ++id) {
        const auto it = map.find(OrderId{id});
        if (it != map.end() and it->second == value_of(id)) {
            ++found;
        }
    }
    CHECK(found == 1000);
    CHECK(map.find(OrderId{1001}) == map.end());
}

TEST_CASE("id map: erase removes one entry only", "[id_map]") {
    StdIdMap<int> map;
    map.reserve(8);
    for (std::uint64_t id = 1; id <= 3; ++id) {
        map.emplace(OrderId{id}, value_of(id));
    }
    map.erase(map.find(OrderId{2}));
    CHECK(map.size() == 2);
    CHECK(map.find(OrderId{2}) == map.end());
    REQUIRE(map.find(OrderId{1}) != map.end());
    REQUIRE(map.find(OrderId{3}) != map.end());
    CHECK(map.find(OrderId{1})->second == value_of(1));
    CHECK(map.find(OrderId{3})->second == value_of(3));
}

TEST_CASE("id map: an erased ID can go in again", "[id_map]") {
    // The map keeps no record of an erased ID. The engine's used-ID set does.
    StdIdMap<int> map;
    map.reserve(8);
    map.emplace(OrderId{2}, value_of(2));
    map.erase(map.find(OrderId{2}));
    map.emplace(OrderId{2}, value_of(2));
    CHECK(map.size() == 1);
    REQUIRE(map.find(OrderId{2}) != map.end());
    CHECK(map.find(OrderId{2})->second == value_of(2));
}
