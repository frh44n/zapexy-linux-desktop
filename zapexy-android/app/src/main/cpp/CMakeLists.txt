cmake_minimum_required(VERSION 3.22.1)
project(zapexy_gfx LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Python3 COMPONENTS Interpreter REQUIRED)

# Locate NDK shader-tools (glslc & spirv-val)
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    set(ZAPEXY_HOST_TAG "linux-x86_64")
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(ZAPEXY_HOST_TAG "darwin-x86_64")
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
    set(ZAPEXY_HOST_TAG "windows-x86_64")
else()
    set(ZAPEXY_HOST_TAG "linux-x86_64")
endif()

set(NDK_SHADER_TOOLS_DIR "${ANDROID_NDK}/shader-tools/${ZAPEXY_HOST_TAG}")
find_program(GLSLC_EXECUTABLE NAMES glslc HINTS "${NDK_SHADER_TOOLS_DIR}" REQUIRED)
find_program(SPIRV_VAL_EXECUTABLE NAMES spirv-val HINTS "${NDK_SHADER_TOOLS_DIR}")

set(GENERATED_SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders")
file(MAKE_DIRECTORY "${GENERATED_SHADER_DIR}")

function(compile_spv_shader SRC_FILE OUT_HEADER SYMBOL_NAME)
    get_filename_component(SHADER_NAME "${SRC_FILE}" NAME)
    set(SPV_OUT "${GENERATED_SHADER_DIR}/${SHADER_NAME}.spv")
    set(HEADER_OUT "${GENERATED_SHADER_DIR}/${OUT_HEADER}")
    set(SPV_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/shaders/spv_to_header.py")

    if(SPIRV_VAL_EXECUTABLE)
        add_custom_command(
            OUTPUT "${HEADER_OUT}"
            COMMAND "${GLSLC_EXECUTABLE}" --target-env=vulkan1.1 -O "${SRC_FILE}" -o "${SPV_OUT}"
            COMMAND "${SPIRV_VAL_EXECUTABLE}" --target-env vulkan1.1 "${SPV_OUT}"
            COMMAND "${Python3_EXECUTABLE}" "${SPV_SCRIPT}" "${SPV_OUT}" "${HEADER_OUT}" "${SYMBOL_NAME}"
            DEPENDS "${SRC_FILE}" "${SPV_SCRIPT}"
            COMMENT "Compiling and validating SPIR-V shader ${SHADER_NAME}"
            VERBATIM
        )
    else()
        add_custom_command(
            OUTPUT "${HEADER_OUT}"
            COMMAND "${GLSLC_EXECUTABLE}" --target-env=vulkan1.1 -O "${SRC_FILE}" -o "${SPV_OUT}"
            COMMAND "${Python3_EXECUTABLE}" "${SPV_SCRIPT}" "${SPV_OUT}" "${HEADER_OUT}" "${SYMBOL_NAME}"
            DEPENDS "${SRC_FILE}" "${SPV_SCRIPT}"
            COMMENT "Compiling SPIR-V shader ${SHADER_NAME}"
            VERBATIM
        )
    endif()
endfunction()

compile_spv_shader(
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/compositor_scene.vert"
    "compositor_scene_vert.h"
    "kCompositorSceneVertSpv"
)
compile_spv_shader(
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/compositor_scene.frag"
    "compositor_scene_frag.h"
    "kCompositorSceneFragSpv"
)
compile_spv_shader(
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/wayland_surface.vert"
    "wayland_surface_vert.h"
    "kWaylandSurfaceVertSpv"
)
compile_spv_shader(
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/wayland_surface.frag"
    "wayland_surface_frag.h"
    "kWaylandSurfaceFragSpv"
)

# Embedded Stage 3 ZapexyCompositor (Wayland host + AHB pool + demo client)
set(ZAPEXY_COMPOSITOR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../zapexy-compositor")
add_subdirectory("${ZAPEXY_COMPOSITOR_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/zapexy_compositor_build")

add_library(zapexy_gfx SHARED
    jni_bridge.cpp
    engine/EngineController.cpp
    engine/FrameMetrics.cpp
    gfx/VulkanRenderer.cpp
    gfx/EglRenderer.cpp
    gfx/AhbInteropProbe.cpp
    probe/SystemProbe.cpp
    "${GENERATED_SHADER_DIR}/compositor_scene_vert.h"
    "${GENERATED_SHADER_DIR}/compositor_scene_frag.h"
    "${GENERATED_SHADER_DIR}/wayland_surface_vert.h"
    "${GENERATED_SHADER_DIR}/wayland_surface_frag.h"
)

target_compile_definitions(zapexy_gfx PRIVATE
    VK_USE_PLATFORM_ANDROID_KHR=1
)

target_include_directories(zapexy_gfx PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${GENERATED_SHADER_DIR}"
)

target_link_libraries(zapexy_gfx PRIVATE
    zapexy_compositor
    android
    nativewindow
    EGL
    GLESv3
    vulkan
    log
)
