cmake_minimum_required(VERSION 3.20)
project(qm C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type" FORCE)
endif()

add_executable(qm WIN32
  src/app/main.c
  src/core/buffer.c
  src/ui/editor.c
  src/ui/window.c
  src/ui/com_guids.c
)

target_include_directories(qm PRIVATE src)
target_compile_definitions(qm PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(qm PRIVATE -Wall -Wextra)
target_link_libraries(qm PRIVATE d2d1 dwrite imm32 ole32 uuid user32 gdi32 shell32)
target_link_options(qm PRIVATE -municode)
