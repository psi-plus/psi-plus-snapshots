# Query a Qt installation using its own qmake, not an arbitrary qmake on PATH.
function(qca_query_qt_path qmake property output)
  execute_process(
    COMMAND "${qmake}" -query "${property}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE path
    ERROR_VARIABLE diagnostic
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)
  if(NOT "${result}" STREQUAL "0" OR "${path}" STREQUAL "" OR "${path}" STREQUAL "**Unknown**")
    message(FATAL_ERROR "qmake -query ${property} failed (${result}): ${diagnostic}")
  endif()

  # A POSIX-hosted MinGW build may need POSIX paths. Native Windows CMake
  # accepts the drive-qualified paths from qmake; converting them with
  # cygpath -u there would make them relative to MSYS's private mount table.
  if(MINGW AND CMAKE_HOST_SYSTEM_NAME MATCHES "^(MSYS|CYGWIN)$")
    find_program(QCA_CYGPATH_EXECUTABLE NAMES cygpath REQUIRED)
    execute_process(
      COMMAND "${QCA_CYGPATH_EXECUTABLE}" -u "${path}"
      RESULT_VARIABLE result
      OUTPUT_VARIABLE converted
      ERROR_VARIABLE diagnostic
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_STRIP_TRAILING_WHITESPACE)
    if(NOT "${result}" STREQUAL "0" OR "${converted}" STREQUAL "")
      message(FATAL_ERROR "cygpath failed for ${property} (${result}): ${diagnostic}")
    endif()
    set(path "${converted}")
  endif()
  set(${output} "${path}" PARENT_SCOPE)
endfunction()

macro(setup_qt_dirs)
  if(BUILD_WITH_QT6)
    get_target_property(QMAKE_EXECUTABLE Qt6::qmake LOCATION)
  else()
    get_target_property(QMAKE_EXECUTABLE ${Qt5Core_QMAKE_EXECUTABLE} LOCATION)
  endif()
  qca_query_qt_path("${QMAKE_EXECUTABLE}" QT_INSTALL_LIBS QT_LIBRARY_DIR)
  qca_query_qt_path("${QMAKE_EXECUTABLE}" QT_INSTALL_PREFIX QT_PREFIX_DIR)
  qca_query_qt_path("${QMAKE_EXECUTABLE}" QT_INSTALL_PLUGINS QT_PLUGINS_DIR)
  qca_query_qt_path("${QMAKE_EXECUTABLE}" QT_INSTALL_BINS QT_BINARY_DIR)
  qca_query_qt_path("${QMAKE_EXECUTABLE}" QT_INSTALL_HEADERS QT_HEADERS_DIR)
  qca_query_qt_path("${QMAKE_EXECUTABLE}" QT_INSTALL_DOCS QT_DOC_DIR)
  qca_query_qt_path("${QMAKE_EXECUTABLE}" QT_INSTALL_DATA QT_DATA_DIR)
  qca_query_qt_path("${QMAKE_EXECUTABLE}" QT_HOST_DATA QT_ARCHDATA_DIR)
  set(QT_MKSPECS_DIR "${QT_ARCHDATA_DIR}/mkspecs")
endmacro()

macro(set_enabled_plugin PLUGIN ENABLED)
  # To nice looks
  if(ENABLED)
    set(ENABLED "on")
  else()
    set(ENABLED "off")
  endif()
  set(WITH_${PLUGIN}_PLUGIN_INTERNAL ${ENABLED} CACHE INTERNAL "")
endmacro(set_enabled_plugin)

macro(enable_plugin PLUGIN)
  set_enabled_plugin(${PLUGIN} "on")
endmacro(enable_plugin)

macro(disable_plugin PLUGIN)
  set_enabled_plugin(${PLUGIN} "off")
endmacro(disable_plugin)

# it used to build examples and tools
macro(target_link_qca_libraries TARGET)
  # Link with QCA library
  target_link_libraries(${TARGET} ${QCA_LIB_NAME})

  # Statically link with all enabled QCA plugins
  if(STATIC_PLUGINS)
    target_link_libraries(${TARGET} ${QT_QTCORE_LIB_DEPENDENCIES})
    foreach(PLUGIN IN LISTS PLUGINS)
      # Check plugin for enabled
      if(WITH_${PLUGIN}_PLUGIN_INTERNAL)
        target_link_libraries(${TARGET} qca-${PLUGIN})
      endif()
    endforeach(PLUGIN)
  endif()
endmacro(target_link_qca_libraries)

# it used to build unittests
macro(target_link_qca_test_libraries TARGET)
  target_link_qca_libraries(${TARGET})
  target_link_libraries(${TARGET} Qt${QT_MAJOR_VERSION}::Test)
endmacro(target_link_qca_test_libraries)

# it used to build unittests
macro(add_qca_test TARGET DESCRIPTION)
  add_test(NAME "${DESCRIPTION}"
           WORKING_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
           COMMAND "${TARGET}")
  set_tests_properties("${DESCRIPTION}" PROPERTIES
                       ENVIRONMENT "QCA_PLUGIN_PATH=${CMAKE_BINARY_DIR}/lib/${QCA_LIB_NAME}")
endmacro(add_qca_test)

macro(install_pdb TARGET INSTALL_PATH)
  if(MSVC AND BUILD_SHARED_LIBS)
    install(FILES $<TARGET_PDB_FILE:${TARGET}> DESTINATION ${INSTALL_PATH} CONFIGURATIONS Debug)
    install(FILES $<TARGET_PDB_FILE:${TARGET}> DESTINATION ${INSTALL_PATH} CONFIGURATIONS RelWithDebInfo)
  endif()
endmacro(install_pdb)

macro(normalize_path PATH)
  get_filename_component(${PATH} "${${PATH}}" ABSOLUTE)
  # Strip trailing slashes
  string(REGEX REPLACE "/+$" "" PATH ${PATH})
endmacro()
