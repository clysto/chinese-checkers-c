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

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG")
  set(CMAKE_C_FLAGS_RELWITHDEBINFO "-O2 -g -DNDEBUG")
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-unused-function)
  if(CHECKERS_MARCH_NATIVE)
    add_compile_options(-march=native)
    message(STATUS "march=native enabled")
  endif()

  # Executables can use -flto through the compiler driver. CheckIPOSupported
  # also tries to archive a static library, which needs llvm-ar/gcc-ar and is
  # a stricter requirement than this project has.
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

set(CHECKERS_CORE
  src/checkers.c
  src/search.c
  src/baseline.c
)

add_executable(checkers src/main.c ${CHECKERS_CORE})
add_executable(checkers_tests src/tests.c ${CHECKERS_CORE})
add_executable(checkers_bench src/bench.c ${CHECKERS_CORE})

add_executable(checkers_gui
  src/gui/main.c
  src/checkers.c
  src/search.c
)

if(ZIG_CROSS_COMPILE_LINUX OR (UNIX AND NOT APPLE AND NOT ZIG_CROSS_COMPILE_WINDOWS))
  message(STATUS "Linking Linux raylib")
  target_include_directories(checkers_gui PRIVATE ${CMAKE_SOURCE_DIR}/external/raylib-5.5_linux_amd64/include)
  target_link_libraries(checkers_gui PRIVATE
    ${CMAKE_SOURCE_DIR}/external/raylib-5.5_linux_amd64/lib/libraylib.a
    m pthread dl rt X11 GL)
elseif(ZIG_CROSS_COMPILE_WINDOWS OR WIN32)
  message(STATUS "Cross-compiling for Windows")
  target_include_directories(checkers_gui PRIVATE ${CMAKE_SOURCE_DIR}/external/raylib-5.5_win64_mingw-w64/include)
  target_link_libraries(checkers_gui PRIVATE ${CMAKE_SOURCE_DIR}/external/raylib-5.5_win64_mingw-w64/lib/raylib.dll)
else()
  target_include_directories(checkers_gui PRIVATE ${CMAKE_SOURCE_DIR}/external/raylib-5.5_macos/include)
  target_link_libraries(checkers_gui PRIVATE ${CMAKE_SOURCE_DIR}/external/raylib-5.5_macos/lib/libraylib.dylib)
endif()

target_link_libraries(checkers_gui PRIVATE m pthread)
