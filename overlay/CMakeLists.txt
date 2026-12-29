cmake_minimum_required(VERSION 3.20)
project(hermesvale VERSION 0.5.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# ---- SDL2 -------------------------------------------------------------------
# Uses the system SDL2 when available (Linux: libsdl2-dev; Windows: vcpkg or an
# SDL2 install found through CMAKE_PREFIX_PATH). Otherwise downloads and builds
# SDL2 from source, so one plain "cmake" command works on a fresh machine.
option(HV_FETCH_SDL2 "Always build SDL2 from source instead of using a system copy" OFF)
if(NOT HV_FETCH_SDL2)
    find_package(SDL2 QUIET)
endif()
if(NOT SDL2_FOUND)
    message(STATUS "SDL2 not found; fetching SDL2 2.30.9")
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    if(WIN32)
        set(SDL_FORCE_STATIC_VCRT ON CACHE BOOL "" FORCE)
    endif()
    FetchContent_Declare(sdl2_src
        URL https://github.com/libsdl-org/SDL/releases/download/release-2.30.9/SDL2-2.30.9.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(sdl2_src)
endif()

# ---- Dear ImGui -------------------------------------------------------------
set(HV_IMGUI_VERSION "1.91.9b" CACHE STRING "Dear ImGui version to fetch")
FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v${HV_IMGUI_VERSION}.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(imgui)

add_library(hv_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(hv_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)

if(TARGET SDL2::SDL2)
    target_link_libraries(hv_imgui PUBLIC SDL2::SDL2)
elseif(TARGET SDL2::SDL2-static)
    target_link_libraries(hv_imgui PUBLIC SDL2::SDL2-static)
elseif(TARGET SDL2-static)
    target_link_libraries(hv_imgui PUBLIC SDL2-static)
    target_include_directories(hv_imgui PUBLIC ${sdl2_src_SOURCE_DIR}/include)
else()
    target_include_directories(hv_imgui PUBLIC ${SDL2_INCLUDE_DIRS})
    target_link_libraries(hv_imgui PUBLIC ${SDL2_LIBRARIES})
endif()

# ---- OpenGL -----------------------------------------------------------------
find_package(OpenGL REQUIRED)

add_executable(hermesvale
    src/main.cpp
    src/hud.cpp
    src/saved_vars.cpp
    src/combat_log.cpp
    src/combat_insight.cpp
    src/chat_bridge.cpp
    src/answers_writer.cpp
    src/bot_router.cpp
    src/discord_client.cpp
    src/monitor.cpp
    src/http_client.cpp
    src/wow_paths.cpp
    src/wow_lookup.cpp
    src/watcher.cpp
    src/hotkey.cpp
    src/wow_process.cpp
    src/dock.cpp
    src/pixel_bridge.cpp
    src/pixel_capture.cpp)
target_compile_definitions(hermesvale PRIVATE HV_VERSION="${PROJECT_VERSION}")
target_link_libraries(hermesvale PRIVATE hv_imgui OpenGL::GL)

# ---- HTTP: libcurl on Linux, WinHTTP (system DLL) on Windows -----------------
if(WIN32)
    target_sources(hermesvale PRIVATE windows/hermesvale.rc)
    target_compile_definitions(hermesvale PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS SDL_MAIN_HANDLED)
    target_link_libraries(hermesvale PRIVATE winhttp ws2_32)
    # Static runtime keeps the portable .exe free of redistributable DLLs.
    set_property(TARGET hermesvale hv_imgui PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    find_package(CURL REQUIRED)
    find_package(Threads REQUIRED)
    target_link_libraries(hermesvale PRIVATE CURL::libcurl Threads::Threads ${CMAKE_DL_LIBS})
endif()

if(MSVC)
    target_compile_options(hermesvale PRIVATE /W4 /utf-8)
    target_compile_options(hv_imgui PRIVATE /W0)
else()
    target_compile_options(hermesvale PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(hv_imgui PRIVATE -w)
endif()

install(TARGETS hermesvale RUNTIME DESTINATION bin)
