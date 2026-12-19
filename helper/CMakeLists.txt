# liblokinet_helper.so: standalone GPLv3 helper program for the app (Phase 5, HELPER_CONTRACT v1).
# A PIE executable with a lib*.so name so Android extracts it to nativeLibraryDir; liblokinet and all
# dependencies are linked in statically (no liblokinet.so needed at run time).

add_executable(lokinet_helper lokinet_helper.cpp ${PROJECT_SOURCE_DIR}/llarp/lokinet_shared.cpp)
target_include_directories(lokinet_helper PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(lokinet_helper PRIVATE lokinet-amalgum nlohmann_json::nlohmann_json Threads::Threads)
target_compile_definitions(lokinet_helper PRIVATE
  HELPER_VERSION="${lokinet_VERSION_MAJOR}.${lokinet_VERSION_MINOR}.${lokinet_VERSION_PATCH}-${LOKINET_VERSION_TAG}")
set_target_properties(lokinet_helper PROPERTIES
  OUTPUT_NAME lokinet_helper
  PREFIX "lib"
  SUFFIX ".so"
  POSITION_INDEPENDENT_CODE ON)
target_link_options(lokinet_helper PRIVATE -pie -Wl,--gc-sections)
if(ANDROID)
  target_link_options(lokinet_helper PRIVATE -Wl,-z,max-page-size=16384)
endif()
