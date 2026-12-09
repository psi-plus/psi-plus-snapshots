if(WITH_botan_PLUGIN STREQUAL "yes")
  find_package(PkgConfig REQUIRED)
else()
  find_package(PkgConfig QUIET)
endif()
if(NOT PKG_CONFIG_FOUND)
  disable_plugin("botan")
  return()
endif()

# Prefer the supported major release; Botan 2 is end-of-life and retained
# only as a transition fallback for distributions without Botan 3.
pkg_check_modules(BOTAN3 QUIET IMPORTED_TARGET botan-3)
if(BOTAN3_FOUND)
  set(BOTAN_TARGET PkgConfig::BOTAN3)
else()
  pkg_check_modules(BOTAN2 QUIET IMPORTED_TARGET botan-2)
  if(BOTAN2_FOUND)
    set(BOTAN_TARGET PkgConfig::BOTAN2)
    message(DEPRECATION "Botan 2 is end-of-life; qca-botan support for it is deprecated. Install Botan 3.")
  endif()
endif()

if(WITH_botan_PLUGIN STREQUAL "yes" AND NOT BOTAN_TARGET)
  message(FATAL_ERROR "Botan 3 or legacy Botan 2 requested but not found")
endif()

if(BOTAN_TARGET)
  enable_plugin("botan")

  set(QCA_BOTAN_SOURCES qca-botan.cpp)
  add_library(qca-botan ${PLUGIN_TYPE} ${QCA_BOTAN_SOURCES})

  if(BOTAN3_FOUND)
    set_target_properties(qca-botan PROPERTIES
      CXX_STANDARD 20
      CXX_STANDARD_REQUIRED ON
      CXX_EXTENSIONS OFF)
  endif()

  if(APPLE AND ${PLUGIN_TYPE} STREQUAL "MODULE")
    set_property(TARGET qca-botan  PROPERTY SUFFIX ".dylib")
  endif()

  target_link_libraries(qca-botan Qt${QT_MAJOR_VERSION}::Core ${QCA_LIB_NAME} ${BOTAN_TARGET})

  if(NOT DEVELOPER_MODE)
    install(TARGETS qca-botan
            LIBRARY DESTINATION "${QCA_CRYPTO_INSTALL_DIR}"
            ARCHIVE DESTINATION "${QCA_CRYPTO_INSTALL_DIR}"
            RUNTIME DESTINATION "${QCA_CRYPTO_INSTALL_DIR}")

    install_pdb(qca-botan ${QCA_CRYPTO_INSTALL_DIR})
  endif()

else()
  disable_plugin("botan")
endif()
