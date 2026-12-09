ENABLE_TESTING()

set(macunittest_bin_SRCS macunittest.cpp)

add_executable( macunittest ${macunittest_bin_SRCS} )

target_link_qca_test_libraries(macunittest)

if(WITH_ossl_PLUGIN_INTERNAL)
  target_compile_definitions(macunittest PRIVATE QCA_TEST_EXPECT_OSSL_PLUGIN)
endif()

add_qca_test(macunittest "MessageAuthenticationCode")

# A process-global property override must never leak into the normal test suite.
# Only link the same shared OpenSSL library used by the Linux provider.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET qca-ossl
   AND NOT QCA_BORINGSSL_ROOT AND NOT QCA_OSSL_USES_LIBRESSL)
  find_package(OpenSSL 3 QUIET COMPONENTS Crypto)
  if(TARGET OpenSSL::Crypto AND OPENSSL_CRYPTO_LIBRARY MATCHES "\\.so(\\.|$)")
    target_link_libraries(macunittest OpenSSL::Crypto)
    target_compile_definitions(macunittest PRIVATE QCA_TEST_OPENSSL_PROPERTY_FAILURE)
    add_test(NAME OpenSSLNativeFailure
             WORKING_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}"
             COMMAND macunittest nativeFailure)
    set_tests_properties(OpenSSLNativeFailure PROPERTIES
      ENVIRONMENT "QCA_PLUGIN_PATH=${CMAKE_BINARY_DIR}/lib/${QCA_LIB_NAME};OPENSSL_CONF=/dev/null;QCA_TEST_NATIVE_FAILURE=1")
  endif()
endif()
