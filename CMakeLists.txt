cmake_minimum_required(VERSION 3.20)
project(QingYan LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_FLAGS_RELEASE "-O2 -s")

# WebView2 SDK：默认取环境变量 WEBVIEW2_SDK，指向 nuget 解压目录（含 build/native/include）
if(NOT DEFINED WEBVIEW2_SDK)
  set(WEBVIEW2_SDK "$ENV{WEBVIEW2_SDK}" CACHE PATH "Microsoft.Web.WebView2 nuget 解压目录")
endif()

if(NOT EXISTS "${WEBVIEW2_SDK}/build/native/include/WebView2.h")
  message(FATAL_ERROR "找不到 WebView2 SDK，请设置 WEBVIEW2_SDK 环境变量指向 nuget 解压目录")
endif()

add_executable(QingYan WIN32
  src/main.cpp
  src/launcher.cpp
  src/util.cpp
  src/webview_host.cpp
  src/app.rc
)

target_include_directories(QingYan PRIVATE
  src
  "${WEBVIEW2_SDK}/build/native/include"
)

target_compile_definitions(QingYan PRIVATE
  UNICODE
  _UNICODE
  WIN32_LEAN_AND_MEAN
  NOMINMAX
)

target_link_libraries(QingYan PRIVATE
  ole32
  oleaut32
  uuid
  user32
  gdi32
  shell32
  shlwapi
  comctl32
  dwmapi
  windowscodecs
  advapi32
)

set_target_properties(QingYan PROPERTIES
  OUTPUT_NAME "QingYan"
  WIN32_EXECUTABLE TRUE
)

# WebView2Loader.dll 必须与 exe 同目录
if(EXISTS "${WEBVIEW2_SDK}/build/native/x64/WebView2Loader.dll")
  add_custom_command(TARGET QingYan POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${WEBVIEW2_SDK}/build/native/x64/WebView2Loader.dll"
      "$<TARGET_FILE_DIR:QingYan>/WebView2Loader.dll"
  )
endif()
