cmake_minimum_required(VERSION 3.22)

cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(Pellic LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pellic_core STATIC
    src/core/gdiplus_scope.cpp
    src/core/memory_trim.cpp
    src/core/migration.cpp
    src/core/image_buffer.cpp
    src/core/settings.cpp
    src/core/storage.cpp
    src/core/thumbnail_cache.cpp
    src/core/window_snap.cpp
    src/ui/capture_overlay.cpp
    src/ui/editor_window.cpp
    src/ui/gallery_window.cpp
    src/ui/ole_drag_drop.cpp
    src/ui/settings_window.cpp
)

target_include_directories(pellic_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(pellic_core
    PUBLIC
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
)

if(MSVC)
    target_compile_options(pellic_core
        PUBLIC
            /W4
            /WX
            /permissive-
            /utf-8
    )
endif()

target_link_libraries(pellic_core
    PUBLIC
        gdiplus
        windowscodecs
        dwmapi
        ole32
        shell32
        shlwapi
        psapi
        uxtheme
        comctl32
        msimg32
        user32
        gdi32
        advapi32
)

add_executable(Pellic WIN32
    src/app.cpp
    src/main.cpp
    resources/app.rc
)

target_include_directories(Pellic
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/resources
)

target_link_libraries(Pellic
    PRIVATE
        pellic_core
)

if(MSVC)
    target_link_options(Pellic
        PRIVATE
            /MANIFEST:NO
    )
endif()

enable_testing()

add_executable(pellic_tests
    tests/test_core.cpp
)

target_link_libraries(pellic_tests
    PRIVATE
        pellic_core
)

add_test(NAME pellic_core_tests COMMAND pellic_tests)

add_executable(pellic_ui_tests
    tests/test_ui_e2e.cpp
)

target_link_libraries(pellic_ui_tests
    PRIVATE
        pellic_core
)

add_test(NAME pellic_ui_tests COMMAND pellic_ui_tests)
