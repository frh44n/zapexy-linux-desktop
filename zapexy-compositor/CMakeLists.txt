cmake_minimum_required(VERSION 3.22.1)
project(zapexy_compositor LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(zapexy_compositor STATIC
    src/WireProtocol.cpp
    src/BufferPool.cpp
    src/WaylandServer.cpp
    src/DemoWaylandClient.cpp
)

target_include_directories(zapexy_compositor PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_options(zapexy_compositor PRIVATE
    -Wall -Wextra -Werror=return-type
)

if(ANDROID)
    target_link_libraries(zapexy_compositor PUBLIC
        android
        nativewindow
        log
        dl
    )
else()
    find_package(Threads REQUIRED)
    target_link_libraries(zapexy_compositor PUBLIC
        Threads::Threads
    )

    option(ZAPEXY_BUILD_TESTS "Build host Wayland compliance tests" ON)
    if(ZAPEXY_BUILD_TESTS)
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(WL_CLIENT REQUIRED wayland-client)
        find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

        set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_wl")
        file(MAKE_DIRECTORY "${GEN_DIR}")

        function(gen_wl_client XML_PATH PREFIX)
            set(HDR "${GEN_DIR}/${PREFIX}-client-protocol.h")
            set(SRC "${GEN_DIR}/${PREFIX}-protocol.c")
            add_custom_command(
                OUTPUT "${HDR}" "${SRC}"
                COMMAND "${WAYLAND_SCANNER}" client-header "${XML_PATH}" "${HDR}"
                COMMAND "${WAYLAND_SCANNER}" private-code "${XML_PATH}" "${SRC}"
                DEPENDS "${XML_PATH}"
                VERBATIM
            )
            set(GEN_HEADERS ${GEN_HEADERS} "${HDR}" PARENT_SCOPE)
            set(GEN_SOURCES ${GEN_SOURCES} "${SRC}" PARENT_SCOPE)
        endfunction()

        gen_wl_client("/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml" "xdg-shell")
        gen_wl_client("/usr/share/wayland-protocols/stable/linux-dmabuf/linux-dmabuf-v1.xml" "linux-dmabuf-v1")
        gen_wl_client("/usr/share/wayland-protocols/unstable/xdg-output/xdg-output-unstable-v1.xml" "xdg-output-unstable-v1")

        add_executable(zapexy_wayland_test
            tests/test_wayland_suite.cpp
            ${GEN_SOURCES}
            ${GEN_HEADERS}
        )
        target_include_directories(zapexy_wayland_test PRIVATE
            "${GEN_DIR}"
            ${WL_CLIENT_INCLUDE_DIRS}
        )
        target_link_libraries(zapexy_wayland_test PRIVATE
            zapexy_compositor
            ${WL_CLIENT_LIBRARIES}
        )

        enable_testing()
        add_test(NAME wayland_compliance COMMAND zapexy_wayland_test)
    endif()
endif()
