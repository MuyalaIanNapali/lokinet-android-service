# Test tools (built with -DLOKINET_BUILD_TOOLS=ON), for host and Android.

add_executable(lokinet-probe lokinet-probe.cpp)
target_link_libraries(lokinet-probe PRIVATE liblokinet lokinet-base-internal)

# Offline test of the TCP-over-QUIC splice code; uses internal headers.
add_executable(tunnel-loopback-test tunnel-loopback-test.cpp)
target_link_libraries(tunnel-loopback-test PRIVATE liblokinet lokinet-base-internal)

if(ANDROID)
  # Plain executables run over `adb shell`; make them position independent and statically linked
  # against everything except bionic.
  foreach(t lokinet-probe tunnel-loopback-test)
    target_link_options(${t} PRIVATE -static-libstdc++)
  endforeach()
endif()
