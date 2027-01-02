# Builds the parts of Raving Recomp that hold no game code, with the compiler
# that the release carries. build.py runs it.
cmake_minimum_required(VERSION 3.20)
project(RavingRuntime LANGUAGES C CXX)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# No folder names of this PC in the program.
add_compile_options("-ffile-prefix-map=${RUNTIME_SOURCE}=runtime" "-ffile-prefix-map=${FETCHCONTENT_SOURCE_DIR_SDL2}=sdl2" "-ffile-prefix-map=${CMAKE_BINARY_DIR}=build")
include(FetchContent)
FetchContent_Declare(tomlplusplus GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git GIT_TAG v3.4.0)
FetchContent_Declare(SDL2 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git GIT_TAG release-2.28.5)
set(SDL2_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(tomlplusplus SDL2)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-include>" "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_SOURCE_DIR}/compat.h>")
add_subdirectory("${RUNTIME_SOURCE}" nWiiRuntime)
# The program's own main file is compiled here too, so players compile only the game.
add_library(ravingmain OBJECT "${RUNTIME_SOURCE}/src/core/main.cpp")
target_include_directories(ravingmain PRIVATE "${RUNTIME_SOURCE}/src" "${RUNTIME_SOURCE}/include")
target_link_libraries(ravingmain PRIVATE nwiiruntime)
