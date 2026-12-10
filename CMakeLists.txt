cmake_minimum_required(VERSION 3.20)
project(xie C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type" FORCE)
endif()

set(XIE_CORE_SOURCES
  src/core/blocks.c
  src/core/buffer.c
  src/core/display.c
  src/core/fileio.c
  src/core/index.c
  src/core/document.c
  src/core/undo.c
  src/core/vault.c
)

add_executable(xie WIN32
  src/app/main.c
  ${XIE_CORE_SOURCES}
  src/ui/editor.c
  src/ui/panels.c
  src/ui/preview.c
  src/ui/settings.c
  src/ui/sysfile.c
  src/ui/tree.c
  src/ui/window.c
  src/ui/com_guids.c
)

target_include_directories(xie PRIVATE src)
target_compile_definitions(xie PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(xie PRIVATE -Wall -Wextra)
target_link_libraries(xie PRIVATE d2d1 dwrite imm32 ole32 uuid user32 gdi32 shell32 windowscodecs comdlg32 psapi)
target_link_options(xie PRIVATE -municode)

add_executable(test_core
  test/test_core.c
  ${XIE_CORE_SOURCES}
)
target_include_directories(test_core PRIVATE src)
target_compile_options(test_core PRIVATE -Wall -Wextra)
# The fuzz mode samples its own private bytes (SPEC §3 memory criterion).
target_link_libraries(test_core PRIVATE psapi)

# CTest entries for the headless checks. `ctest --test-dir build` is the CMake
# way to run them; check.ps1 drives `core` through ctest and `smoke` through the
# smoke-check target below.
enable_testing()
add_test(NAME core COMMAND test_core)
add_test(NAME smoke COMMAND xie --smoke)

# Verification steps as build targets (AGENTS: tooling is a CMake target).
# check.ps1 runs all four as part of the gate; by hand:
#   cmake --build build --target smoke-check
#   cmake --build build --target bench-check     (writes build/bench.txt)
#   cmake --build build --target fuzz-check      (30 s headless fuzz)
#   cmake --build build --target fuzz-10m        (the acceptance run)
# bench-check exits non-zero when any SPEC §3 budget fails (keystroke, open,
# frames, memory, cold start) or a bench row cannot be written; it also gates
# the M4 10k-file scan budgets. check.ps1 only orchestrates the targets.
add_custom_target(smoke-check
  COMMAND $<TARGET_FILE:xie> --smoke
  DEPENDS xie
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  COMMENT "running xie --smoke (headless self-check)"
  USES_TERMINAL)

add_custom_target(bench-check
  COMMAND $<TARGET_FILE:xie> --bench
  DEPENDS xie
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  COMMENT "running xie --bench (budgets, writes bench.txt)"
  USES_TERMINAL)

add_custom_target(fuzz-check
  COMMAND $<TARGET_FILE:test_core> --fuzz 30
  DEPENDS test_core
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  COMMENT "headless core fuzz for 30 s (block/undo/index invariants, leak envelope)"
  USES_TERMINAL)

add_custom_target(fuzz-10m
  COMMAND $<TARGET_FILE:test_core> --fuzz 600
  DEPENDS test_core
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  COMMENT "headless core fuzz for 10 minutes (SPEC §3 acceptance run)"
  USES_TERMINAL)

add_custom_target(ime-soak
  COMMAND $<TARGET_FILE:xie> --ime-soak 600
  DEPENDS xie
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  COMMENT "headless IME/composition soak for 10 minutes (SPEC §3 acceptance run)"
  USES_TERMINAL)

# --- checks used by the commit gate -----------------------------------------
# UTF-8: a text file written back with the ANSI code page is invalid UTF-8, and
# an editor that replaces bad bytes hides the damage (ticket #2). The walker
# skips .git and build* directories plus binary file extensions.
#
# ALL: a corrupted source file still compiles when the bad bytes are in comments
# (a shell rewrite can do that), so the default build checks encoding too. It
# costs a few milliseconds and turns the damage into the next build failing,
# instead of a much later gate surprise.
add_executable(check_utf8 EXCLUDE_FROM_ALL tools/check_utf8.c)
target_compile_options(check_utf8 PRIVATE -Wall -Wextra)
add_custom_target(utf8-check ALL
  COMMAND check_utf8 "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS check_utf8
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  COMMENT "checking every text file is UTF-8"
  VERBATIM)

# Dead API: a declared xie_* function with no caller in src/ was built but never
# wired up (ticket #3).
add_executable(check_dead_api EXCLUDE_FROM_ALL tools/check_dead_api.c)
target_compile_options(check_dead_api PRIVATE -Wall -Wextra)
add_custom_target(dead-api-check
  COMMAND check_dead_api "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS check_dead_api
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  COMMENT "checking every declared xie_* function has a caller"
  VERBATIM)

# Tooling targets. New tooling lives here, not in more scripts: the command is
# `cmake --build build --target <name>`. check.ps1 / commit.ps1 are the
# pre-existing orchestration and call these targets.
#
#   format        rewrite every .c/.h with .clang-format
#   format-check  fail when a file is not formatter-clean (pre-commit gate)
#
# clang-format resolution: $ENV{CLANG_FORMAT}, PATH, the copy bundled with
# VS Code's C/C++ extension, then an LLVM install. The version matters: two
# major versions can disagree about unchanged files, so CI installs the same
# pinned 23.1.1 (see .github/workflows/check.yml).
file(GLOB_RECURSE XIE_FORMAT_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/test/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/_probe/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/*.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/tools/*.h"
)

if(DEFINED ENV{CLANG_FORMAT} AND EXISTS "$ENV{CLANG_FORMAT}")
  set(CLANG_FORMAT "$ENV{CLANG_FORMAT}")
else()
  find_program(CLANG_FORMAT NAMES clang-format clang-format.exe)
  if(NOT CLANG_FORMAT)
    file(GLOB _xie_bundled_clang_format
      "$ENV{USERPROFILE}/.vscode/extensions/ms-vscode.cpptools-*/LLVM/bin/clang-format.exe")
    if(_xie_bundled_clang_format)
      list(GET _xie_bundled_clang_format 0 CLANG_FORMAT)
    endif()
  endif()
  if(NOT CLANG_FORMAT)
    find_program(CLANG_FORMAT NAMES clang-format clang-format.exe
      PATHS "C:/Program Files/LLVM/bin" "C:/Program Files (x86)/LLVM/bin")
  endif()
endif()

if(CLANG_FORMAT)
  add_custom_target(format
    COMMAND "${CLANG_FORMAT}" -i --style=file ${XIE_FORMAT_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "clang-format: rewrite sources"
    VERBATIM)
  add_custom_target(format-check
    COMMAND "${CLANG_FORMAT}" --dry-run --Werror --style=file ${XIE_FORMAT_SOURCES}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "clang-format: check sources"
    VERBATIM)
else()
  add_custom_target(format
    COMMAND ${CMAKE_COMMAND} -E echo "skip: clang-format not found (format)"
    VERBATIM)
  add_custom_target(format-check
    COMMAND ${CMAKE_COMMAND} -E echo "skip: clang-format not found (format-check)"
    VERBATIM)
endif()
