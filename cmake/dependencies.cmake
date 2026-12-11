# Explicit runtime source allowlists. No FetchContent, system protocol libraries,
# examples, tests, generators, or C++ dependencies enter normal builds.
set(dep "${CMAKE_CURRENT_SOURCE_DIR}/deps")
if(LITEWEBRTC_P2P)
set(juice_sources addr agent crc32 const_time conn conn_poll conn_thread conn_mux
  base64 hash hmac ice juice log random stun timestamp tcp turn udp)
foreach(name IN LISTS juice_sources)
  list(APPEND juice_files "${dep}/libjuice/src/${name}.c")
endforeach()
add_library(litewebrtc_juice STATIC ${juice_files})
target_include_directories(litewebrtc_juice PUBLIC "${dep}/libjuice/include"
  PRIVATE "${dep}/libjuice/include/juice" "${dep}/libjuice/src")
target_compile_definitions(litewebrtc_juice PUBLIC JUICE_STATIC PRIVATE NO_SERVER USE_NETTLE=0
  ICE_MAX_CANDIDATES_COUNT=8 JUICE_ENABLE_LOCALHOST_ADDRESS=1)
target_link_libraries(litewebrtc_juice PRIVATE Threads::Threads)
endif()

set(tls_sources aes asn1parse asn1write bignum bignum_core bignum_mod bignum_mod_raw
  block_cipher cipher cipher_wrap constant_time ctr_drbg ecdh ecdsa ecp ecp_curves
  entropy entropy_poll gcm md oid pk pk_ecc pk_wrap pkparse platform
  platform_util sha256 ssl_ciphersuites ssl_client ssl_msg ssl_tls ssl_tls12_client
  x509 x509_crt)
if(LITEWEBRTC_P2P)
  list(APPEND tls_sources pkwrite ssl_tls12_server x509_create x509write x509write_crt)
endif()
if(LITEWEBRTC_WS)
  list(APPEND tls_sources base64 pem rsa rsa_alt_helpers sha1 sha512)
endif()
foreach(name IN LISTS tls_sources)
  list(APPEND tls_files "${dep}/mbedtls/library/${name}.c")
endforeach()
add_library(litewebrtc_tls STATIC ${tls_files})
if(LITEWEBRTC_DEBUG_DTLS)
  target_sources(litewebrtc_tls PRIVATE "${dep}/mbedtls/library/debug.c"
    "${dep}/mbedtls/library/ssl_debug_helpers_generated.c")
  target_compile_definitions(litewebrtc_tls PUBLIC LITEWEBRTC_DEBUG_DTLS=1)
endif()
target_include_directories(litewebrtc_tls PUBLIC "${dep}/mbedtls/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/config" PRIVATE "${dep}/mbedtls/library")
target_compile_definitions(litewebrtc_tls PUBLIC MBEDTLS_CONFIG_FILE="litewebrtc_mbedtls_config.h"
  LITEWEBRTC_P2P=$<BOOL:${LITEWEBRTC_P2P}> LITEWEBRTC_WS=$<BOOL:${LITEWEBRTC_WS}>)

if(LITEWEBRTC_P2P AND LITEWEBRTC_DATA_CHANNEL)
  set(sctp_sources sctp_asconf sctp_auth sctp_bsd_addr sctp_callout sctp_cc_functions
    sctp_crc32 sctp_indata sctp_input sctp_output sctp_pcb sctp_peeloff sctp_sha1
    sctp_ss_functions sctp_sysctl sctp_timer sctp_userspace sctp_usrreq sctputil)
  foreach(name IN LISTS sctp_sources)
    list(APPEND sctp_files "${dep}/usrsctp/usrsctplib/netinet/${name}.c")
  endforeach()
  foreach(name user_environment user_mbuf user_recv_thread user_socket)
    list(APPEND sctp_files "${dep}/usrsctp/usrsctplib/${name}.c")
  endforeach()
  add_library(litewebrtc_sctp STATIC ${sctp_files})
  target_include_directories(litewebrtc_sctp PUBLIC "${dep}/usrsctp/usrsctplib")
  # AF_CONN only: remove native IPv4/IPv6 stacks and their raw-socket I/O paths.
  target_compile_definitions(litewebrtc_sctp PRIVATE __Userspace__ SCTP_SIMPLE_ALLOCATOR
    SCTP_PROCESS_LEVEL_LOCKS _GNU_SOURCE HAVE_SYS_QUEUE_H HAVE_STDATOMIC_H)
  target_compile_options(litewebrtc_sctp PRIVATE -Wno-address-of-packed-member)
  target_link_libraries(litewebrtc_sctp PRIVATE Threads::Threads)
endif()

if(LITEWEBRTC_P2P AND LITEWEBRTC_MEDIA)
  set(ENABLE_OPENSSL OFF)
  set(ENABLE_MBEDTLS OFF)
  set(ENABLE_NSS OFF)
  set(LIBSRTP_TEST_APPS OFF)
  set(ENABLE_WARNINGS_AS_ERRORS OFF)
  set(BUILD_SHARED_LIBS OFF)
  # Internal AES-ICM / HMAC-SHA1 is sufficient for the mandatory SRTP profile.
  # GCM is deliberately excluded here; DTLS uses the trimmed mbedTLS GCM.
  add_subdirectory(deps/libsrtp EXCLUDE_FROM_ALL)
endif()
