# OPT J2: no test case falls out of the tiers. The CTest entries of a sharded test executable (ENTRIES: their arguments, as
# pq_add_test registers them, separated by |) together with the suites that run on request (perf, shelved) must hold exactly
# as many cases as the executable has. Nothing is run: doctest only counts.
#   cmake -DEXE=<test executable> "-DENTRIES=<arguments>|<arguments>..." -P test_tiers.cmake
foreach(v EXE ENTRIES)
  if(NOT DEFINED ${v})
    message(FATAL_ERROR "test_tiers.cmake: -D${v}=... is required")
  endif()
endforeach()

function(count_cases out)
  execute_process(COMMAND "${EXE}" --count ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE text ERROR_VARIABLE text TIMEOUT 60)
  if(NOT rc STREQUAL "0" OR NOT text MATCHES "test cases passing the current filters: ([0-9]+)")
    message(FATAL_ERROR "${EXE} --count ${ARGN}: exit ${rc}\n${text}")
  endif()
  set(${out} ${CMAKE_MATCH_1} PARENT_SCOPE)
endfunction()

count_cases(all)
string(REPLACE "|" ";" entries "${ENTRIES}")
list(APPEND entries --test-suite=perf --test-suite=shelved)
set(sum 0)
foreach(entry IN LISTS entries)
  string(REPLACE " " ";" args "${entry}")
  count_cases(n ${args})
  message(STATUS "${n}: ${entry}")
  math(EXPR sum "${sum} + ${n}")
endforeach()
if(all EQUAL 0 OR NOT sum EQUAL all)
  message(FATAL_ERROR "the entries hold ${sum} test cases, the executable has ${all}")
endif()
message(STATUS "the entries hold all ${all} test cases")
