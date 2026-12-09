ENABLE_TESTING()

set(keystoreunittest_bin_SRCS keystore.cpp)

add_executable( keystore ${keystoreunittest_bin_SRCS} )

target_link_qca_test_libraries(keystore)

if(TARGET qca-softstore)
  target_compile_definitions(keystore PRIVATE QCA_TEST_SOFTSTORE)
endif()

add_qca_test(keystore "KeyStore")
