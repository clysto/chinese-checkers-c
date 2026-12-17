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
  if(CHECKERS_ASAN OR CHECKERS_TSAN)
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
  src/search.c
  src/baseline.c
)

find_package(Threads REQUIRED)

add_executable(checkers src/main.c ${CHECKERS_CORE})
add_executable(checkers_tests src/tests.c ${CHECKERS_CORE})
add_executable(checkers_bench src/bench.c ${CHECKERS_CORE})
add_executable(checkers_tuner src/tuner.c ${CHECKERS_CORE})
target_link_libraries(checkers PRIVATE Threads::Threads)
target_link_libraries(checkers_tests PRIVATE Threads::Threads)
target_link_libraries(checkers_bench PRIVATE Threads::Threads)
target_link_libraries(checkers_tuner PRIVATE Threads::Threads m)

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
  # macOS. The live-resize hook calls GLFW's window-refresh callback. Raylib's
  # shared library does not export that symbol; the static archive does, because
  # it contains the bundled GLFW objects. Prefer the archive when it is present
  # (the official raylib-5.5_macos package ships both). A dylib-only tree still
  # links, and the hook then stays off.
  message(STATUS "Linking macOS raylib")
  set(_raylib_mac "${CMAKE_SOURCE_DIR}/external/raylib-5.5_macos")
  target_include_directories(checkers_gui PRIVATE "${_raylib_mac}/include")
  if(EXISTS "${_raylib_mac}/lib/libraylib.a")
    target_link_libraries(checkers_gui PRIVATE
      "${_raylib_mac}/lib/libraylib.a"
      "-framework Cocoa"
      "-framework IOKit"
      "-framework CoreVideo"
      "-framework OpenGL")
  else()
    target_link_libraries(checkers_gui PRIVATE "${_raylib_mac}/lib/libraylib.dylib")
  endif()
endif()

target_link_libraries(checkers_gui PRIVATE m Threads::Threads)
