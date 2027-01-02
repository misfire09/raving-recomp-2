cmake_minimum_required(VERSION 3.20)

include(FetchContent)

# GLAD GL loader: use the vendored copy when present, otherwise fetch the
# generator and produce the same GL 3.3 core loader (glad1 keeps the
# glad/glad.h + gladLoadGLLoader API this code uses). Either way the result is
# a `glad` target nwiiruntime links against.
set(NWII_VENDORED_GLAD "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/glad")
if(EXISTS "${NWII_VENDORED_GLAD}/src/glad.c")
    add_library(glad STATIC "${NWII_VENDORED_GLAD}/src/glad.c")
    target_include_directories(glad PUBLIC "${NWII_VENDORED_GLAD}/include")
else()
    message(STATUS "vendored GLAD not found - fetching Dav1dde/glad v0.1.36")
    set(GLAD_PROFILE "core" CACHE STRING "" FORCE)
    set(GLAD_API "gl=3.3" CACHE STRING "" FORCE)
    set(GLAD_GENERATOR "c" CACHE STRING "" FORCE)
    FetchContent_Declare(glad
        GIT_REPOSITORY https://github.com/Dav1dde/glad.git
        GIT_TAG        v0.1.36
    )
    FetchContent_MakeAvailable(glad)
endif()

add_library(nwiiruntime STATIC
    src/core/loader.cpp
    src/core/config.cpp
    src/core/os_hle_stubs.cpp
    src/core/event_scheduler.cpp
    src/input/input_manager.cpp
    src/input/sources/mouse_keyboard_source.cpp
    src/input/sources/gamepad_source.cpp
    src/input/sources/phone_source.cpp
    src/hle/memory.cpp
    src/hle/gx.cpp
    src/hle/pad.cpp
    src/hle/dvd.cpp
    src/hle/gx/fifo_parser.cpp
    src/hle/gx/gx_matrix_seam.cpp
    src/hle/gx/gx_state_seam.cpp
    src/hle/gx/gx_state_seam.cpp
    src/hle/gx/renderer_gl.cpp
    src/hle/gx/renderer_factory.cpp
    src/hle/gx/tev_shader_gen.cpp
    src/hle/texture_cache_gl.cpp
    src/hle/button_art.cpp
    src/hle/flute_model.cpp
    src/hle/ax.cpp
    src/hle/ios.cpp
    src/hle/ios_kernel.cpp
    src/hle/virtual_disc.cpp
    src/core/movie_audio.cpp
    src/core/intro_skip.cpp
    src/core/overlay.cpp
    src/core/control_text.cpp
    src/core/widescreen.cpp
    src/core/name_typing_hook.cpp
    src/hle/gx/program_cache.cpp
    src/core/native_math.cpp
    src/core/game_log.cpp
    src/core/movie_probe.cpp
    src/core/pause.cpp
    src/core/lockstep.cpp
    src/core/own_copies.cpp
    src/core/presence.cpp
    src/core/hud.cpp
    src/core/settings.cpp
    src/core/ui.cpp
    src/core/menu.cpp
    src/input/sources/network_source.cpp
    src/online/codec.cpp
    src/online/invite.cpp
    src/online/session.cpp
    src/online/sync.cpp
    src/online/copies.cpp
    src/online/stream_view.cpp
    src/input/motion_actions.cpp
    src/input/name_typing.cpp
    src/input/active_device.cpp
    src/hw/mmio_dispatcher.cpp
    src/platform/platform.cpp
    src/platform/wii_platform.cpp
    src/platform/gc_platform.cpp
    src/hw/hw_pi.cpp
    src/hw/hw_pe.cpp
    src/hw/hw_vi.cpp
    src/hw/hw_dsp.cpp
    src/hw/hw_ai.cpp
    src/hw/hw_di.cpp
    src/hw/hw_ipc.cpp
    src/hw/hw_all.cpp
    src/hw/hw_cp.cpp
    src/hw/hw_mi.cpp
    src/hle/devices/di_device.cpp
    src/hle/devices/fs_device.cpp
    src/hle/devices/stm_device.cpp
    src/hle/devices/usb_device.cpp
    src/hle/devices/es_device.cpp
    src/hle/interpreter.cpp
)

target_link_libraries(nwiiruntime PUBLIC SDL2-static tomlplusplus::tomlplusplus glad)

# Online play: H.264 for the picture and Monocypher for the encryption.
file(GLOB NWII_H264BSD "${CMAKE_CURRENT_SOURCE_DIR}/third_party/h264bsd/*.c")
add_library(nwiionline3p STATIC third_party/minih264/minih264e.c third_party/monocypher/monocypher.c ${NWII_H264BSD})
target_include_directories(nwiionline3p PUBLIC third_party/minih264 third_party/monocypher third_party/h264bsd)
target_link_libraries(nwiiruntime PRIVATE nwiionline3p)
if(MSVC)
    target_compile_options(nwiionline3p PRIVATE /w $<$<CONFIG:Release>:/O2 /Ob2>)
endif()

# The runtime's loops (vertex decoding, batching, mixing) gain from full
# optimisation. The generated game code keeps the project-wide size flags.
if(MSVC)
    target_compile_options(nwiiruntime PRIVATE $<$<CONFIG:Release>:/O2 /Ob2>)
endif()

if(APPLE)
    find_library(COCOA_LIBRARY Cocoa)
    find_library(METAL_LIBRARY Metal)
    find_library(QUARTZCORE_LIBRARY QuartzCore)
    find_library(IOKIT_LIBRARY IOKit)
    find_library(COREVIDEO_LIBRARY CoreVideo)
    target_link_libraries(nwiiruntime PUBLIC 
        ${COCOA_LIBRARY} 
        ${METAL_LIBRARY} 
        ${QUARTZCORE_LIBRARY}
        ${IOKIT_LIBRARY} 
        ${COREVIDEO_LIBRARY}
    )
    target_sources(nwiiruntime PRIVATE src/hle/gx/renderer_metal.mm)
endif()

target_include_directories(nwiiruntime PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# add_executable(nwiiruntime_exe src/main.cpp)
# target_link_libraries(nwiiruntime_exe PRIVATE nwiiruntime)

# target_link_libraries(nwiiruntime_exe PRIVATE nwiirecomp_lib)

# A small program for friends: it only joins a game and holds none of it.
add_executable(RabbidsJoin src/core/join_main.cpp)
target_link_libraries(RabbidsJoin PRIVATE nwiiruntime)
target_include_directories(RabbidsJoin PRIVATE src include)
if(MSVC)
    # No console window beside it.
    set_target_properties(RabbidsJoin PROPERTIES WIN32_EXECUTABLE ON LINK_FLAGS "/ENTRY:mainCRTStartup")
endif()
