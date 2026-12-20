cmake_minimum_required(VERSION 3.15)

project(Checkers LANGUAGES C)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

# Portable by default. Turn this on for a local speed build.
option(CHECKERS_MARCH_NATIVE "Compile with -march=native (not portable)" OFF)
option(CHECKERS_ASAN "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(CHECKERS_TSAN "Build with ThreadSanitizer" OFF)

if(CHECKERS_ASAN AND CHECKERS_TSAN)
  message(FATAL_ERROR "CHECKERS_ASAN and CHECKERS_TSAN cannot be combined")
endif()

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG")
  set(CMAKE_C_FLAGS_RELWITHDEBINFO "-O2 -g -DNDEBUG")
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-unused-function)
  if(CHECKERS_MARCH_NATIVE)
    add_compile_options(-march=native)
    message(STATUS "march=native enabled")
  endif()
  if(CHECKERS_ASAN)
    message(STATUS "AddressSanitizer enabled")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
    add_link_options(-fsanitize=address,undefined)
  endif()
  if(CHECKERS_TSAN)
    message(STATUS "ThreadSanitizer enabled")
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g -O1)
    add_link_options(-fsanitize=thread)
  endif()

  # Executables can use -flto through the compiler driver. CheckIPOSupported
  # also tries to archive a static library, which needs llvm-ar/gcc-ar and is
  # a stricter requirement than this project has.
  # The Zig/MinGW LTO probe passes for a trivial program, but the final
  # link loses math and winpthreads symbols when using static raylib.
  if(CHECKERS_ASAN OR CHECKERS_TSAN OR ZIG_CROSS_COMPILE_WINDOWS)
    set(CHECKERS_LTO_OK OFF)
  else()
  set(_lto_src "${CMAKE_BINARY_DIR}/checkers_lto_probe.c")
  file(WRITE "${_lto_src}" "int main(void){return 0;}\n")
  try_compile(CHECKERS_LTO_OK
    "${CMAKE_BINARY_DIR}/checkers_lto_probe"
    SOURCES "${_lto_src}"
    C_STANDARD 11
    CMAKE_FLAGS
      "-DCMAKE_C_FLAGS=-flto"
      "-DCMAKE_EXE_LINKER_FLAGS=-flto")
  if(CHECKERS_LTO_OK)
    message(STATUS "Release LTO enabled")
    string(APPEND CMAKE_C_FLAGS_RELEASE " -flto")
    string(APPEND CMAKE_EXE_LINKER_FLAGS_RELEASE " -flto")
  else()
    message(STATUS "Release LTO unavailable; keeping -O3")
  endif()
  endif()
endif()

set(CHECKERS_CORE
  src/checkers.c
  src/endgame.c
  src/search.c
)

# Comparison baseline. The CLI, tests, bench, and tuner link it. The GUI does not.
set(CHECKERS_BASELINE
  tools/baseline.c
)

find_package(Threads REQUIRED)

set(CHECKERS_AI src/opening.c src/ai.c src/match.c)
add_executable(checkers src/main.c src/opening.c ${CHECKERS_CORE} ${CHECKERS_BASELINE})
add_executable(checkers_tests tests/tests.c ${CHECKERS_CORE} ${CHECKERS_BASELINE})
add_executable(checkers_ai_tests tests/ai.c ${CHECKERS_AI} ${CHECKERS_CORE})
add_executable(checkers_match_tests tests/match.c src/match.c src/checkers.c src/endgame.c)
add_executable(checkers_bookgen EXCLUDE_FROM_ALL tools/bookgen.c ${CHECKERS_CORE})
add_executable(checkers_bench tools/bench.c ${CHECKERS_CORE} ${CHECKERS_BASELINE})
add_executable(checkers_tuner tools/tuner.c ${CHECKERS_CORE} ${CHECKERS_BASELINE})
target_link_libraries(checkers PRIVATE Threads::Threads)
target_link_libraries(checkers_tests PRIVATE Threads::Threads)
target_link_libraries(checkers_ai_tests PRIVATE Threads::Threads)
target_link_libraries(checkers_bookgen PRIVATE Threads::Threads)
enable_testing()
add_test(NAME checkers_tests COMMAND checkers_tests)
add_test(NAME checkers_ai_tests COMMAND checkers_ai_tests)
add_test(NAME checkers_book_coverage COMMAND checkers_ai_tests --expanded)
add_test(NAME checkers_match_tests COMMAND checkers_match_tests)
target_link_libraries(checkers_bench PRIVATE Threads::Threads)
target_link_libraries(checkers_tuner PRIVATE Threads::Threads m)

add_executable(checkers_gui
  src/gui/main.c
  ${CHECKERS_AI}
  ${CHECKERS_CORE}
)

# Use the same GLFW instance as raylib for live resize. The prebuilt
# shared libraries do not expose the GLFW callbacks.
if(ZIG_CROSS_COMPILE_WINDOWS OR WIN32)
  set(_raylib_dir "raylib-5.5_win64_mingw-w64")
  set(_raylib_libs opengl32 gdi32 winmm)
elseif(APPLE)
  set(_raylib_dir "raylib-5.5_macos")
  set(_raylib_libs "-framework Cocoa" "-framework IOKit" "-framework CoreVideo" "-framework OpenGL")
else()
  set(_raylib_dir "raylib-5.5_linux_amd64")
  # This GLFW build loads X11 and OpenGL dynamically.
  set(_raylib_libs dl rt)
endif()

set(_raylib_root "${CMAKE_SOURCE_DIR}/external/${_raylib_dir}")
target_include_directories(checkers_gui PRIVATE "${_raylib_root}/include")
target_link_libraries(checkers_gui PRIVATE
  "${_raylib_root}/lib/libraylib.a" ${_raylib_libs} m Threads::Threads)
