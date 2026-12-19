# Self-contained shared library for Android apps: liblokinet-android.so
#
# Bundles the embedded liblokinet (the lokinet::Lokinet C++ API from include/lokinet.hpp) together
# with all of its statically built dependencies (libquic, gnutls, ngtcp2, libevent, sodium, zstd,
# oxen-logging/fmt/spdlog, ...) into a single .so that an Android app can load and link its own JNI
# glue against.  Built with ANDROID_STL=c++_static, so the app's JNI code should also use
# c++_static (or be compiled into this same library) to avoid mixing C++ runtimes.

add_library(lokinet-android SHARED lokinet_android.cpp)

# Pull in every object of liblokinet so the full public API is exported, not just what
# lokinet_android.cpp happens to reference.
target_link_libraries(lokinet-android PRIVATE
  -Wl,--whole-archive liblokinet -Wl,--no-whole-archive
  liblokinet
  log)

target_link_options(lokinet-android PRIVATE -Wl,--no-undefined -Wl,--gc-sections)

set_target_properties(lokinet-android PROPERTIES OUTPUT_NAME lokinet-android)

install(TARGETS lokinet-android LIBRARY DESTINATION lib)
install(FILES ${PROJECT_SOURCE_DIR}/include/lokinet.hpp DESTINATION include)
