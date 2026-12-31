# launcher/CMakeLists.txt: the launcher (decision D20), a project of its own.
#
# The launcher is what players start: a small program with no game code in it.
# It installs the finished game of a release (decision D24) or builds the port
# from the player's disc, and starts it (src/setup.h). It is built on its own, not as part of the game's build:
#   cmake -S launcher -B out/build/launcher-app -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build out/build/launcher-app
# SDL3 (zlib licence) and Dear ImGui (MIT) are downloaded at configure time,
# at the same SDL3 release the game uses.

cmake_minimum_required(VERSION 3.21)

# The version is the project's (VERSION.txt): the launcher builds the source
# at the tag v<version> on the release channel.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION.txt" LAUNCHER_VERSION)
string(STRIP "${LAUNCHER_VERSION}" LAUNCHER_VERSION)
project(ProtectorOfEarthLauncher VERSION ${LAUNCHER_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The static C runtime with MSVC: the launcher runs before any Visual C++
# runtime is installed (set before SDL so that it uses the same).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
# One self-contained executable: SDL3 linked in.
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
# (as the game's build: X11 extensions many Linux systems lack)
set(SDL_X11_XSCRNSAVER OFF CACHE BOOL "" FORCE)
set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(launcher_sdl3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        4efb4a0d95e8187a77f2574d197e6843e483c5bf # release-3.4.22, as the game
    GIT_SHALLOW    FALSE)
FetchContent_MakeAvailable(launcher_sdl3)
FetchContent_Declare(launcher_imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        01380c579715e62fb9a8d6ec0502c4ea83bfde6e # 1.92.9
    GIT_SHALLOW    FALSE)
FetchContent_MakeAvailable(launcher_imgui)

set(IMGUI_DIR "${launcher_imgui_SOURCE_DIR}")
# The fonts (assets/fonts, SIL Open Font License) inside the executable.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_files.cmake")
set(LAUNCHER_FONTS "${CMAKE_CURRENT_SOURCE_DIR}/../assets/fonts")
launcher_embed_files("${CMAKE_CURRENT_BINARY_DIR}/embedded_fonts.cpp"
    kFontInterRegular   "${LAUNCHER_FONTS}/inter/Inter-Regular.ttf"
    kFontInterSemiBold  "${LAUNCHER_FONTS}/inter/Inter-SemiBold.ttf"
    kFontSpaceGrotesk   "${LAUNCHER_FONTS}/space-grotesk/SpaceGrotesk-Bold.ttf"
    kWindowIcon128      "${CMAKE_CURRENT_SOURCE_DIR}/../assets/icons/launcher-128.rgba")
add_executable(ben10_launcher WIN32
    src/main.cpp
    src/ui.cpp
    src/controls_page.cpp
    src/settings_page.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/embedded_fonts.cpp"
    src/setup.cpp
    src/process.cpp
    src/ready_made.cpp
    src/iso9660.cpp
    src/report.cpp
    src/log_seal.cpp
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/misc/cpp/imgui_stdlib.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp")
target_include_directories(ben10_launcher PRIVATE "${IMGUI_DIR}" "${IMGUI_DIR}/backends" "${IMGUI_DIR}/misc/cpp")
# "Report a bug" posts to the bug report relay (tools/report-relay): its
# address is the first https:// line of REPORT_URL.txt (none: reports are
# only saved locally).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/REPORT_URL.txt" LAUNCHER_REPORT_URLS REGEX "^https://")
list(LENGTH LAUNCHER_REPORT_URLS LAUNCHER_REPORT_URL_COUNT)
set(LAUNCHER_REPORT_URL "")
if(LAUNCHER_REPORT_URL_COUNT GREATER 0)
    list(GET LAUNCHER_REPORT_URLS 0 LAUNCHER_REPORT_URL)
    string(STRIP "${LAUNCHER_REPORT_URL}" LAUNCHER_REPORT_URL)
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/REPORT_URL.txt")
target_compile_definitions(ben10_launcher PRIVATE LAUNCHER_VERSION="${LAUNCHER_VERSION}"
    LAUNCHER_REPORT_URL="${LAUNCHER_REPORT_URL}")
# Made-up window states for screenshots without an install (main.cpp,
# BEN10_LAUNCHER_PREVIEW): never in a release.
option(LAUNCHER_PREVIEW "Build the launcher with its screenshot states" OFF)
if(LAUNCHER_PREVIEW)
    target_compile_definitions(ben10_launcher PRIVATE LAUNCHER_PREVIEW)
endif()
target_link_libraries(ben10_launcher PRIVATE SDL3::SDL3-static)
if(WIN32)
    # The .exe's icon (launcher.rc, assets/icons/launcher.ico).
    enable_language(RC)
    target_sources(ben10_launcher PRIVATE launcher.rc)
    set_property(SOURCE launcher.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../assets/icons/launcher.ico")
    # The icon's path is relative to the .rc file: its folder is an include
    # folder, where rc.exe (MSVC) and windres look for it.
    set_property(SOURCE launcher.rc APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(ben10_launcher PRIVATE shell32 bcrypt dwmapi)
    if(MINGW)
        # No MinGW runtime DLLs next to the launcher.
        target_link_options(ben10_launcher PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()
