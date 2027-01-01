cmake_minimum_required(VERSION 3.19)

if(POLICY CMP0074)
    cmake_policy(SET CMP0074 NEW)
endif()
if(WIN32 AND ZLIB_ROOT)
    set(_iris_zlib_library "${ZLIB_ROOT}/lib/zlib.lib")
    set(_iris_zlib_include "${ZLIB_ROOT}/include")
    if(EXISTS "${_iris_zlib_library}" AND EXISTS "${_iris_zlib_include}/zlib.h")
        set(ZLIB_LIBRARY "${_iris_zlib_library}" CACHE FILEPATH "ZLIB library" FORCE)
        set(ZLIB_INCLUDE_DIR "${_iris_zlib_include}" CACHE PATH "ZLIB include directory" FORCE)
    endif()
endif()
find_package(ZLIB REQUIRED)

if(IS_SUBPROJECT)
    add_library(iris STATIC)
else()
    add_library(iris)
endif()

# Iris installs a broad legacy public header surface that is not yet fully
# annotated with IRIS_EXPORT. Keep default symbol visibility for the shared
# XMPP library until that export coverage is complete; hiding unannotated
# symbols makes installed SDK consumers link successfully against headers but
# fail at final link time.
set_target_properties(iris PROPERTIES
    OUTPUT_NAME "${IRIS_LIB_NAME}"
    VERSION "${IRIS_LIB_VERSION_STRING}"
    SOVERSION "${IRIS_LIB_VERSION_MAJOR}"
    EXPORT_NAME Iris
)
add_library(Iris::Iris ALIAS iris)
add_library(iris::iris ALIAS iris)

get_target_property(_iris_library_type iris TYPE)
if(_iris_library_type STREQUAL "STATIC_LIBRARY")
    target_compile_definitions(iris PUBLIC IRIS_STATIC IRISNET_STATIC)
else()
    target_compile_definitions(iris PRIVATE IRIS_BUILDING_LIBRARY)
endif()
unset(_iris_library_type)

set(XMPP_JID_HEADERS jid/jid.h)

set(XMPP_CORE_HEADERS
    xmpp-core/xmpp_stanza.h
    xmpp-core/xmpp.h
    xmpp-core/xmpp_clientstream.h
    xmpp-core/xmpp_stream.h
    xmpp-core/xmpp_linklocalstream.h
)

set(XMPP_CORE_PRIVATE_HEADERS
    xmpp-core/parser.h
    xmpp-core/protocol.h
    xmpp-core/sm.h
    xmpp-core/td.h
    xmpp-core/xmlprotocol.h
    xmpp-core/compressionhandler.h
    xmpp-core/securestream.h
)

set(XMPP_IM_HEADERS
    xmpp-im/xmpp_address.h
    xmpp-im/xmpp_hash.h
    xmpp-im/xmpp_thumbs.h
    xmpp-im/xmpp_agentitem.h
    xmpp-im/xmpp_captcha.h
    xmpp-im/xmpp_blocking.h
    xmpp-im/xmpp_bookmarks.h
    xmpp-im/xmpp_bookmarkmanager.h
    xmpp-im/xmpp_carbons.h
    xmpp-im/xmpp_chatstate.h
    xmpp-im/xmpp_discoitem.h
    xmpp-im/xmpp_features.h
    xmpp-im/xmpp_form.h
    xmpp-im/xmpp_forwarding.h
    xmpp-im/xmpp_htmlelement.h
    xmpp-im/xmpp_httpauthrequest.h
    xmpp-im/xmpp_liveroster.h
    xmpp-im/xmpp_liverosteritem.h
    xmpp-im/xmpp_rtt.h
    xmpp-im/xmpp_message.h
    xmpp-im/xmpp_jinglemessage.h
    xmpp-im/xmpp_muc.h
    xmpp-im/xmpp_reference.h
    xmpp-im/xmpp_pubsubitem.h
    xmpp-im/xmpp_pubsubevent.h
    xmpp-im/xmpp_pubsub.h
    xmpp-im/xmpp_pubsubretraction.h
    xmpp-im/xmpp_omemostorage.h
    xmpp-im/xmpp_sce.h
    xmpp-im/xmpp_receipts.h
    xmpp-im/xmpp_resource.h
    xmpp-im/xmpp_resourcelist.h
    xmpp-im/xmpp_roster.h
    xmpp-im/xmpp_rosteritem.h
    xmpp-im/xmpp_rosterx.h
    xmpp-im/xmpp_status.h
    xmpp-im/xmpp_subsets.h
    xmpp-im/xmpp_url.h
    xmpp-im/xmpp_vcard.h
    xmpp-im/xmpp_vcard4.h
    xmpp-im/xmpp_xdata.h
    xmpp-im/xmpp_xmlcommon.h
    xmpp-im/xmpp_encryption.h
    xmpp-im/xmpp_externalservicediscovery.h
    xmpp-im/stundisco.h
    xmpp-im/im.h
    xmpp-im/xmpp_caps.h
    xmpp-im/filetransfer.h
    xmpp-im/httpfileupload.h
    xmpp-im/s5b.h
    xmpp-im/xmpp_bitsofbinary.h
    xmpp-im/xmpp_bytestream.h
    xmpp-im/xmpp_client.h
    xmpp-im/xmpp_linklocalservice.h
    xmpp-im/xmpp_discoinfotask.h
    xmpp-im/xmpp_ibb.h
    xmpp-im/xmpp_mamtask.h
    xmpp-im/xmpp_mammanager.h
    xmpp-im/xmpp_mds.h
    xmpp-im/xmpp_moderation.h
    xmpp-im/xmpp_serverinfomanager.h
    xmpp-im/xmpp_task.h
    xmpp-im/xmpp_tasks.h
    xmpp-im/jingle.h
    xmpp-im/jingle-connection.h
    xmpp-im/jingle-transport.h
    xmpp-im/jingle-nstransportslist.h
    xmpp-im/jingle-application.h
    xmpp-im/jingle-session.h
    xmpp-im/jingle-tiebreaker.h
    xmpp-im/jingle-ft.h
    xmpp-im/jingle-rtp-description.h
    xmpp-im/jingle-rtp-negotiation.h
    xmpp-im/jingle-rtp.h
    xmpp-im/jingle-rtp-directions.h
    xmpp-im/jingle-rtp-info.h
    xmpp-im/jingle-rtp-srtp.h
    xmpp-im/jingle-ice.h
    xmpp-im/jingle-s5b.h
    xmpp-im/jingle-ibb.h
    xmpp-im/jingle-sxe-document.h
    xmpp-im/jingle-sxe.h
    xmpp-im/jingle-jet.h
    xmpp-im/jingle-jet-connection.h
    xmpp-im/jingle-file.h
    xmpp-im/jingle-pub.h
    xmpp-im/xmpp_file-sharing.h
)

set(XMPP_HEADERS_PRIVATE
    sasl/digestmd5proplist.h
    sasl/digestmd5response.h
    sasl/plainmessage.h
    sasl/scramsha1message.h
    sasl/scramsha1response.h
    sasl/scramsha1signature.h
    zlib/zlibcompressor.h
    zlib/zlibdecompressor.h
    base/timezone.h
)

target_sources(iris PRIVATE
    ${XMPP_JID_HEADERS}
    ${XMPP_CORE_HEADERS}
    ${XMPP_CORE_PRIVATE_HEADERS}
    ${XMPP_IM_HEADERS}
    ${XMPP_HEADERS_PRIVATE}
    xmpp-core/compressionhandler.cpp
    xmpp-core/connector.cpp
    xmpp-core/parser.cpp
    xmpp-core/protocol.cpp
    xmpp-core/sm.cpp
    xmpp-core/stream.cpp
    xmpp-core/linklocalstream.cpp
    xmpp-core/tlshandler.cpp
    xmpp-core/xmlprotocol.cpp
    xmpp-core/xmpp_stanza.cpp

    xmpp-im/client.cpp
    xmpp-im/mucmanager.h
    xmpp-im/mucmanager.cpp
    xmpp-im/filetransfer.cpp
    xmpp-im/httpfileupload.cpp
    xmpp-im/types.cpp
    xmpp-im/xmpp_jinglemessage.cpp
    xmpp-im/xmpp_bitsofbinary.cpp
    xmpp-im/xmpp_bytestream.cpp
    xmpp-im/xmpp_caps.cpp
    xmpp-im/xmpp_blocking.cpp
    xmpp-im/xmpp_bookmarks.cpp
    xmpp-im/xmpp_bookmarkmanager.cpp
    xmpp-im/xmpp_carbons.cpp
    xmpp-im/xmpp_discoinfotask.cpp
    xmpp-im/xmpp_discoitem.cpp
    xmpp-im/xmpp_hash.cpp
    xmpp-im/xmpp_ibb.cpp
    xmpp-im/xmpp_forwarding.cpp
    xmpp-im/xmpp_mamtask.cpp
    xmpp-im/xmpp_mammanager.cpp
    xmpp-im/xmpp_mds.cpp
    xmpp-im/xmpp_moderation.cpp
    xmpp-im/xmpp_pubsub.cpp
    xmpp-im/xmpp_omemostorage.cpp
    xmpp-im/xmpp_rtt.cpp
    xmpp-im/xmpp_rtt_xml.cpp
    xmpp-im/xmpp_sce.cpp
    xmpp-im/xmpp_reference.cpp
    xmpp-im/xmpp_serverinfomanager.cpp
    xmpp-im/xmpp_subsets.cpp
    xmpp-im/xmpp_task.cpp
    xmpp-im/xmpp_tasks.cpp
    xmpp-im/xmpp_vcard.cpp
    xmpp-im/xmpp_vcard4.cpp
    xmpp-im/xmpp_xdata.cpp
    xmpp-im/xmpp_xmlcommon.cpp
    xmpp-im/xmpp_encryption.cpp
    xmpp-im/xmpp_externalservicediscovery.cpp
    xmpp-im/stundisco.cpp

    xmpp-im/jingle.cpp
    xmpp-im/jingle-tiebreaker.cpp
    xmpp-im/jingle-connection.cpp
    xmpp-im/jingle-session.cpp
    xmpp-im/jingle-application.cpp
    xmpp-im/jingle-transport.cpp
    xmpp-im/jingle-nstransportslist.cpp
    xmpp-im/jingle-ft.cpp
    xmpp-im/jingle-jet.cpp
    xmpp-im/jingle-jet-connection.cpp
    xmpp-im/jingle-jet-cipher.cpp
    xmpp-im/jingle-jet_p.h
    xmpp-im/jingle-rtp-description.cpp
    xmpp-im/jingle-rtp-negotiation.cpp
    xmpp-im/jingle-rtp.cpp
    xmpp-im/jingle-rtp-directions.cpp
    xmpp-im/jingle-rtp-direction-operation.cpp
    xmpp-im/jingle-rtp-media.cpp
    xmpp-im/jingle-rtp-info.cpp
    xmpp-im/jingle-rtp-srtp.cpp
    xmpp-im/jingle-ice-udp.h
    xmpp-im/jingle-ice-udp.cpp
    xmpp-im/jingle-ice.cpp
    xmpp-im/jingle-s5b.cpp
    xmpp-im/jingle-ibb.cpp
    xmpp-im/jingle-sxe-document.cpp
    xmpp-im/jingle-sxe.cpp
    xmpp-im/jingle-file.cpp
    xmpp-im/jingle-pub.cpp
    xmpp-im/xmpp_file-sharing.cpp

    base/timezone.cpp

    zlib/zlibcompressor.cpp
    zlib/zlibdecompressor.cpp

    jid/jid.cpp

    sasl/digestmd5proplist.cpp
    sasl/digestmd5response.cpp
    sasl/plainmessage.cpp
    sasl/scramsha1message.cpp
    sasl/scramsha1response.cpp
    sasl/scramsha1signature.cpp

    xmpp-core/securestream.cpp
    xmpp-core/simplesasl.cpp

    xmpp-im/s5b.cpp
    xmpp-im/xmpp_features.cpp
)

if(IRIS_ENABLE_PQOMEMO)
    find_package(PQOmemo CONFIG REQUIRED)
    find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
    target_sources(iris PRIVATE xmpp-im/xmpp_pqomemo.cpp xmpp-im/xmpp_pqomemo.h xmpp-im/xmpp_pqomemo_payload_p.h)
    target_compile_definitions(iris INTERFACE IRIS_ENABLE_PQOMEMO=1)
    target_link_libraries(iris PRIVATE PQOmemo::PQOmemo OpenSSL::Crypto)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND _iris_library_type STREQUAL "SHARED_LIBRARY")
        target_link_options(iris PRIVATE "LINKER:--exclude-libs,libpqomemo.a")
    endif()
    list(APPEND XMPP_IM_HEADERS xmpp-im/xmpp_pqomemo.h)
endif()

if(IRIS_ENABLE_OMEMO)
    target_sources(iris PRIVATE
        xmpp-im/xmpp_omemo.h
        xmpp-im/xmpp_omemo.cpp
        xmpp-im/jingle-dtls-omemo.h
        xmpp-im/jingle-dtls-omemo.cpp
        xmpp-im/jingle-jet-omemo.h
        xmpp-im/jingle-jet-omemo.cpp
        xmpp-im/jingle-sxe-omemo.h
        xmpp-im/jingle-sxe-omemo.cpp
    )
    target_compile_definitions(iris PUBLIC IRIS_ENABLE_OMEMO=1)
    target_link_libraries(iris PRIVATE PkgConfig::OmemoC)
    list(APPEND XMPP_IM_HEADERS xmpp-im/xmpp_omemo.h xmpp-im/jingle-dtls-omemo.h
         xmpp-im/jingle-jet-omemo.h xmpp-im/jingle-sxe-omemo.h)
endif()

if(IRIS_ENABLE_JINGLE_SCTP)
    target_compile_definitions(iris PRIVATE JINGLE_SCTP)
    target_sources(iris PRIVATE
        xmpp-im/jingle-sctp.h
        xmpp-im/jingle-sctp.cpp
        xmpp-im/jingle-sctp-association_p.cpp
        xmpp-im/jingle-sctp-association_p.h
        xmpp-im/jingle-webrtc-datachannel_p.cpp
        xmpp-im/jingle-webrtc-datachannel_p.h
    )
    list(APPEND XMPP_IM_HEADERS xmpp-im/jingle-sctp.h)
endif()

if(QT_DEFAULT_MAJOR_VERSION LESS 6)
    target_sources(iris PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/blake2/blake2qt.cpp ${CMAKE_CURRENT_SOURCE_DIR}/blake2/blake2qt.h)
    if(B2_FOUND)
        message(STATUS "Building with system blake2 library")
        target_link_libraries(iris PRIVATE ${B2_LIBRARY})
    else()
        if(NOT IRIS_BUNDLED_QCA)
            message(STATUS "No system blake2 and bundled QCA is disabled. Expect slow hashing.")
        endif()
        target_sources(iris PRIVATE
            blake2/blake2b-ref.c
            blake2/blake2s-ref.c
        )
    endif()
endif()

if(IRIS_BUNDLED_QCA)
    add_dependencies(iris QcaProject)
    target_link_libraries(iris PRIVATE ${IRIS_QCA_TARGET})
    target_include_directories(iris PUBLIC
        "$<BUILD_INTERFACE:${Qca_INCLUDE_DIR}>"
        "$<INSTALL_INTERFACE:${IRIS_BUNDLED_QCA_INCLUDE_REL}>"
    )
else()
    # System QCA is a real public dependency because Iris public headers expose
    # QCA types. The selected target may be Qca3::Qca or Qca::Qca.
    target_link_libraries(iris PUBLIC ${IRIS_QCA_TARGET})
endif()

target_link_libraries(iris
    PRIVATE
        $<BUILD_INTERFACE:stringprep>
        $<BUILD_INTERFACE:irisnet>
        ZLIB::ZLIB
    PUBLIC
        Qt${QT_DEFAULT_MAJOR_VERSION}::Core
        Qt${QT_DEFAULT_MAJOR_VERSION}::Gui
        Qt${QT_DEFAULT_MAJOR_VERSION}::Network
        Qt${QT_DEFAULT_MAJOR_VERSION}::Xml
)

if(IRIS_ENABLE_DEBUG)
    target_compile_definitions(iris PRIVATE XMPP_TEST)
endif()

if(WIN32)
    target_compile_definitions(iris PRIVATE NOMINMAX)
endif()

target_compile_definitions(iris PUBLIC QSTRINGPREP_BUILDING)
target_sources(iris PRIVATE xmpp-im/linklocalservice.cpp)
if(IRIS_ENABLE_JDNS OR ANDROID OR IRIS_BUILD_LINKLOCAL_EXAMPLE)
    include(IrisJDns)
    iris_configure_jdns()
    target_compile_definitions(iris PRIVATE IRIS_HAVE_LINKLOCAL)
    target_link_libraries(iris PRIVATE "$<BUILD_INTERFACE:QJDns::QJDns>")
endif()

target_include_directories(iris
    PRIVATE
        ${iris_SOURCE_DIR}/src
    PUBLIC
        "$<BUILD_INTERFACE:${iris_SOURCE_DIR}/include>"
        "$<BUILD_INTERFACE:${iris_SOURCE_DIR}/include/iris>"
        "$<BUILD_INTERFACE:${iris_SOURCE_DIR}/include/iris/jid>"
        "$<INSTALL_INTERFACE:${IRIS_INSTALL_INCLUDE_ROOT}>"
        "$<INSTALL_INTERFACE:${IRIS_INSTALL_INCLUDEDIR}>"
        "$<INSTALL_INTERFACE:${IRIS_INSTALL_INCLUDEDIR}/jid>"
)

if (IRIS_ENABLE_INSTALL)
    install(FILES ${XMPP_JID_HEADERS}
        DESTINATION ${IRIS_INSTALL_INCLUDEDIR}/jid
    )
    install(FILES ${XMPP_CORE_HEADERS}
        DESTINATION ${IRIS_INSTALL_INCLUDEDIR}/xmpp-core
    )
    install(FILES ${XMPP_IM_HEADERS}
        DESTINATION ${IRIS_INSTALL_INCLUDEDIR}/xmpp-im
    )
endif()
