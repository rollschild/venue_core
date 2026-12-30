find_package(Catch2 3 REQUIRED)
include(Catch) # catch_discover_tests()

# The test infrastructure: the oracle, the model parser and the contract
# checkers. The tests and the fuzz target (fuzz/) use it. No Catch2 in it.
add_library(
    venue_core_testing
    STATIC
    oracle.cpp
    parser_model.cpp
    ledger.cpp
    public_feed_book.cpp
    stream_check.cpp
)
target_include_directories(
    venue_core_testing
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(venue_core_testing PUBLIC venue_core::venue_core)
venue_core_enable_warnings(venue_core_testing)

add_executable(
    venue_core_tests
    test_types.cpp
    test_messages.cpp
    test_engine.cpp
    test_golden.cpp
    test_parser.cpp
    test_canonical.cpp
    test_state.cpp
    test_lines.cpp
    test_replay.cpp
    test_contract.cpp
)
target_link_libraries(
    venue_core_tests
    PRIVATE venue_core_testing Catch2::Catch2WithMain
)
venue_core_enable_warnings(venue_core_tests)

# Register every TEST_CASE with CTest individually.
# A test that does not end fails after 60 s and does not stop the run.
catch_discover_tests(venue_core_tests PROPERTIES TIMEOUT 60)

# R6 and R7: venue_tools in new processes (cli_test.cmake).
add_test(
    NAME "cli: venue_tools in new processes"
    COMMAND
        ${CMAKE_COMMAND} -DTOOLS=$<TARGET_FILE:venue_tools>
        -DWORK=${CMAKE_CURRENT_BINARY_DIR}/cli -P
        ${CMAKE_CURRENT_SOURCE_DIR}/cli_test.cmake
)
set_tests_properties("cli: venue_tools in new processes" PROPERTIES TIMEOUT 60)
