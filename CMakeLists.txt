cmake_minimum_required(VERSION 3.20)
project(xie C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type" FORCE)
endif()

add_executable(xie WIN32
  src/app/main.c
  src/core/blocks.c
  src/core/buffer.c
  src/core/fileio.c
  src/core/document.c
  src/core/undo.c
  src/ui/editor.c
  src/ui/sysfile.c
  src/ui/window.c
  src/ui/com_guids.c
)

target_include_directories(xie PRIVATE src)
target_compile_definitions(xie PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(xie PRIVATE -Wall -Wextra)
target_link_libraries(xie PRIVATE d2d1 dwrite imm32 ole32 uuid user32 gdi32 shell32 windowscodecs comdlg32)
target_link_options(xie PRIVATE -municode)

add_executable(test_core
  test/test_core.c
  src/core/blocks.c
  src/core/buffer.c
  src/core/fileio.c
  src/core/document.c
  src/core/undo.c
)
target_include_directories(test_core PRIVATE src)
target_compile_options(test_core PRIVATE -Wall -Wextra)
