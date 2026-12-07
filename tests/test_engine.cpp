// Engine tests. The Ph3 test step adds the cases (docs/DESIGN.md §1.6).
#include <venue_core/engine.hpp>
#include <venue_core/id_maps.hpp>
#include <venue_core/side_books.hpp>
#include <venue_core/types.hpp>

// Compile each member function now, also the functions that no test calls.
template class venue_core::MapSideBook<venue_core::Side::Buy>;
template class venue_core::MapSideBook<venue_core::Side::Sell>;
template class venue_core::Engine<venue_core::MapSideBook>;
template class venue_core::StdIdMap<int>;
