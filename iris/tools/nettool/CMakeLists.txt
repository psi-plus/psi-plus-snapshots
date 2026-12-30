add_executable(nettool main.cpp)
target_link_libraries(nettool PRIVATE irisnet iris)
target_include_directories(nettool PRIVATE "${iris_SOURCE_DIR}/include" "${iris_SOURCE_DIR}/include/iris")
target_compile_definitions(nettool PRIVATE IRISNET_STATIC)
if(IRIS_BUNDLED_QCA)
    target_compile_definitions(nettool PRIVATE QCA_STATIC)
endif()

if(IRIS_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME nettool_address COMMAND nettool raddr 127.0.0.1)
    set_tests_properties(nettool_address PROPERTIES PASS_REGULAR_EXPRESSION "127[.]0[.]0[.]1" TIMEOUT 10)
    add_test(NAME nettool_service COMMAND nettool rservp 127.0.0.1 5222)
    set_tests_properties(nettool_service PROPERTIES
        PASS_REGULAR_EXPRESSION "127[.]0[.]0[.]1.*port=5222"
        FAIL_REGULAR_EXPRESSION "QObject::connect;Service lookup failed" TIMEOUT 10)
    add_test(NAME nettool_invalid_srv COMMAND nettool rservd localhost invalid)
    set_tests_properties(nettool_invalid_srv PROPERTIES WILL_FAIL TRUE TIMEOUT 5)
endif()
