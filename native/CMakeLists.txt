cmake_minimum_required(VERSION 3.19)
project(AirTizenCore C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(CTest)

option(AIRTIZEN_BUILD_NACL_MODULE "Build the complete WGT-embedded NaCl receiver" OFF)
option(AIRTIZEN_BUILD_TIZEN_SERVICE "Build service_app executable (requires Tizen native SDK)" OFF)

if(AIRTIZEN_BUILD_NACL_MODULE)
  include_directories(SYSTEM "$ENV{NACL_SDK_ROOT}/include" "$ENV{NACL_SDK_ROOT}/include/newlib")
endif()

set(AIRPLAY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/AirPlayServerLib/lib")
set(AIRPLAY_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated-airplay")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/prepare_donor_sources.py")
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/prepare_donor_sources.py"
          "${AIRPLAY_DIR}" "${AIRPLAY_GENERATED_DIR}"
  COMMAND_ERROR_IS_FATAL ANY
)
include_directories(
  include
  ports
  "${AIRPLAY_GENERATED_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/AirPlayServerLib/include"
  "${AIRPLAY_DIR}"
  "${AIRPLAY_DIR}/fdk-aac/libAACdec/include"
  "${AIRPLAY_DIR}/fdk-aac/libAACenc/include"
  "${AIRPLAY_DIR}/fdk-aac/libFDK/include"
  "${AIRPLAY_DIR}/fdk-aac/libMpegTPDec/include"
  "${AIRPLAY_DIR}/fdk-aac/libMpegTPEnc/include"
  "${AIRPLAY_DIR}/fdk-aac/libPCMutils/include"
  "${AIRPLAY_DIR}/fdk-aac/libSBRdec/include"
  "${AIRPLAY_DIR}/fdk-aac/libSBRenc/include"
  "${AIRPLAY_DIR}/fdk-aac/libSYS/include"
)

# Donor CMake files contain decoder/support sources omitted by the old glob.
if(BUILD_TESTING AND NOT AIRTIZEN_BUILD_NACL_MODULE AND NOT AIRTIZEN_BUILD_TIZEN_SERVICE)
  add_subdirectory("${AIRPLAY_DIR}/fdk-aac" fdk-aac)
endif()
add_subdirectory("${AIRPLAY_DIR}/playfair" playfair)
add_subdirectory("${AIRPLAY_DIR}/plist" plist)

file(GLOB AIRPLAY_LIB_SRC
  "${AIRPLAY_DIR}/*.c"
  "${AIRPLAY_DIR}/crypto/*.c"
  "${AIRPLAY_DIR}/curve25519/*.c"
  "${AIRPLAY_DIR}/ed25519/*.c"
)
# AirTizen provides mDNS itself. airplay.c is video-only and contains C++ syntax.
list(FILTER AIRPLAY_LIB_SRC EXCLUDE REGEX "/(airplay|dnssd)\\.c$")
list(FILTER AIRPLAY_LIB_SRC EXCLUDE REGEX "/(raop|raop_buffer|raop_rtp_mirror)\\.c$")
list(APPEND AIRPLAY_LIB_SRC
  "${AIRPLAY_GENERATED_DIR}/raop.generated.c"
  "${AIRPLAY_GENERATED_DIR}/raop_buffer.generated.c"
  "${AIRPLAY_GENERATED_DIR}/raop_rtp_mirror.generated.c"
)

# The bundled fixed-point codec and ref10 crypto require wrapping signed arithmetic.
# Make that arithmetic part of the compiler contract instead of allowing optimizers
# to assume it never overflows. Sanitizers remain enabled; no diagnostic suppression.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  if(TARGET fdk-aac)
    target_compile_options(fdk-aac PRIVATE -fwrapv)
  endif()
  target_compile_options(playfair PRIVATE -fwrapv)
  set_source_files_properties(${AIRPLAY_LIB_SRC} PROPERTIES COMPILE_OPTIONS "-fwrapv")
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
set(AIRTIZEN_MEDIA_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/../../.airtizen-deps/media" CACHE PATH "Target FFmpeg installation prefix")
set(ENV{PKG_CONFIG_PATH} "${AIRTIZEN_MEDIA_PREFIX}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
pkg_check_modules(AIRTIZEN_AVCODEC REQUIRED IMPORTED_TARGET libavformat>=61 libavcodec>=61 libavutil>=59)
# FFmpeg's DTS encoder mixes the right rear into the LFE; see the script.
execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patch-ffmpeg-dts-lfe.py
  "${pkgcfg_lib_AIRTIZEN_AVCODEC_avcodec}" RESULT_VARIABLE AIRTIZEN_DTS_PATCH)
if(NOT AIRTIZEN_DTS_PATCH EQUAL 0)
  message(FATAL_ERROR "Could not fix FFmpeg's DTS channel table")
endif()

# Mbed TLS for the phone remote's HTTPS, with AirTizen's own minimal configuration.
file(GLOB AIRTIZEN_MBEDTLS_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/mbedtls/library/*.c")
add_library(airtizen_mbedtls STATIC ${AIRTIZEN_MBEDTLS_SRC})
target_include_directories(airtizen_mbedtls SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/mbedtls/include" mbedtls)
target_compile_definitions(airtizen_mbedtls PUBLIC "MBEDTLS_CONFIG_FILE=\"airtizen_mbedtls_config.h\"")
target_link_libraries(airtizen_mbedtls PUBLIC Threads::Threads)

add_library(airtizen_core STATIC
  src/airtizen_core.c
  src/airtizen_eq.c
  src/airtizen_bitstream.c
  src/airtizen_hls.c
  src/airtizen_dacp.c
  src/airtizen_govee.c
  src/airtizen_wled.c
  src/airtizen_dlna.c
  src/airtizen_snapcast.c
  src/airtizen_mqtt.c
  src/airtizen_testsignal.c
  src/airtizen_tls.c
  src/airtizen_phone.c
  src/airtizen_apple_challenge.c
  src/airtizen_json.c
  src/airtizen_alac.c
  src/airtizen_aac.c
  src/airtizen_h264.c
  src/airtizen_video.c
  src/airtizen_photo.c
  src/airtizen_playback.c
  src/airtizen_metadata.c
  src/airtizen_mdns.c
  ports/tizen_audio_output.c
  ports/tizen_socket_backend.c
  ${AIRPLAY_LIB_SRC}
)
target_link_libraries(airtizen_core PRIVATE Threads::Threads playfair plist m PkgConfig::AIRTIZEN_AVCODEC PUBLIC airtizen_mbedtls)

add_library(airtizen_runtime_lib STATIC
  src/airtizen_runtime.c
  src/airtizen_control_http.c
)
target_compile_definitions(airtizen_runtime_lib PRIVATE AIRTIZEN_RUNTIME_NO_MAIN=1)
target_link_libraries(airtizen_runtime_lib PUBLIC airtizen_core Threads::Threads)

if(AIRTIZEN_BUILD_NACL_MODULE)
  if(AIRTIZEN_BUILD_TIZEN_SERVICE)
    message(FATAL_ERROR "NaCl and native ServiceApp are different build targets")
  endif()
  set(NACL_SDK "$ENV{NACL_SDK_ROOT}")
  add_executable(airtizen_receiver nacl/receiver_module.cc nacl/audio_queue.c)
  set_target_properties(airtizen_receiver PROPERTIES SUFFIX ".nexe")
  target_include_directories(airtizen_receiver PRIVATE "${NACL_SDK}/include" nacl)
  target_link_directories(airtizen_receiver PRIVATE "${NACL_SDK}/lib/clang-newlib_arm/Release")
  # Socket references also originate in airtizen_core. Listing nacl_io only on
  # the executable placed it BEFORE that static archive, so newlib's ENOSYS
  # stubs silently satisfied getsockname/getaddrinfo/recvfrom/sendto instead.
  # Express the dependency where it originates, after every receiver archive.
  set(AIRTIZEN_NACL_IO_LIBRARY "" CACHE FILEPATH "Pepper47 runtime with Samsung UDP fixes")
  if(NOT EXISTS "${AIRTIZEN_NACL_IO_LIBRARY}")
    message(FATAL_ERROR "Build the corrected UDP runtime using scripts/build-nacl-receiver.sh")
  endif()
  target_link_libraries(airtizen_core PUBLIC "${AIRTIZEN_NACL_IO_LIBRARY}" ppapi_cpp ppapi pthread)
  target_link_libraries(airtizen_receiver PRIVATE airtizen_runtime_lib m)
  # Keep the browser entry points as explicit roots even with section GC/LTO.
  target_link_options(airtizen_receiver PRIVATE
    "-Wl,--undefined=PPP_InitializeModule,--undefined=PPP_GetInterface,--undefined=PPP_ShutdownModule,--undefined=airtizen_nacl_udp_multicast_v1")
else()
  add_executable(airtizen_runtime src/airtizen_runtime.c src/airtizen_control_http.c)
  target_link_libraries(airtizen_runtime PRIVATE airtizen_core Threads::Threads)
endif()

if(AIRTIZEN_BUILD_TIZEN_SERVICE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(TIZEN_SERVICE REQUIRED IMPORTED_TARGET service-app dlog audio-io)
  # Compile the audio boundary and status for Tizen, not the Linux test sink.
  target_compile_definitions(airtizen_core PRIVATE __TIZEN__=1)
  target_compile_definitions(airtizen_runtime_lib PRIVATE __TIZEN__=1)
  target_compile_definitions(airtizen_runtime PRIVATE __TIZEN__=1)
  target_link_libraries(airtizen_core PRIVATE PkgConfig::TIZEN_SERVICE)
  add_executable(airtizen_tizen_service src/airtizen_tizen_service.c)
  target_link_libraries(airtizen_tizen_service PRIVATE airtizen_runtime_lib PkgConfig::TIZEN_SERVICE)
endif()

if(BUILD_TESTING AND NOT AIRTIZEN_BUILD_TIZEN_SERVICE AND NOT AIRTIZEN_BUILD_NACL_MODULE)
  add_executable(airtizen_apple_challenge_test ../tests/test_apple_challenge.c)
  target_link_libraries(airtizen_apple_challenge_test PRIVATE airtizen_core)
  target_compile_options(airtizen_apple_challenge_test PRIVATE -UNDEBUG)
  add_test(NAME apple_challenge_vectors COMMAND airtizen_apple_challenge_test)
  add_executable(airtizen_http_response_test ../tests/test_http_response.c "${AIRPLAY_DIR}/http_response.c")
  target_compile_options(airtizen_http_response_test PRIVATE -UNDEBUG)
  target_link_options(airtizen_http_response_test PRIVATE "-Wl,--wrap=malloc,--wrap=realloc")
  add_test(NAME bounded_handshake_response COMMAND airtizen_http_response_test)
  add_executable(airtizen_mdns_sandbox_test ../tests/test_mdns_sandbox.c src/airtizen_mdns.c src/airtizen_dacp.c)
  target_link_libraries(airtizen_mdns_sandbox_test PRIVATE Threads::Threads)
  target_compile_options(airtizen_mdns_sandbox_test PRIVATE -UNDEBUG)
  target_link_options(airtizen_mdns_sandbox_test PRIVATE "-Wl,--wrap=socket,--wrap=setsockopt,--wrap=bind,--wrap=sendto")
  add_test(NAME mdns_ppapi_lifecycle COMMAND airtizen_mdns_sandbox_test)
  set_tests_properties(mdns_ppapi_lifecycle PROPERTIES TIMEOUT 5)
  add_executable(airtizen_photo_test ../tests/test_photo.c src/airtizen_photo.c)
  target_link_libraries(airtizen_photo_test PRIVATE Threads::Threads)
  target_compile_options(airtizen_photo_test PRIVATE -UNDEBUG)
  add_test(NAME photo_cache_and_bounds COMMAND airtizen_photo_test)
  add_executable(airtizen_nacl_platform_test ../tests/test_nacl_platform.c)
  target_link_libraries(airtizen_nacl_platform_test PRIVATE airtizen_core)
  target_compile_options(airtizen_nacl_platform_test PRIVATE -UNDEBUG)
  add_test(NAME nacl_platform_and_audio_teardown COMMAND airtizen_nacl_platform_test)
  set_tests_properties(nacl_platform_and_audio_teardown PROPERTIES TIMEOUT 5)
  add_executable(airtizen_nacl_audio_test ../tests/test_nacl_audio.c nacl/audio_queue.c)
  target_include_directories(airtizen_nacl_audio_test PRIVATE nacl)
  target_link_libraries(airtizen_nacl_audio_test PRIVATE Threads::Threads m)
  target_compile_options(airtizen_nacl_audio_test PRIVATE -UNDEBUG)
  add_test(NAME nacl_audio_queue COMMAND airtizen_nacl_audio_test)
  add_executable(airtizen_bitstream_test ../tests/test_bitstream.c src/airtizen_bitstream.c src/airtizen_testsignal.c)
  target_include_directories(airtizen_bitstream_test PRIVATE include)
  target_link_libraries(airtizen_bitstream_test PRIVATE Threads::Threads m PkgConfig::AIRTIZEN_AVCODEC)
  target_compile_options(airtizen_bitstream_test PRIVATE -UNDEBUG)
  target_compile_definitions(airtizen_bitstream_test PRIVATE AIRTIZEN_BITSTREAM_TEST=1)
  add_test(NAME bitstream_ac3_dts COMMAND airtizen_bitstream_test)
  add_test(NAME bitstream_speakers COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../tests/test_channels.py $<TARGET_FILE:airtizen_bitstream_test>)
  add_executable(airtizen_phone_test ../tests/test_phone.c src/airtizen_phone.c)
  target_link_libraries(airtizen_phone_test PRIVATE Threads::Threads)
  target_compile_definitions(airtizen_phone_test PRIVATE AIRTIZEN_PHONE_TEST)
  target_compile_options(airtizen_phone_test PRIVATE -UNDEBUG)
  add_test(NAME phone_sign_in COMMAND airtizen_phone_test)
  add_executable(airtizen_eq_test ../tests/test_eq.c src/airtizen_eq.c)
  target_link_libraries(airtizen_eq_test PRIVATE Threads::Threads m)
  target_compile_options(airtizen_eq_test PRIVATE -UNDEBUG)
  add_test(NAME graphic_eq_32_band COMMAND airtizen_eq_test)
  add_executable(airtizen_hls_test ../tests/test_hls.c src/airtizen_hls.c)
  target_link_libraries(airtizen_hls_test PRIVATE Threads::Threads)
  target_compile_options(airtizen_hls_test PRIVATE -UNDEBUG)
  add_test(NAME airplay_hls_youtube COMMAND airtizen_hls_test)
  add_executable(airtizen_govee_test ../tests/test_govee.c)
  target_link_libraries(airtizen_govee_test PRIVATE Threads::Threads m)
  target_compile_options(airtizen_govee_test PRIVATE -UNDEBUG)
  add_test(NAME govee_album_lights COMMAND airtizen_govee_test)
  add_executable(airtizen_wled_test ../tests/test_wled.c)
  target_link_libraries(airtizen_wled_test PRIVATE Threads::Threads m)
  target_compile_options(airtizen_wled_test PRIVATE -UNDEBUG)
  add_test(NAME wled_album_lights COMMAND airtizen_wled_test)
  add_executable(airtizen_dlna_test ../tests/test_dlna.c)
  target_link_libraries(airtizen_dlna_test PRIVATE Threads::Threads m)
  target_compile_options(airtizen_dlna_test PRIVATE -UNDEBUG)
  add_test(NAME dlna_renderer COMMAND airtizen_dlna_test)
  add_executable(airtizen_snapcast_test ../tests/test_snapcast.c)
  target_link_libraries(airtizen_snapcast_test PRIVATE Threads::Threads m PkgConfig::AIRTIZEN_AVCODEC)
  target_compile_options(airtizen_snapcast_test PRIVATE -UNDEBUG)
  add_test(NAME snapcast_client COMMAND airtizen_snapcast_test)
  add_executable(airtizen_testsignal_test ../tests/test_testsignal.c src/airtizen_testsignal.c)
  target_link_libraries(airtizen_testsignal_test PRIVATE Threads::Threads m)
  target_compile_options(airtizen_testsignal_test PRIVATE -UNDEBUG)
  add_test(NAME test_signals COMMAND airtizen_testsignal_test)
  add_executable(airtizen_mqtt_test ../tests/test_mqtt.c)
  target_link_libraries(airtizen_mqtt_test PRIVATE Threads::Threads)
  target_compile_options(airtizen_mqtt_test PRIVATE -UNDEBUG)
  add_test(NAME mqtt_client COMMAND airtizen_mqtt_test)
  set_tests_properties(govee_album_lights PROPERTIES TIMEOUT 60)
  add_executable(airtizen_dacp_test ../tests/test_dacp.c src/airtizen_dacp.c)
  target_link_libraries(airtizen_dacp_test PRIVATE Threads::Threads)
  target_compile_options(airtizen_dacp_test PRIVATE -UNDEBUG)
  add_test(NAME dacp_remote_control COMMAND airtizen_dacp_test)
  set_tests_properties(dacp_remote_control PROPERTIES TIMEOUT 15)
  add_executable(airtizen_core_test ../tests/test_core.c src/airtizen_core.c src/airtizen_eq.c src/airtizen_bitstream.c src/airtizen_hls.c src/airtizen_dacp.c src/airtizen_json.c src/airtizen_h264.c src/airtizen_video.c src/airtizen_metadata.c src/airtizen_photo.c src/airtizen_playback.c)
  target_link_libraries(airtizen_core_test PRIVATE Threads::Threads m PkgConfig::AIRTIZEN_AVCODEC)
  # Assertions remain enabled even when the application is built in Release mode.
  target_compile_options(airtizen_core_test PRIVATE -UNDEBUG)
  add_executable(airtizen_codec_test ../tests/test_codec.c)
  target_link_libraries(airtizen_codec_test PRIVATE airtizen_core fdk-aac)
  target_compile_options(airtizen_codec_test PRIVATE -UNDEBUG)
  add_executable(airtizen_alac_test ../tests/test_alac.c)
  target_link_libraries(airtizen_alac_test PRIVATE airtizen_core)
  target_compile_options(airtizen_alac_test PRIVATE -UNDEBUG)
  target_compile_definitions(airtizen_alac_test PRIVATE AIRTIZEN_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures")
  add_executable(airtizen_h264_sps_test ../tests/test_h264_sps.c src/airtizen_h264.c)
  target_link_libraries(airtizen_h264_sps_test PRIVATE PkgConfig::AIRTIZEN_AVCODEC)
  target_compile_options(airtizen_h264_sps_test PRIVATE -UNDEBUG)
  target_compile_definitions(airtizen_h264_sps_test PRIVATE AIRTIZEN_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures")
  add_test(NAME h264_low_latency_sps COMMAND airtizen_h264_sps_test)
  # The mirroring decoder host on a simulated PPAPI; its headers all stand for ppapi_sim.h.
  set(SIM_DIR "${CMAKE_CURRENT_BINARY_DIR}/ppapi-sim")
  foreach(header GLES2/gl2.h GLES2/gl2ext.h ppapi/c/ppb_opengles2.h ppapi/c/pp_errors.h ppapi/cpp/video_decoder.h ppapi/cpp/core.h
      ppapi/cpp/graphics_3d.h ppapi/cpp/instance.h ppapi/cpp/module.h ppapi/cpp/var.h ppapi/utility/completion_callback_factory.h)
    file(WRITE "${SIM_DIR}/${header}" "#include \"ppapi_sim.h\"\n")
  endforeach()
  add_executable(airtizen_video_host_test ../tests/test_video_host.cc)
  target_include_directories(airtizen_video_host_test PRIVATE "${SIM_DIR}" ../tests/fixtures/ppapi nacl include)
  target_link_libraries(airtizen_video_host_test PRIVATE Threads::Threads)
  target_compile_options(airtizen_video_host_test PRIVATE -UNDEBUG -Wno-reorder)
  add_test(NAME mirror_decoder_changes COMMAND airtizen_video_host_test)
  add_executable(airtizen_video_test ../tests/test_video.c)
  target_link_libraries(airtizen_video_test PRIVATE airtizen_runtime_lib PkgConfig::AIRTIZEN_AVCODEC)
  target_compile_options(airtizen_video_test PRIVATE -UNDEBUG)
  target_compile_definitions(airtizen_video_test PRIVATE AIRTIZEN_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures")
  # Exercise the real receive loop over loopback TCP with an identity crypto seam.
  # The encrypted_mirror_transport test separately validates the real AES fixture.
  add_executable(airtizen_mirror_reconnect_test ../tests/test_mirror_reconnect.c
    src/airtizen_h264.c "${AIRPLAY_DIR}/byteutils.c")
  target_link_libraries(airtizen_mirror_reconnect_test PRIVATE Threads::Threads)
  target_compile_options(airtizen_mirror_reconnect_test PRIVATE -UNDEBUG)
  add_test(NAME mirror_reconnect_and_clock_reset COMMAND airtizen_mirror_reconnect_test)
  set_tests_properties(mirror_reconnect_and_clock_reset PROPERTIES TIMEOUT 10)
  add_executable(airtizen_mirror_test ../tests/test_mirror_transport.c)
  target_link_libraries(airtizen_mirror_test PRIVATE airtizen_core)
  target_compile_options(airtizen_mirror_test PRIVATE -UNDEBUG)
  add_executable(airtizen_metadata_test ../tests/test_metadata.c src/airtizen_metadata.c)
  target_link_libraries(airtizen_metadata_test PRIVATE Threads::Threads)
  target_compile_options(airtizen_metadata_test PRIVATE -UNDEBUG)
  add_test(NAME music_metadata COMMAND airtizen_metadata_test)
  add_test(NAME encrypted_mirror_transport COMMAND airtizen_mirror_test)
  set_tests_properties(encrypted_mirror_transport PROPERTIES TIMEOUT 10)
  add_test(NAME fragmented_h264 COMMAND airtizen_video_test)
  add_test(NAME encrypted_alac COMMAND airtizen_alac_test)
  add_test(NAME encrypted_aac COMMAND airtizen_codec_test)
  add_test(NAME core_callbacks COMMAND airtizen_core_test)
  add_test(NAME runtime_integration COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tests/test_runtime.py")
  set_tests_properties(runtime_integration PROPERTIES ENVIRONMENT "AIRTIZEN_BINARY=$<TARGET_FILE:airtizen_runtime>" TIMEOUT 60)
endif()
