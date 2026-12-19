# Test tools (built with -DLOKINET_BUILD_TOOLS=ON), for host and Android.

add_executable(lokinet-probe lokinet-probe.c)
target_link_libraries(lokinet-probe PRIVATE lokinet-shared Threads::Threads)
target_include_directories(lokinet-probe PRIVATE ${PROJECT_SOURCE_DIR}/include)
# Find liblokinet.so next to the executable (adb push both into one directory).
set_target_properties(lokinet-probe PROPERTIES BUILD_RPATH "$ORIGIN;${CMAKE_BINARY_DIR}/llarp" INSTALL_RPATH "$ORIGIN")
