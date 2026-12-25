cmake_minimum_required(VERSION 3.19)

# The fixture binary must be executable even if its full path contains spaces.
set(fixture_dir "${TEST_BINARY_DIR}/qmake with spaces")
file(MAKE_DIRECTORY "${fixture_dir}")
file(COPY "${TEST_QMAKE}" DESTINATION "${fixture_dir}")
get_filename_component(qmake_name "${TEST_QMAKE}" NAME)
set(qmake "${fixture_dir}/${qmake_name}")

function(configure_fixture name qt6 executable)
  execute_process(
    COMMAND "${CMAKE_COMMAND}"
      -S "${CMAKE_CURRENT_LIST_DIR}/qt-install-paths"
      -B "${TEST_BINARY_DIR}/${name}"
      -G "${TEST_GENERATOR}"
      "-DCMAKE_MAKE_PROGRAM=${TEST_MAKE_PROGRAM}"
      "-DQCA_SOURCE_DIR=${QCA_SOURCE_DIR}"
      "-DTEST_QMAKE=${executable}"
      "-DBUILD_WITH_QT6=${qt6}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
  set(configure_result "${result}" PARENT_SCOPE)
  set(configure_log "${output}\n${error}" PARENT_SCOPE)
endfunction()

unset(ENV{QCA_TEST_QMAKE_FAIL})
foreach(qt6 ON OFF)
  configure_fixture("qt-${qt6}" "${qt6}" "${qmake}")
  if(NOT "${configure_result}" STREQUAL "0")
    message(FATAL_ERROR "Qt ${qt6} path query failed:\n${configure_log}")
  endif()
endforeach()

set(ENV{QCA_TEST_QMAKE_FAIL} 1)
configure_fixture(failed-query ON "${qmake}")
unset(ENV{QCA_TEST_QMAKE_FAIL})
if("${configure_result}" STREQUAL "0" OR NOT configure_log MATCHES "QT_INSTALL_PREFIX failed \\(7\\)")
  message(FATAL_ERROR "Expected the failed qmake query to abort configuration:\n${configure_log}")
endif()

configure_fixture(missing-qmake ON "${fixture_dir}/not-a-qmake")
if("${configure_result}" STREQUAL "0" OR NOT configure_log MATCHES "QT_INSTALL_LIBS failed")
  message(FATAL_ERROR "Expected missing qmake to abort configuration:\n${configure_log}")
endif()
