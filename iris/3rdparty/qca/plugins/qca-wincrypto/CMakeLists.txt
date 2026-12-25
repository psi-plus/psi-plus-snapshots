# QCA WinCrypto: Windows CNG (bcrypt.dll)

if(WIN32)
  enable_plugin("wincrypto")

  set(QCA_WINCRYPTO_SOURCES qca-wincrypto.cpp aesmodes.cpp aesmodes.h schannel.cpp native_tls.h native_keys.cpp native_keys.h rsa_codec.cpp rsa_codec.h dsa.cpp dsa.h dsa_context.cpp dh_context.cpp ../modp_groups.h)
  add_library(qca-wincrypto ${PLUGIN_TYPE} ${QCA_WINCRYPTO_SOURCES})
  target_sources(qca-wincrypto PRIVATE $<TARGET_OBJECTS:qca-portable-argon2id>)

  include(CheckCXXSourceCompiles)
  check_cxx_source_compiles("
    #include <windows.h>
    #define SECURITY_WIN32
    #include <security.h>
    #include <schannel.h>
    int main() {
      SEC_APPLICATION_PROTOCOLS protocols = {};
      SEC_APPLICATION_PROTOCOL_LIST list = {};
      list.ProtoNegoExt = SecApplicationProtocolNegotiationExt_ALPN;
      SecPkgContext_ApplicationProtocol result = {};
      return protocols.ProtocolListsSize + list.ProtocolListSize + result.ProtocolIdSize
        + SECBUFFER_APPLICATION_PROTOCOLS + SECPKG_ATTR_APPLICATION_PROTOCOL
        + SecApplicationProtocolNegotiationStatus_Success;
    }
  " QCA_HAVE_SCHANNEL_ALPN)
  check_cxx_source_compiles("
    #include <windows.h>
    #define SECURITY_WIN32
    #include <security.h>
    #include <schannel.h>
    int main() {
      SecPkgContext_SessionInfo session = {};
      return (session.dwFlags & SSL_SESSION_RECONNECT) + SECPKG_ATTR_SESSION_INFO;
    }
  " QCA_HAVE_SCHANNEL_SESSION_INFO)
  if(QCA_HAVE_SCHANNEL_SESSION_INFO)
    target_compile_definitions(qca-wincrypto PRIVATE QCA_HAVE_SCHANNEL_SESSION_INFO)
  endif()
  if(QCA_HAVE_SCHANNEL_ALPN)
    target_compile_definitions(qca-wincrypto PRIVATE QCA_HAVE_SCHANNEL_ALPN)
  endif()
  target_compile_definitions(qca-wincrypto PRIVATE NOMINMAX)
  target_link_libraries(qca-wincrypto Qt${QT_MAJOR_VERSION}::Core)
  target_link_libraries(qca-wincrypto ${QCA_LIB_NAME})
  target_link_libraries(qca-wincrypto bcrypt crypt32 secur32 ncrypt)

  if(NOT DEVELOPER_MODE)
    install(TARGETS qca-wincrypto
            LIBRARY DESTINATION "${QCA_CRYPTO_INSTALL_DIR}"
            ARCHIVE DESTINATION "${QCA_CRYPTO_INSTALL_DIR}"
            RUNTIME DESTINATION "${QCA_CRYPTO_INSTALL_DIR}")

    install_pdb(qca-wincrypto ${QCA_CRYPTO_INSTALL_DIR})
  endif()
else()
  disable_plugin("wincrypto")
endif()
