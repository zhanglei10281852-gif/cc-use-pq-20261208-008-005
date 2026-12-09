file(MAKE_DIRECTORY "${WORK}")
function(command_ok)
  execute_process(COMMAND "${TOOL}" ${ARGN}
                  RESULT_VARIABLE code OUTPUT_VARIABLE output ERROR_VARIABLE log)
  if(NOT code EQUAL 0)
    message(FATAL_ERROR "CLI ${ARGN} failed: ${code} ${log}")
  endif()
  set(last_output "${output}" PARENT_SCOPE)
  set(last_log "${log}" PARENT_SCOPE)
endfunction()

file(WRITE "${WORK}/switch.plate"
"grid 8 8 .4 .4 .02
initial 25
substrate 120 2400000
clock .05 .2 .9 1e-11 200
probe mid .1 .1 .3 .3 25.6
phase 0
side west film 20 300
side east film 30 200
load a .05 .05 .35 .2 200
load b .05 .25 .2 .35 80
phase .4
side west film 20 300
side east film 30 200
load a .05 .05 .35 .2 260
load b .05 .25 .2 .35 80
phase .8
side west film 20 300
side east film 30 200
load a .05 .05 .35 .2 140
load b .05 .25 .2 .35 60
")
file(WRITE "${WORK}/switch_edit.plate"
"grid 8 8 .4 .4 .02
initial 25
substrate 120 2400000
clock .05 .2 .9 1e-11 200
probe mid .1 .1 .3 .3 25.6
phase 0
side west film 20 300
side east film 30 200
load a .05 .05 .35 .2 200
load b .05 .25 .2 .35 80
phase .4
side west film 20 300
side east film 30 200
load a .05 .05 .35 .2 260
load b .05 .25 .2 .35 95
phase .8
side west film 20 300
side east film 30 200
load a .05 .05 .35 .2 180
load b .05 .25 .2 .35 60
")

# A checkpoint sitting exactly on a phase switch.
command_ok(run "${WORK}/switch.plate" --frames 2 --csv "${WORK}/switch_pre.csv"
           --checkpoint "${WORK}/switch.chk")
if(NOT last_log MATCHES "second 0.4")
  message(FATAL_ERROR "checkpoint is not on the phase switch: ${last_log}")
endif()

# Rewriting already integrated watts is refused even though the total planned
# joules still matches (200+140 becomes 220+120 across all phases), and
# checkpoint bytes stay fixed.
file(READ "${WORK}/switch.plate" original)
string(REPLACE "load a .05 .05 .35 .2 200" "load a .05 .05 .35 .2 220" bad1 "${original}")
string(REPLACE "load a .05 .05 .35 .2 140" "load a .05 .05 .35 .2 120" bad2 "${bad1}")
file(WRITE "${WORK}/switch_bad.plate" "${bad2}")
file(READ "${WORK}/switch.chk" switch_before)
execute_process(COMMAND "${TOOL}" amend "${WORK}/switch.plate" "${WORK}/switch.chk"
                        "${WORK}/switch_bad.plate" --at .4
                RESULT_VARIABLE bad_code ERROR_VARIABLE bad_log)
if(bad_code EQUAL 0 OR NOT bad_log MATCHES "accepted loads")
  message(FATAL_ERROR "amend accepted a rewritten prefix: ${bad_log}")
endif()
file(READ "${WORK}/switch.chk" switch_after)
if(NOT switch_before STREQUAL switch_after)
  message(FATAL_ERROR "rejected amendment altered checkpoint bytes")
endif()

# An amendment dated before the checkpoint would re-solve accepted steps.
execute_process(COMMAND "${TOOL}" amend "${WORK}/switch.plate" "${WORK}/switch.chk"
                        "${WORK}/switch_edit.plate" --at .2
                RESULT_VARIABLE early_code ERROR_VARIABLE early_log)
if(early_code EQUAL 0 OR NOT early_log MATCHES "rewrite an accepted time step")
  message(FATAL_ERROR "amend accepted an earlier continuation time: ${early_log}")
endif()

command_ok(amend "${WORK}/switch.plate" "${WORK}/switch.chk" "${WORK}/switch_edit.plate" --at .4)
if(NOT last_log MATCHES "amended_at 0.4 frame 2")
  message(FATAL_ERROR "amendment was not reported: ${last_log}")
endif()
command_ok(verify "${WORK}/switch_edit.plate" "${WORK}/switch.chk")
command_ok(run "${WORK}/switch_edit.plate" --resume "${WORK}/switch.chk"
           --csv "${WORK}/switch_post.csv" --field "${WORK}/switch_field.csv")
file(STRINGS "${WORK}/switch_post.csv" post)
list(GET post 0 provenance)
if(NOT provenance MATCHES "amended_at 0.4 frame 2")
  message(FATAL_ERROR "continued CSV lost its amendment provenance: ${provenance}")
endif()
list(REMOVE_AT post 0)
# Every CSV carries its own header; the concatenation keeps a single one.
list(REMOVE_AT post 0)

# Concatenating the reported prefix with the continued tail must equal a
# from-zero run of the same combined case; the prefix was not re-solved.
command_ok(run "${WORK}/switch_edit.plate" --csv "${WORK}/zero.csv")
# The continued suffix does not repeat the resume row, so splice the table
# bodies directly. The from-zero export's leading provenance comment is
# dropped before comparing.
file(STRINGS "${WORK}/switch_pre.csv" joined)
list(APPEND joined ${post})
# The from-zero export carries provenance in a leading comment line and the
# continued suffix does not repeat the resume row, so compare the table body.
file(STRINGS "${WORK}/zero.csv" zero)
list(LENGTH zero zero_count)
if(NOT zero_count GREATER 0)
  message(FATAL_ERROR "from-zero export is empty")
endif()
list(GET zero 0 comment)
if(NOT comment MATCHES "^# case ")
  message(FATAL_ERROR "from-zero export lost its provenance header")
endif()
list(REMOVE_AT zero 0)
list(LENGTH zero zero_count)
list(LENGTH joined joined_count)
if(NOT zero_count EQUAL joined_count)
  message(FATAL_ERROR "continued CSV has ${joined_count} rows, from-zero has ${zero_count}")
endif()
math(EXPR last "${zero_count} - 1")
foreach(index RANGE 0 ${last})
  list(GET zero ${index} zero_row)
  list(GET joined ${index} joined_row)
  if(NOT zero_row STREQUAL joined_row)
    message(FATAL_ERROR "continued report ${index} differs from from-zero run: ${zero_row} vs ${joined_row}")
  endif()
endforeach()
message(STATUS "continued reports match the from-zero combined case at the switch")
