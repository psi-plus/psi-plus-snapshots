cmake_minimum_required(VERSION 3.19)

# Internal packet symbols are not part of the shared library API.
if(NOT BUILD_SHARED_LIBS)
    add_executable(jdns-packet-labels-test packet_labels.c)
    target_include_directories(jdns-packet-labels-test PRIVATE ../src/jdns)
    target_link_libraries(jdns-packet-labels-test PRIVATE JDns::JDns)
    add_test(NAME jdns-packet-labels COMMAND jdns-packet-labels-test)
endif()

add_executable(jdns-push-test push.c)
target_link_libraries(jdns-push-test PRIVATE JDns::JDns)
add_test(NAME jdns-push COMMAND jdns-push-test)

add_executable(jdns-datagram-test unicast_datagram.c)
target_link_libraries(jdns-datagram-test PRIVATE JDns::JDns)
add_test(NAME jdns-datagram COMMAND jdns-datagram-test)

add_executable(jdns-native-async-test native_async.c)
target_link_libraries(jdns-native-async-test PRIVATE JDns::JDns)
add_test(NAME jdns-native-async COMMAND jdns-native-async-test)

add_executable(jdns-multicast-test multicast.c)
target_link_libraries(jdns-multicast-test PRIVATE JDns::JDns)
add_test(NAME jdns-multicast COMMAND jdns-multicast-test)

if(BUILD_QJDNS)
find_package(Qt${JDNS_QT_MAJOR_VERSION} REQUIRED COMPONENTS Test)

add_executable(qjdns-transport-test transports.cpp)
set_target_properties(qjdns-transport-test PROPERTIES AUTOMOC ON)
target_link_libraries(qjdns-transport-test PRIVATE
    QJDns::QJDns
    Qt${JDNS_QT_MAJOR_VERSION}::Test
    Qt${JDNS_QT_MAJOR_VERSION}::Network
)
add_test(NAME qjdns-transports COMMAND qjdns-transport-test)
set_tests_properties(qjdns-transports PROPERTIES TIMEOUT 30)

if(UNIX AND NOT ANDROID)
    add_executable(qjdns-coredns-test EXCLUDE_FROM_ALL coredns/client.cpp)
    target_link_libraries(qjdns-coredns-test PRIVATE QJDns::QJDns Qt${JDNS_QT_MAJOR_VERSION}::Network)
endif()

add_executable(qjdns-push-test push.cpp)
set_target_properties(qjdns-push-test PROPERTIES AUTOMOC ON)
target_link_libraries(qjdns-push-test PRIVATE QJDns::QJDns Qt${JDNS_QT_MAJOR_VERSION}::Test)
add_test(NAME qjdns-push COMMAND qjdns-push-test)
set_tests_properties(qjdns-push PROPERTIES TIMEOUT 45)

add_executable(qjdns-multicast-test multicast.cpp)
set_target_properties(qjdns-multicast-test PROPERTIES AUTOMOC ON)
target_link_libraries(qjdns-multicast-test PRIVATE QJDns::QJDns Qt${JDNS_QT_MAJOR_VERSION}::Test)
add_test(NAME qjdns-multicast COMMAND qjdns-multicast-test)
set_tests_properties(qjdns-multicast PROPERTIES TIMEOUT 90)
endif()
