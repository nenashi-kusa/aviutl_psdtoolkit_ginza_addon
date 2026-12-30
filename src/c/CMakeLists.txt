cmake_minimum_required(VERSION 3.10)

add_subdirectory(3rd/ovbase)
add_subdirectory(3rd/ovutil)

set(LUA51_PLATFORM i686)
set(LUA51_URL "https://github.com/oov/lua-5.1.5/releases/download/v5.1.5/lua_v5.1.5_${LUA51_PLATFORM}.zip")
string(REGEX MATCH "[^/]+$" LUA51_ARCHIVE_NAME "${LUA51_URL}")
set(LUA51_SHA256 "6a5cdea7f3f89fb0667c34d92725624810c77216674a5dcbe7d1407330b1973c")
set(LUA51_ARCHIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}/${LUA51_ARCHIVE_NAME}")
set(LUA51_DIR "${CMAKE_CURRENT_BINARY_DIR}/lua51")
set(LUA51_DLL "${LUA51_DIR}/bin/lua51.dll")
set(LUA51_INCLUDE "${LUA51_DIR}/include")
if(NOT EXISTS "${LUA51_DLL}")
  if(EXISTS "${LUA51_ARCHIVE_PATH}")
    file(SHA256 "${LUA51_ARCHIVE_PATH}" LUA51_ARCHIVE_HASH)
    if(NOT LUA51_ARCHIVE_HASH STREQUAL LUA51_SHA256)
      file(REMOVE "${LUA51_ARCHIVE_PATH}")
    endif()
  endif()
  if(NOT EXISTS "${LUA51_ARCHIVE_PATH}")
    file(DOWNLOAD "${LUA51_URL}" "${LUA51_ARCHIVE_PATH}"
      EXPECTED_HASH SHA256=${LUA51_SHA256}
      STATUS LUA51_DOWNLOAD_STATUS)
    list(GET LUA51_DOWNLOAD_STATUS 0 LUA51_DOWNLOAD_CODE)
    if(NOT LUA51_DOWNLOAD_CODE EQUAL 0)
      list(GET LUA51_DOWNLOAD_STATUS 1 LUA51_DOWNLOAD_MESSAGE)
      file(REMOVE "${LUA51_ARCHIVE_PATH}")
      message(FATAL_ERROR "Failed to download Lua 5.1.5: ${LUA51_DOWNLOAD_MESSAGE}")
    endif()
  endif()
  file(MAKE_DIRECTORY "${LUA51_DIR}")
  execute_process(
    COMMAND ${CMAKE_COMMAND} -E tar xf ${LUA51_ARCHIVE_PATH}
    WORKING_DIRECTORY "${LUA51_DIR}"
    RESULT_VARIABLE LUA51_EXTRACT_RESULT
  )
  if(NOT LUA51_EXTRACT_RESULT EQUAL 0)
    message(FATAL_ERROR "Failed to extract ${LUA51_ARCHIVE_PATH}: ${LUA51_EXTRACT_RESULT}")
  endif()
  if(NOT EXISTS "${LUA51_DLL}")
    message(FATAL_ERROR "Lua 5.1.5 runtime was not found after extraction: ${LUA51_DLL}")
  endif()
endif()

add_library(psdtoolkit_intf INTERFACE)
target_include_directories(psdtoolkit_intf INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${LUA51_INCLUDE}"
)
target_compile_definitions(psdtoolkit_intf INTERFACE
  _WIN32_WINNT=0x0502
  _WINDOWS
  $<$<CONFIG:Release>:NDEBUG>
)
target_compile_options(psdtoolkit_intf INTERFACE
  -std=c11
  -mstackrealign
  -Wall
  -Wextra
  -Werror
  -Wno-unused-parameter
  -ffunction-sections
  -fdata-sections
  $<$<CONFIG:Release>:-O2>
)
target_link_options(psdtoolkit_intf INTERFACE
  -fuse-ld=lld
  -Wl,--gc-sections
  $<$<CONFIG:Release>:-s>
)

add_subdirectory(wordwrap)
add_subdirectory(kerning)

add_library(psdtoolkit_ginza_native SHARED
  ginza_native.c
  ginza_aviutl_stub.c
  luafuncs_wordwrap.c
  luautil.c
  error_ptk.c
  ginza_native.rc
)

add_library(ginza_warmup SHARED
  ginza_warmup.c
)
set_target_properties(ginza_warmup PROPERTIES
  OUTPUT_NAME "GinzaWarmup"
  PREFIX ""
  SUFFIX ".auf"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out"
)
target_link_libraries(ginza_warmup PRIVATE
  psdtoolkit_intf
  user32
  gdi32
)
set_target_properties(psdtoolkit_ginza_native PROPERTIES
  OUTPUT_NAME "PSDToolKitGinzaNative"
  PREFIX ""
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out/script/PSDToolKit"
)
target_link_libraries(psdtoolkit_ginza_native PRIVATE
  psdtoolkit_intf
  "${LUA51_DLL}"
  -Wl,-delayload,lua51.dll
  ovbase
  ovutil
  kerning
  wordwrap
  version
)
