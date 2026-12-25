ENABLE_TESTING()

set(tlsunittest_bin_SRCS tlsunittest.cpp)

add_executable(tlsunittest ${tlsunittest_bin_SRCS} )

target_link_qca_test_libraries(tlsunittest)
if(QCA_BORINGSSL_ROOT)
    target_compile_definitions(tlsunittest PRIVATE QCA_TEST_BORINGSSL)
endif()

add_qca_test(tlsunittest "TransportLayerSecurity")

if(WITH_ossl_PLUGIN_INTERNAL AND NOT QCA_BORINGSSL_ROOT)
    include(QcaOpenSSL)
    qca_find_openssl(REQUIRED)
    target_compile_definitions(tlsunittest PRIVATE QCA_TEST_OPENSSL_PEER)
    if(HAVE_OPENSSL_STAPLING)
        target_compile_definitions(tlsunittest PRIVATE QCA_TEST_STAPLING)
    endif()
    if(HAVE_SSL_SESSION_DUP AND HAVE_SSL_SESSION_IS_RESUMABLE)
        target_compile_definitions(tlsunittest PRIVATE QCA_TEST_SESSION_API)
    endif()
    target_link_libraries(tlsunittest OpenSSL::SSL OpenSSL::Crypto)
    foreach(file IN ITEMS root.crt default.crt default.key)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../velox/certs/${file}"
                       "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/tls-certs/${file}" COPYONLY)
    endforeach()
endif()
