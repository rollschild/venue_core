add_executable(venue_core_exe main.cpp)
set_target_properties(venue_core_exe PROPERTIES OUTPUT_NAME venue_core)
target_link_libraries(venue_core_exe PRIVATE venue_core::venue_core)
venue_core_enable_warnings(venue_core_exe)

install(TARGETS venue_core_exe)

# The command log tools (docs/DESIGN.md §3.2). `gen` uses the seeded command
# stream of the tests, thus the tests directory is on the include path.
add_executable(venue_tools venue_tools.cpp)
target_include_directories(venue_tools PRIVATE "${PROJECT_SOURCE_DIR}/tests")
target_link_libraries(venue_tools PRIVATE venue_core::venue_core)
venue_core_enable_warnings(venue_tools)
