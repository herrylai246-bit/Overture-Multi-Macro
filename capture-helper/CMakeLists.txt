cmake_minimum_required(VERSION 3.24)

project(OvertureCaptureHelper LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(OvertureCaptureHelper WIN32 WgcCaptureHelper.cpp)
target_compile_definitions(
    OvertureCaptureHelper PRIVATE
    UNICODE
    _UNICODE
)
target_include_directories(
    OvertureCaptureHelper PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../src"
)
target_link_libraries(
    OvertureCaptureHelper PRIVATE
    windowsapp
    d3d11
    dxgi
    dwmapi
    ole32
    shell32
    user32
)

if (DEFINED ENV{WindowsSdkDir})
    file(GLOB CPPWINRT_INCLUDE_DIRS
         "$ENV{WindowsSdkDir}/Include/*/cppwinrt")
    list(SORT CPPWINRT_INCLUDE_DIRS)
    list(REVERSE CPPWINRT_INCLUDE_DIRS)
    if (CPPWINRT_INCLUDE_DIRS)
        list(GET CPPWINRT_INCLUDE_DIRS 0 CPPWINRT_INCLUDE_DIR)
        target_include_directories(
            OvertureCaptureHelper PRIVATE "${CPPWINRT_INCLUDE_DIR}"
        )
    endif()
endif()
