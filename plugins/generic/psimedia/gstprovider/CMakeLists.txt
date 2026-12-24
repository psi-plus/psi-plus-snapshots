cmake_minimum_required(VERSION 3.10.0)

find_package(Qt${QT_DEFAULT_MAJOR_VERSION} COMPONENTS Core Widgets REQUIRED)

if(Qt${QT_DEFAULT_MAJOR_VERSION}Core_FOUND)
    message(STATUS "Qt${QT_DEFAULT_MAJOR_VERSION} found, version ${Qt${QT_DEFAULT_MAJOR_VERSION}Core_VERSION}")
endif()

# Tell CMake to run moc when necessary:
set(CMAKE_AUTOMOC ON)
# As moc files are generated in the binary dir, tell CMake
# to always look for includes there:
set(CMAKE_INCLUDE_CURRENT_DIR ON)

get_filename_component(ABS_GST_PARENT_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

option(PSIMEDIA_BUILD_TESTS "Build psimedia provider regression tests" OFF)
option(PSIMEDIA_ENABLE_SRTP "Enable direct libSRTP packet protection" ON)

set(PSIMEDIA_SRTP_TARGET "")
if(PSIMEDIA_ENABLE_SRTP)
    # An explicit SDK takes precedence over pkg-config from another toolchain.
    if(NOT SRTP_ROOT AND "$ENV{SRTP_ROOT}" STREQUAL "")
        pkg_check_modules(PSIMEDIA_SRTP QUIET IMPORTED_TARGET libsrtp2>=2.0)
    endif()
    if(TARGET PkgConfig::PSIMEDIA_SRTP)
        set(PSIMEDIA_SRTP_TARGET PkgConfig::PSIMEDIA_SRTP)
    else()
        find_path(PSIMEDIA_SRTP_INCLUDE_DIR
                  NAMES srtp2/srtp.h
                  HINTS ${SRTP_ROOT} $ENV{SRTP_ROOT} ${GST_SDK}
                  PATH_SUFFIXES include)
        find_library(PSIMEDIA_SRTP_LIBRARY
                     NAMES srtp2
                     HINTS ${SRTP_ROOT} $ENV{SRTP_ROOT} ${GST_SDK}
                     PATH_SUFFIXES lib lib64)
        if(NOT PSIMEDIA_SRTP_INCLUDE_DIR OR NOT PSIMEDIA_SRTP_LIBRARY)
            message(FATAL_ERROR
                "PSIMEDIA_ENABLE_SRTP=ON requires libSRTP 2.x (libsrtp2). "
                "Install the development package, set SRTP_ROOT, or disable SRTP explicitly.")
        endif()
        add_library(psimedia_srtp2 UNKNOWN IMPORTED)
        set_target_properties(psimedia_srtp2 PROPERTIES
                              IMPORTED_LOCATION "${PSIMEDIA_SRTP_LIBRARY}"
                              INTERFACE_INCLUDE_DIRECTORIES "${PSIMEDIA_SRTP_INCLUDE_DIR}")
        set(PSIMEDIA_SRTP_TARGET psimedia_srtp2)
    endif()
endif()

if("${CMAKE_BUILD_TYPE}" STREQUAL "Debug" OR ("${CMAKE_BUILD_TYPE}" STREQUAL "RelWithDebInfo"))
    option(PSIMEDIA_PIPELINE_DEBUG "Add -DPIPELINE_DEBUG definition" OFF)
    option(PSIMEDIA_RTPWORKER_DEBUG "Add -DRTPWORKER_DEBUG definition" OFF)
    if(PSIMEDIA_PIPELINE_DEBUG)
        add_definitions(-DPIPELINE_DEBUG)
    endif()
    if(PSIMEDIA_RTPWORKER_DEBUG)
        add_definitions(-DRTPWORKER_DEBUG)
    endif()
endif()

#search Glib modules
pkg_check_modules(GLIBMODULES REQUIRED
                    glib-2.0
                    gobject-2.0
                    gthread-2.0
)
#search Gstreamer modules
pkg_check_modules(GSTMODULES REQUIRED
                    gstreamer-1.0
                    gstreamer-app-1.0
                    gstreamer-base-1.0
                    gstreamer-audio-1.0
                    gstreamer-video-1.0
                    gstreamer-rtp-1.0
)

set(SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/devices.cpp
    ${CMAKE_CURRENT_LIST_DIR}/modes.cpp
    ${CMAKE_CURRENT_LIST_DIR}/payloadinfo.cpp
    ${CMAKE_CURRENT_LIST_DIR}/pipeline.cpp
    ${CMAKE_CURRENT_LIST_DIR}/bins.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rtpsessionbridge.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rtpsessionbridge.h
    ${CMAKE_CURRENT_LIST_DIR}/rtpappsrc_p.h
    ${CMAKE_CURRENT_LIST_DIR}/rtpbundlerouter.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rtpbundlerouter.h
    ${CMAKE_CURRENT_LIST_DIR}/rtpgroupbridge.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rtpgroupbridge.h
    ${CMAKE_CURRENT_LIST_DIR}/securertpcontext.cpp
    ${CMAKE_CURRENT_LIST_DIR}/securertpcontext.h
    ${CMAKE_CURRENT_LIST_DIR}/securertpgroup.cpp
    ${CMAKE_CURRENT_LIST_DIR}/securertpgroup.h
    ${CMAKE_CURRENT_LIST_DIR}/rtpworker.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rtpworker_devices.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstthread.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rwcontrol.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstprovider.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstprovider.h
    ${CMAKE_CURRENT_LIST_DIR}/gstrtpsessioncontext.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstrtpsessioncontext.h
    ${CMAKE_CURRENT_LIST_DIR}/gstvideowidget.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstvideowidget.h
    ${CMAKE_CURRENT_LIST_DIR}/gstrtpchannel.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstrtpchannel.h
    ${CMAKE_CURRENT_LIST_DIR}/gstrecorder.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstrecorder.h
    ${CMAKE_CURRENT_LIST_DIR}/gstfeaturescontext.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstfeaturescontext.h
    ${CMAKE_CURRENT_LIST_DIR}/gstaudiorecordercontext.cpp
    ${CMAKE_CURRENT_LIST_DIR}/gstaudiorecordercontext.h
)

if(UNIX AND NOT APPLE)
    list(APPEND SOURCES ${CMAKE_CURRENT_LIST_DIR}/devices/deviceenum_unix.cpp)
endif()

if(NOT BUILD_PSIPLUGIN)
    set(PSIMEDIA_INCDIR ${ABS_GST_PARENT_DIR}/psimedia)
    include_directories(${PSIMEDIA_INCDIR})
else()
    find_package(PsiPluginsApi REQUIRED)
    include_directories(
        ${PsiPluginsApi_INCLUDE_DIR}
    )
endif()


add_definitions(
    ${GLIBMODULES_CFLAGS}
    ${GLIBMODULES_CFLAGS_OTHER}
    ${GSTMODULES_CFLAGS}
    ${GSTMODULES_CFLAGS_OTHER}
)

link_directories(
    ${GSTMODULES_LIBRARY_DIRS}
    ${GLIBMODULES_LIBRARY_DIRS}
)

set(GST_INCLUDES
    ${GSTMODULES_INCLUDE_DIRS}
    ${GLIBMODULES_INCLUDE_DIRS}
)

set(CMAKE_MODULE_LINKER_FLAGS
   "${CMAKE_MODULE_LINKER_FLAGS} \
    ${GLIBMODULES_LDFLAGS_OTHER} \
    ${GSTMODULES_LDFLAGS_OTHER}"
)

if(WIN32)
    set(PSIMEDIA_WINDOWS_VIDEO_SOURCE "mfvideosrc" CACHE STRING "Windows camera source element")
    set_property(CACHE PSIMEDIA_WINDOWS_VIDEO_SOURCE PROPERTY STRINGS mfvideosrc ksvideosrc)
    if(NOT PSIMEDIA_WINDOWS_VIDEO_SOURCE MATCHES "^(mfvideosrc|ksvideosrc)$")
        message(FATAL_ERROR "PSIMEDIA_WINDOWS_VIDEO_SOURCE must be mfvideosrc or ksvideosrc")
    endif()
endif()

set(PROVIDERLIB gstprovidersrc)
add_library(${PROVIDERLIB} STATIC ${SOURCES})

target_sources(${PROVIDERLIB} PRIVATE gstscreencapturecontext.cpp gstscreencapturecontext.h
    screencapturedevice.cpp screencapturedevice_p.h screencapture_native_p.h)
if(WIN32)
    target_sources(${PROVIDERLIB} PRIVATE screencapture_native_win.cpp)
    target_link_libraries(${PROVIDERLIB} PRIVATE user32 dwmapi)
elseif(NOT APPLE)
    target_sources(${PROVIDERLIB} PRIVATE screencapture_native_x11.cpp)
    find_package(X11 QUIET)
    if(X11_FOUND)
        target_compile_definitions(${PROVIDERLIB} PRIVATE PSIMEDIA_SCREEN_X11)
        target_include_directories(${PROVIDERLIB} PRIVATE ${X11_INCLUDE_DIR})
        target_link_libraries(${PROVIDERLIB} PRIVATE ${X11_LIBRARIES})
        if(X11_Xrandr_LIB AND X11_Xrandr_INCLUDE_PATH)
            target_compile_definitions(${PROVIDERLIB} PRIVATE PSIMEDIA_SCREEN_XRANDR)
            target_link_libraries(${PROVIDERLIB} PRIVATE ${X11_Xrandr_LIB})
        endif()
    endif()
    find_package(Qt${QT_DEFAULT_MAJOR_VERSION} QUIET COMPONENTS DBus)
    if(TARGET Qt${QT_DEFAULT_MAJOR_VERSION}::DBus)
        target_sources(${PROVIDERLIB} PRIVATE screencapture_portal.cpp)
        target_compile_definitions(${PROVIDERLIB} PRIVATE PSIMEDIA_SCREEN_PORTAL)
        target_link_libraries(${PROVIDERLIB} PRIVATE Qt${QT_DEFAULT_MAJOR_VERSION}::DBus)
    endif()
endif()

if(APPLE)
    enable_language(OBJCXX)
    set_property(TARGET ${PROVIDERLIB} PROPERTY OBJCXX_STANDARD ${CMAKE_CXX_STANDARD})
    set_property(TARGET ${PROVIDERLIB} PROPERTY OBJCXX_STANDARD_REQUIRED ON)
    if("${GSTMODULES_gstreamer-app-1.0_VERSION}" VERSION_LESS "1.20")
        message(FATAL_ERROR "macOS screen capture requires GStreamer 1.20 or later (bounded appsrc queues)")
    endif()
    target_sources(${PROVIDERLIB} PRIVATE screencapturekit_source.cpp screencapturekit_source.h
        screencapturekit_capture.mm screencapturekit_capture_p.h screencapture_native_mac.mm)
    set_source_files_properties(screencapturekit_capture.mm screencapture_native_mac.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    target_link_libraries(${PROVIDERLIB} PUBLIC "-weak_framework ScreenCaptureKit" "-framework CoreMedia" "-framework CoreVideo" "-framework CoreGraphics")
    if(PSIMEDIA_BUILD_SCREENCAPTUREKIT_TESTS)
        add_executable(psimedia_screencapturekit_registration_test ../tests/screencapturekit_registration.cpp)
        target_link_libraries(psimedia_screencapturekit_registration_test PRIVATE ${PROVIDERLIB})
        add_test(NAME psimedia_screencapturekit_registration COMMAND psimedia_screencapturekit_registration_test)
    endif()
endif()

if(WIN32)
    target_compile_definitions(${PROVIDERLIB} PRIVATE
        PSIMEDIA_WINDOWS_VIDEO_SOURCE="${PSIMEDIA_WINDOWS_VIDEO_SOURCE}")
endif()

if(${QT_DEFAULT_MAJOR_VERSION} GREATER_EQUAL 6)
    set_target_properties(${PROVIDERLIB} PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

target_include_directories(${PROVIDERLIB}
                           PUBLIC
                           ${CMAKE_CURRENT_SOURCE_DIR}
                           ${ABS_GST_PARENT_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/devices
                           ${PSIMEDIA_INCDIR}
                           ${GST_INCLUDES}
)
target_link_libraries(${PROVIDERLIB} PUBLIC
                      ${GSTMODULES_LINK_LIBRARIES}
                      ${GLIBMODULES_LINK_LIBRARIES}
                      Qt${QT_DEFAULT_MAJOR_VERSION}::Core
                      Qt${QT_DEFAULT_MAJOR_VERSION}::Gui
)

target_link_libraries(${PROVIDERLIB} PRIVATE
    ${PROJECT_LDFLAGS}
    Qt${QT_DEFAULT_MAJOR_VERSION}::Widgets
)

if(PSIMEDIA_ENABLE_SRTP)
    target_compile_definitions(${PROVIDERLIB} PRIVATE PSIMEDIA_HAVE_SRTP=1)
    # gstprovidersrc is static, so the SRTP dependency must propagate to every
    # plugin/test executable that consumes it.
    target_link_libraries(${PROVIDERLIB} PUBLIC ${PSIMEDIA_SRTP_TARGET})
endif()

if(APPLE)
    target_link_libraries(${PROVIDERLIB} PRIVATE "-framework CoreAudio")
    set_property(TARGET ${PROVIDERLIB}  PROPERTY SUFFIX ".dylib")
endif()

if(PSIMEDIA_BUILD_TESTS)
    find_package(Qt${QT_DEFAULT_MAJOR_VERSION} REQUIRED COMPONENTS Test)
    # Same provider context, fake native enumeration: no real desktop or permission required.
    add_executable(psimedia_screencapture_test ../tests/screencapture.cpp gstscreencapturecontext.cpp
        gstscreencapturecontext.h screencapturedevice.cpp)
    target_include_directories(psimedia_screencapture_test PRIVATE ${ABS_GST_PARENT_DIR} ${CMAKE_CURRENT_SOURCE_DIR} ${PSIMEDIA_INCDIR} ${GST_INCLUDES})
    target_link_libraries(psimedia_screencapture_test PRIVATE Qt${QT_DEFAULT_MAJOR_VERSION}::Test
        Qt${QT_DEFAULT_MAJOR_VERSION}::Gui ${GSTMODULES_LINK_LIBRARIES})
    add_test(NAME psimedia_screencapture COMMAND psimedia_screencapture_test)
    set_tests_properties(psimedia_screencapture PROPERTIES TIMEOUT 15)
    if(TARGET Qt${QT_DEFAULT_MAJOR_VERSION}::DBus AND NOT WIN32 AND NOT APPLE)
        find_program(DBUS_RUN_SESSION dbus-run-session)
        if(DBUS_RUN_SESSION)
            add_executable(psimedia_screencapture_portal_test ../tests/screencapture_portal.cpp)
            target_compile_definitions(psimedia_screencapture_portal_test PRIVATE PSIMEDIA_SCREEN_PORTAL)
            target_link_libraries(psimedia_screencapture_portal_test PRIVATE ${PROVIDERLIB}
                Qt${QT_DEFAULT_MAJOR_VERSION}::DBus Qt${QT_DEFAULT_MAJOR_VERSION}::Test)
            add_test(NAME psimedia_screencapture_portal
                COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:psimedia_screencapture_portal_test>)
            set_tests_properties(psimedia_screencapture_portal PROPERTIES
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)
        endif()
    endif()
    if("${GSTMODULES_gstreamer-app-1.0_VERSION}" VERSION_GREATER_EQUAL "1.20")
        # Test the macOS appsrc wrapper with a fake native bridge; no OS capture or permission prompt.
        add_executable(psimedia_screencapturekit_source_test ../tests/screencapturekit_source.cpp screencapturekit_source.cpp)
        target_include_directories(psimedia_screencapturekit_source_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${GST_INCLUDES})
        target_link_libraries(psimedia_screencapturekit_source_test PRIVATE ${GSTMODULES_LINK_LIBRARIES})
        add_test(NAME psimedia_screencapturekit_source COMMAND psimedia_screencapturekit_source_test)
        set_tests_properties(psimedia_screencapturekit_source PROPERTIES TIMEOUT 15)
    endif()
    add_executable(psimedia_videoencoder_test ../tests/videoencoder.cpp)
    target_link_libraries(psimedia_videoencoder_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_videoencoder COMMAND psimedia_videoencoder_test)
    set_tests_properties(psimedia_videoencoder PROPERTIES TIMEOUT 30)

    add_executable(psimedia_glibtimer_test ${ABS_GST_PARENT_DIR}/tests/glibtimer.cpp)
    target_include_directories(psimedia_glibtimer_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(psimedia_glibtimer_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_glibtimer COMMAND psimedia_glibtimer_test)
    set_tests_properties(psimedia_glibtimer PROPERTIES TIMEOUT 10 ENVIRONMENT "G_DEBUG=fatal-criticals")

    enable_testing()

    add_executable(psimedia_rtpgroupbridge_test ${ABS_GST_PARENT_DIR}/tests/rtpgroupbridge.cpp)
    target_link_libraries(psimedia_rtpgroupbridge_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpgroupbridge COMMAND psimedia_rtpgroupbridge_test)
    set_tests_properties(psimedia_rtpgroupbridge PROPERTIES TIMEOUT 20)

    add_executable(psimedia_rtpbundlerouter_test ${ABS_GST_PARENT_DIR}/tests/rtpbundlerouter.cpp)
    target_link_libraries(psimedia_rtpbundlerouter_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpbundlerouter COMMAND psimedia_rtpbundlerouter_test)
    set_tests_properties(psimedia_rtpbundlerouter PROPERTIES TIMEOUT 10)

    if(PSIMEDIA_ENABLE_SRTP AND UNIX AND NOT APPLE)
        add_executable(psimedia_cryptoprofileprobe_test ${ABS_GST_PARENT_DIR}/tests/cryptoprofileprobe.cpp)
        target_link_libraries(psimedia_cryptoprofileprobe_test PRIVATE ${PROVIDERLIB}
            Qt${QT_DEFAULT_MAJOR_VERSION}::Widgets)
        set_property(TARGET psimedia_cryptoprofileprobe_test APPEND_STRING PROPERTY LINK_FLAGS
            " -Wl,--wrap=srtp_create")
        add_test(NAME psimedia_crypto_profile_probe COMMAND psimedia_cryptoprofileprobe_test)
        add_test(NAME psimedia_crypto_profile_teardown COMMAND psimedia_cryptoprofileprobe_test --teardown)
        set_tests_properties(psimedia_crypto_profile_probe psimedia_crypto_profile_teardown PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    endif()

    if(PSIMEDIA_ENABLE_SRTP)
        add_executable(psimedia_screenchannels_test ${ABS_GST_PARENT_DIR}/tests/screenchannels.cpp)
        target_link_libraries(psimedia_screenchannels_test PRIVATE ${PROVIDERLIB})
        add_test(NAME psimedia_screenchannels COMMAND psimedia_screenchannels_test)
        add_test(NAME psimedia_screenchannels_hd COMMAND psimedia_screenchannels_test --hd)
        set_tests_properties(psimedia_screenchannels_hd PROPERTIES TIMEOUT 40)
        add_test(NAME psimedia_screenchannels_loss COMMAND psimedia_screenchannels_test --hd --loss)
        add_test(NAME psimedia_screenchannels_switch COMMAND psimedia_screenchannels_test --switch)
        set_tests_properties(psimedia_screenchannels_switch PROPERTIES TIMEOUT 40)
        set_tests_properties(psimedia_screenchannels_loss PROPERTIES TIMEOUT 40)
        set_tests_properties(psimedia_screenchannels PROPERTIES TIMEOUT 40)

        add_executable(psimedia_securertpqueue_test ${ABS_GST_PARENT_DIR}/tests/securertpqueue.cpp)
        target_link_libraries(psimedia_securertpqueue_test PRIVATE ${PROVIDERLIB})
        add_test(NAME psimedia_securertpqueue COMMAND psimedia_securertpqueue_test)
        set_tests_properties(psimedia_securertpqueue PROPERTIES TIMEOUT 10)

        add_executable(psimedia_securertpgroup_test ${ABS_GST_PARENT_DIR}/tests/securertpgroup.cpp)
        target_link_libraries(psimedia_securertpgroup_test PRIVATE ${PROVIDERLIB})
        add_test(NAME psimedia_securertpgroup COMMAND psimedia_securertpgroup_test)
        set_tests_properties(psimedia_securertpgroup PROPERTIES TIMEOUT 25)

        add_executable(psimedia_securertp_test ${ABS_GST_PARENT_DIR}/tests/securertp.cpp)
        target_link_libraries(psimedia_securertp_test PRIVATE ${PROVIDERLIB})
        add_test(NAME psimedia_securertp COMMAND psimedia_securertp_test)
        set_tests_properties(psimedia_securertp PROPERTIES TIMEOUT 15)
    endif()

    add_executable(psimedia_rwcontrol_teardown_test ${ABS_GST_PARENT_DIR}/tests/rwcontrol_teardown.cpp)
    target_link_libraries(psimedia_rwcontrol_teardown_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rwcontrol_teardown COMMAND psimedia_rwcontrol_teardown_test)
    set_tests_properties(psimedia_rwcontrol_teardown PROPERTIES TIMEOUT 10)

    add_executable(psimedia_rtpworkerownership_test ${ABS_GST_PARENT_DIR}/tests/rtpworkerownership.cpp)
    target_link_libraries(psimedia_rtpworkerownership_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpworkerownership COMMAND psimedia_rtpworkerownership_test)
    set_tests_properties(psimedia_rtpworkerownership PROPERTIES TIMEOUT 20)

    add_executable(psimedia_rtpworker_receive_order_test ${ABS_GST_PARENT_DIR}/tests/rtpworker_receive_order.cpp)
    target_link_libraries(psimedia_rtpworker_receive_order_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpworker_receive_order COMMAND psimedia_rtpworker_receive_order_test)
    set_tests_properties(psimedia_rtpworker_receive_order PROPERTIES TIMEOUT 20)

    add_executable(psimedia_rtpworker_send_order_test ${ABS_GST_PARENT_DIR}/tests/rtpworker_send_order.cpp)
    target_link_libraries(psimedia_rtpworker_send_order_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpworker_send_order COMMAND psimedia_rtpworker_send_order_test)
    set_tests_properties(psimedia_rtpworker_send_order PROPERTIES TIMEOUT 45)

    add_executable(psimedia_opusrtppay_test ${ABS_GST_PARENT_DIR}/tests/opusrtppay.cpp)
    target_link_libraries(psimedia_opusrtppay_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_opusrtppay COMMAND psimedia_opusrtppay_test)
    set_tests_properties(psimedia_opusrtppay PROPERTIES TIMEOUT 15)

    add_executable(psimedia_payloadinfo_test ${ABS_GST_PARENT_DIR}/tests/payloadinfo.cpp)
    target_link_libraries(psimedia_payloadinfo_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_payloadinfo COMMAND psimedia_payloadinfo_test)
    set_tests_properties(psimedia_payloadinfo PROPERTIES TIMEOUT 10)

    add_executable(psimedia_rtpchannel_test ${ABS_GST_PARENT_DIR}/tests/rtpchannel.cpp)
    target_link_libraries(psimedia_rtpchannel_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpchannel COMMAND psimedia_rtpchannel_test)
    set_tests_properties(psimedia_rtpchannel PROPERTIES TIMEOUT 10)

    add_executable(psimedia_gstvideowidget_size_test ${ABS_GST_PARENT_DIR}/tests/gstvideowidget_size.cpp)
    target_link_libraries(psimedia_gstvideowidget_size_test PRIVATE
                          ${PROVIDERLIB}
                          Qt${QT_DEFAULT_MAJOR_VERSION}::Widgets)
    add_test(NAME psimedia_gstvideowidget_size COMMAND psimedia_gstvideowidget_size_test)
    set_tests_properties(psimedia_gstvideowidget_size PROPERTIES
                         TIMEOUT 10
                         ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(psimedia_videoprep_test ${ABS_GST_PARENT_DIR}/tests/videoprep.cpp)
    target_link_libraries(psimedia_videoprep_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_videoprep COMMAND psimedia_videoprep_test)
    set_tests_properties(psimedia_videoprep PROPERTIES TIMEOUT 10)

    add_executable(psimedia_video_capture_caps_test ${ABS_GST_PARENT_DIR}/tests/video_capture_caps.cpp)
    target_link_libraries(psimedia_video_capture_caps_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_video_capture_caps COMMAND psimedia_video_capture_caps_test)
    set_tests_properties(psimedia_video_capture_caps PROPERTIES TIMEOUT 10)

    add_executable(psimedia_aec_mono_caps_test ${ABS_GST_PARENT_DIR}/tests/aec_mono_caps.cpp)
    target_link_libraries(psimedia_aec_mono_caps_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_aec_mono_caps COMMAND psimedia_aec_mono_caps_test)
    set_tests_properties(psimedia_aec_mono_caps PROPERTIES TIMEOUT 10)

    add_executable(psimedia_aec_playback_test ${ABS_GST_PARENT_DIR}/tests/aec_playback.cpp)
    target_link_libraries(psimedia_aec_playback_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_aec_playback COMMAND psimedia_aec_playback_test)
    set_tests_properties(psimedia_aec_playback PROPERTIES TIMEOUT 10)

    add_executable(psimedia_rtpsessioncontext_sender_test ${ABS_GST_PARENT_DIR}/tests/rtpsessioncontext_sender.cpp)
    target_link_libraries(psimedia_rtpsessioncontext_sender_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpsessioncontext_sender COMMAND psimedia_rtpsessioncontext_sender_test)
    set_tests_properties(psimedia_rtpsessioncontext_sender PROPERTIES TIMEOUT 45)

    add_executable(psimedia_rtpsessionbridge_test ${ABS_GST_PARENT_DIR}/tests/rtpsessionbridge.cpp)
    target_link_libraries(psimedia_rtpsessionbridge_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpsessionbridge COMMAND psimedia_rtpsessionbridge_test)
    set_tests_properties(psimedia_rtpsessionbridge PROPERTIES TIMEOUT 15)

    add_executable(psimedia_rtpsessionbridge_packets_test ${ABS_GST_PARENT_DIR}/tests/rtpsessionbridge_packets.cpp)
    target_link_libraries(psimedia_rtpsessionbridge_packets_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpsessionbridge_packets COMMAND psimedia_rtpsessionbridge_packets_test)
    set_tests_properties(psimedia_rtpsessionbridge_packets PROPERTIES TIMEOUT 15)

    add_executable(psimedia_rtpsessionbridge_periodic_test ${ABS_GST_PARENT_DIR}/tests/rtpsessionbridge_periodic.cpp)
    target_link_libraries(psimedia_rtpsessionbridge_periodic_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpsessionbridge_periodic COMMAND psimedia_rtpsessionbridge_periodic_test)
    set_tests_properties(psimedia_rtpsessionbridge_periodic PROPERTIES TIMEOUT 15)

    add_executable(psimedia_rtpsessionbridge_backpressure_test ${ABS_GST_PARENT_DIR}/tests/rtpsessionbridge_backpressure.cpp)
    target_link_libraries(psimedia_rtpsessionbridge_backpressure_test PRIVATE ${PROVIDERLIB})
    add_test(NAME psimedia_rtpsessionbridge_backpressure COMMAND psimedia_rtpsessionbridge_backpressure_test)
    set_tests_properties(psimedia_rtpsessionbridge_backpressure PROPERTIES TIMEOUT 15)
endif()
