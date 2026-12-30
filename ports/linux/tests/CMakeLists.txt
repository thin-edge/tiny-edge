# SPDX-License-Identifier: Apache-2.0

# Unit tests of the agent's parts and the port's library, and a smoke test
# of the daemon. None connects to a tenant.
function(tiny_edge_test name)
  add_executable(tiny-edge-test-${name} test_${name}.c)
  set_target_properties(tiny-edge-test-${name} PROPERTIES C_STANDARD 11)
  target_compile_options(tiny-edge-test-${name} PRIVATE ${_warnings})
  # The port's own headers (tedge_fw_state.h) and the client's generated
  # configuration, for <tedge/port/firmware.h>.
  target_include_directories(tiny-edge-test-${name} PRIVATE
    $<TARGET_PROPERTY:tedge,INCLUDE_DIRECTORIES>)
  target_link_libraries(tiny-edge-test-${name} PRIVATE tiny-edge-agent)
  add_test(NAME ${name} COMMAND tiny-edge-test-${name})
endfunction()

tiny_edge_test(config)
tiny_edge_test(line)
tiny_edge_test(fw_state)
tiny_edge_test(fw_cmd)
tiny_edge_test(log_tail)
tiny_edge_test(vitals)
tiny_edge_test(identity)
if(TEDGE_FIRMWARE_UPDATE)
  tiny_edge_test(fw_e2e)
  tiny_edge_test(fw_handler)
  # The download proxy, against a server in Python.
  add_executable(tiny-edge-test-fw_proxy test_fw_proxy.c)
  set_target_properties(tiny-edge-test-fw_proxy PROPERTIES C_STANDARD 11)
  target_compile_options(tiny-edge-test-fw_proxy PRIVATE ${_warnings})
  target_include_directories(tiny-edge-test-fw_proxy PRIVATE
    $<TARGET_PROPERTY:tedge,INCLUDE_DIRECTORIES>)
  target_link_libraries(tiny-edge-test-fw_proxy PRIVATE tiny-edge-agent)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME fw_proxy COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_fw_proxy.py
    $<TARGET_FILE:tiny-edge-test-fw_proxy>)
endif()
# The supported operations follow the features: on and off.
tiny_edge_test(features)
target_compile_definitions(tiny-edge-test-features PRIVATE
  EXPECT_FIRMWARE=$<BOOL:${TEDGE_FIRMWARE_UPDATE}>
  EXPECT_SHELL=$<BOOL:${TEDGE_SHELL_COMMAND}>
  EXPECT_LOG_UPLOAD=$<BOOL:${TEDGE_LOG_UPLOAD}>
  EXPECT_REMOTE_ACCESS=$<BOOL:${TEDGE_REMOTE_ACCESS}>)

# Remote access with as many sessions as this port allows: the POSIX port's
# test, with the Linux defaults.
if(TEDGE_REMOTE_ACCESS)
  add_executable(tiny-edge-test-remote_access
    ${TEDGE_ROOT}/ports/posix/tests/test_remote_access.c)
  set_target_properties(tiny-edge-test-remote_access PROPERTIES C_STANDARD 11)
  target_compile_options(tiny-edge-test-remote_access PRIVATE ${_warnings})
  target_include_directories(tiny-edge-test-remote_access PRIVATE
    $<TARGET_PROPERTY:tedge,INCLUDE_DIRECTORIES>)
  target_link_libraries(tiny-edge-test-remote_access PRIVATE tiny-edge-agent)
  add_test(NAME remote_access COMMAND tiny-edge-test-remote_access)
endif()

add_test(NAME smoke COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test_smoke.sh
  $<TARGET_FILE:tiny-edge>)
# The example A/B installer (examples/firmware/ab-dir).
add_test(NAME ab_update COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test_ab_update.sh
  ${CMAKE_CURRENT_SOURCE_DIR}/../examples/firmware/ab-dir)
# The example firmware handlers (examples/firmware/handler).
add_test(NAME fw_examples COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test_fw_examples.sh
  ${CMAKE_CURRENT_SOURCE_DIR}/../examples/firmware)
