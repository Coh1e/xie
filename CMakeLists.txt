cmake_minimum_required(VERSION 3.20)
project(xie C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type" FORCE)
endif()

enable_language(RC)

# Embed the DPI-awareness manifest: without it the process is DPI-virtualized,
# GetDpiForWindow reports 96 and everything renders at 100% on a 150% display.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/xie_manifest.rc"
     "1 24 \"${CMAKE_CURRENT_SOURCE_DIR}/src/app/xie.manifest\"\n")

add_executable(xie WIN32
  src/app/main.c
  src/core/buffer.c
  src/ui/editor.c
  src/ui/window.c
  src/ui/com_guids.c
  "${CMAKE_CURRENT_BINARY_DIR}/xie_manifest.rc"
)

target_include_directories(xie PRIVATE src)
target_compile_definitions(xie PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(xie PRIVATE -Wall -Wextra)
target_link_libraries(xie PRIVATE d2d1 dwrite imm32 ole32 uuid user32 gdi32 shell32)
target_link_options(xie PRIVATE -municode)
