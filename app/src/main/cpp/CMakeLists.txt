cmake_minimum_required(VERSION 3.22.1)
project(questdepthpanels LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(OpenXR REQUIRED CONFIG)

add_library(questdepthpanels SHARED
    native_app.cpp
    xr_renderer.cpp
)

target_compile_definitions(questdepthpanels PRIVATE
    XR_USE_PLATFORM_ANDROID
    XR_USE_GRAPHICS_API_OPENGL_ES
)

target_include_directories(questdepthpanels PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(questdepthpanels
    OpenXR::openxr_loader
    android
    log
    EGL
    GLESv3
)
