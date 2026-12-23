cmake_minimum_required(VERSION 3.22)
project(TurismoVR VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TURISMO_HOST_BUILD "Build host unit tests and tools without Android/OpenXR" OFF)

# Collect subsystem sources dynamically so each module team owns its directory
# without modifying this top-level build script.
file(GLOB TURISMO_CORE_SRC CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/core/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/core/disc/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/core/physics/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/core/render/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/core/vr/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/core/audio/*.cpp"
)

if(TURISMO_HOST_BUILD)
    add_compile_definitions(TURISMO_HOST_BUILD=1)

    add_library(turismovr_core STATIC ${TURISMO_CORE_SRC})
    target_include_directories(turismovr_core PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/core/include"
    )
    target_compile_options(turismovr_core PRIVATE
        -Wall -Wextra -Wpedantic
    )

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/turismo_inspect.cpp")
        add_executable(turismo_inspect
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/turismo_inspect.cpp"
        )
        target_link_libraries(turismo_inspect PRIVATE turismovr_core)
        target_compile_options(turismo_inspect PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    enable_testing()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
        add_subdirectory(tests)
    else()
        file(GLOB TURISMO_TEST_SRC CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp")
        if(TURISMO_TEST_SRC)
            add_executable(turismo_tests ${TURISMO_TEST_SRC})
            target_link_libraries(turismo_tests PRIVATE turismovr_core)
            target_compile_options(turismo_tests PRIVATE -Wall -Wextra -Wpedantic)
            add_test(NAME turismo_tests COMMAND turismo_tests)
        endif()
    endif()
else()
    # Android NDK arm64-v8a OpenXR shared library build
    find_package(OpenXR REQUIRED CONFIG)

    set(NATIVE_APP_GLUE_DIR "${ANDROID_NDK}/sources/android/native_app_glue")
    set(NATIVE_APP_GLUE_SRC "${NATIVE_APP_GLUE_DIR}/android_native_app_glue.c")

    add_library(turismovr SHARED
        ${TURISMO_CORE_SRC}
        "${NATIVE_APP_GLUE_SRC}"
    )

    target_compile_definitions(turismovr PRIVATE
        XR_USE_PLATFORM_ANDROID=1
        XR_USE_GRAPHICS_API_OPENGL_ES=1
    )

    target_include_directories(turismovr PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/core/include"
        "${NATIVE_APP_GLUE_DIR}"
    )

    target_link_options(turismovr PRIVATE
        "-Wl,--undefined=ANativeActivity_onCreate"
    )

    target_link_libraries(turismovr PRIVATE
        OpenXR::openxr_loader
        EGL
        GLESv3
        aaudio
        android
        log
        m
    )
endif()
