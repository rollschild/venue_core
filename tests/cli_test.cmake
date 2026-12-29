# R6 and R7: run venue_tools in new processes (docs/DESIGN.md §3.5).
# R6: gen and replay give the same bytes in two processes, and the pinned
# line of test_replay.cpp. R7: the exit codes and the messages. R9: a
# write error gives exit code 1 (R-096).
# Run: cmake -DTOOLS=<venue_tools> -DWORK=<dir> -P cli_test.cmake

set(golden
    "commands=10000 events=30325 event_digest=99f3b4b97d08a68a state_digest=6757c3532a59827f\n"
)
set(usage
    "Usage:\n  venue_tools gen <seed> <count>\n  venue_tools replay <file>\n  venue_tools replay <file> --text <events_file> <state_file>\n"
)

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

# Run venue_tools with the arguments. Stop the test if the exit code, stdout
# or stderr is not as expected.
function(expect label code out err)
    execute_process(
        COMMAND "${TOOLS}" ${ARGN}
        RESULT_VARIABLE actual_code
        OUTPUT_VARIABLE actual_out
        ERROR_VARIABLE actual_err
    )
    if(NOT actual_code STREQUAL code)
        message(
            FATAL_ERROR
            "${label}: exit code ${actual_code}, expected ${code}"
        )
    endif()
    if(NOT actual_out STREQUAL out)
        message(
            FATAL_ERROR
            "${label}: stdout\n[${actual_out}]\nexpected\n[${out}]"
        )
    endif()
    if(NOT actual_err STREQUAL err)
        message(
            FATAL_ERROR
            "${label}: stderr\n[${actual_err}]\nexpected\n[${err}]"
        )
    endif()
endfunction()

function(gen seed count path)
    execute_process(
        COMMAND "${TOOLS}" gen ${seed} ${count}
        RESULT_VARIABLE code
        OUTPUT_FILE "${path}"
    )
    if(NOT code STREQUAL "0")
        message(FATAL_ERROR "gen ${seed} ${count}: exit code ${code}")
    endif()
endfunction()

# ---- R6: two processes give the same bytes.
gen(42 10000 "${WORK}/a.log")
gen(42 10000 "${WORK}/b.log")
file(SHA256 "${WORK}/a.log" hash_a)
file(SHA256 "${WORK}/b.log" hash_b)
if(NOT hash_a STREQUAL hash_b)
    message(FATAL_ERROR "gen 42 10000 gives different logs in two processes")
endif()
expect("replay, process 1" 0 "${golden}" "" replay "${WORK}/a.log")
expect("replay, process 2" 0 "${golden}" "" replay "${WORK}/b.log")
expect("replay --text" 0 "${golden}" ""
       replay "${WORK}/a.log" --text "${WORK}/events.txt" "${WORK}/state.txt"
)
file(READ "${WORK}/state.txt" state_text)
if(NOT state_text MATCHES "^venue_core.state v1\n")
    message(FATAL_ERROR "replay --text: the state file has no state header")
endif()
file(SIZE "${WORK}/events.txt" events_size)
if(events_size EQUAL 0)
    message(FATAL_ERROR "replay --text: the events file is empty")
endif()

# ---- R7: exit codes and messages.
expect("no arguments" 1 "" "${usage}")
expect("an unknown command" 1 "" "${usage}" check "${WORK}/a.log")
expect("a bad seed" 1 "" "${usage}" gen 4x 10)
expect("a negative count" 1 "" "${usage}" gen 42 -1)
expect("replay without a file" 1 "" "${usage}" replay)
expect("--text without the state file" 1 "" "${usage}"
       replay "${WORK}/a.log" --text "${WORK}/events.txt"
)
expect("a missing file" 1 ""
       "venue_tools: cannot read the file ${WORK}/missing.log\n"
       replay "${WORK}/missing.log"
)
file(WRITE "${WORK}/bad.log" "N,1,1,B,100,5,GTC\n\nN,2,2,B,100,5,GTC\n")
expect("an empty line" 2 "" "venue_tools: line 2, column 0: empty_line\n"
       replay "${WORK}/bad.log"
)
file(WRITE "${WORK}/bad_int.log" "N,1,1,B,100,5,GTC\nC,2x,1\n")
expect("a bad integer" 2 "" "venue_tools: line 2, column 2: bad_integer\n"
       replay "${WORK}/bad_int.log"
)
expect("an unwritable text file" 1 ""
       "venue_tools: cannot write the file ${WORK}/no_dir/events.txt\n"
       replay "${WORK}/a.log" --text "${WORK}/no_dir/events.txt" "${WORK}/state.txt"
)

# ---- R9: a write error gives exit code 1, also if the bytes stay in a
# buffer until the close (R-096). /dev/full accepts the open and fails each
# write.
if(EXISTS /dev/full)
    expect("--text to a full disk" 1 ""
           "venue_tools: cannot write the file /dev/full\n"
           replay "${WORK}/a.log" --text /dev/full "${WORK}/state.txt"
    )
    expect("--text state to a full disk" 1 ""
           "venue_tools: cannot write the file /dev/full\n"
           replay "${WORK}/a.log" --text "${WORK}/events.txt" /dev/full
    )
    foreach(args "replay;${WORK}/a.log" "gen;1;20" "gen;1;100000")
        execute_process(
            COMMAND "${TOOLS}" ${args}
            RESULT_VARIABLE code
            OUTPUT_FILE /dev/full
            ERROR_VARIABLE err
        )
        if(
            NOT code STREQUAL "1"
            OR NOT err STREQUAL "venue_tools: cannot write to stdout\n"
        )
            message(
                FATAL_ERROR
                "${args} to a full disk: exit code ${code}, stderr [${err}]"
            )
        endif()
    endforeach()
endif()
