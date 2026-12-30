# The fuzz target (docs/DESIGN.md §5).
#   fuzz_seed            each build: writes the seed corpus (make_corpus.py)
#   fuzz_corpus_replay   each build: runs each corpus file one time (a ctest)
#   fuzz_venue           the fuzz preset only: libFuzzer, ASan and UBSan
#   fuzz-run             the fuzz preset only: 60 s of fuzzing (Ph6 exit)

set(VENUE_CORPUS "${PROJECT_SOURCE_DIR}/corpus/venue")

# The seed corpus is not in git: tools/make_corpus.py writes it at build time,
# byte for byte (F32). A new run first removes the old seeds.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(seed_dir "${CMAKE_CURRENT_BINARY_DIR}/seed")
set(seed_stamp "${CMAKE_CURRENT_BINARY_DIR}/seed.stamp")
add_custom_command(
    OUTPUT "${seed_stamp}"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${seed_dir}"
    COMMAND
        Python3::Interpreter "${PROJECT_SOURCE_DIR}/tools/make_corpus.py"
        --tools $<TARGET_FILE:venue_tools> --out "${seed_dir}"
    COMMAND ${CMAKE_COMMAND} -E touch "${seed_stamp}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/make_corpus.py" venue_tools
    COMMENT "Write the fuzz seed corpus"
    VERBATIM
)
add_custom_target(fuzz_seed ALL DEPENDS "${seed_stamp}")

add_executable(fuzz_corpus_replay fuzz_venue.cpp corpus_main.cpp)
target_link_libraries(fuzz_corpus_replay PRIVATE venue_core_testing)
venue_core_enable_warnings(fuzz_corpus_replay)

add_test(
    NAME "fuzz: corpus replay"
    COMMAND fuzz_corpus_replay "${seed_dir}" "${VENUE_CORPUS}/regress"
)
set_tests_properties("fuzz: corpus replay" PROPERTIES TIMEOUT 60)

option(VENUE_FUZZ "Build the libFuzzer target (Clang only)" OFF)
if(VENUE_FUZZ)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "VENUE_FUZZ needs Clang (libFuzzer)")
    endif()
    add_executable(fuzz_venue fuzz_venue.cpp)
    target_link_libraries(fuzz_venue PRIVATE venue_core_testing)
    target_link_options(fuzz_venue PRIVATE -fsanitize=fuzzer)
    venue_core_enable_warnings(fuzz_venue)

    # libFuzzer writes new inputs into the first directory. Thus the work
    # directory comes first, and the seed and regress directories stay the same.
    set(work "${CMAKE_CURRENT_BINARY_DIR}/work")
    add_custom_target(
        fuzz-run
        COMMAND ${CMAKE_COMMAND} -E make_directory "${work}"
        COMMAND
            fuzz_venue "${work}" "${seed_dir}" "${VENUE_CORPUS}/regress"
            "-dict=${CMAKE_CURRENT_SOURCE_DIR}/venue.dict" -max_len=4096
            -max_total_time=60 -print_final_stats=1
            "-artifact_prefix=${CMAKE_CURRENT_BINARY_DIR}/crash-"
        USES_TERMINAL
        VERBATIM
    )
    add_dependencies(fuzz-run fuzz_seed)
endif()
