cmake_minimum_required(VERSION 3.21)

# THE single source of truth for the version: .release-please-manifest.json, the
# file release-please actually bumps.  The makefile parses the same file; never
# add a second copy.  (The old top-level VERSION file was meant to be
# authoritative and silently sat at 5.10.0 while shipped releases were at 6.1.0,
# so every v6 binary misreported its own version.)
# test/version_source_test.cpp fails if the compiled string and the manifest
# ever disagree, which covers this parse as well as the makefile's.
file(READ "${CMAKE_SOURCE_DIR}/.release-please-manifest.json" KONCPC_MANIFEST_RAW)
string(REGEX MATCH "\"\\.\"[ \t\r\n]*:[ \t\r\n]*\"([0-9]+\\.[0-9]+\\.[0-9]+)\""
       KONCPC_VERSION_MATCH "${KONCPC_MANIFEST_RAW}")
if(NOT KONCPC_VERSION_MATCH)
  message(FATAL_ERROR
          "Could not read the \".\" version out of "
          ".release-please-manifest.json — the version is single-sourced from "
          "that file, so the build cannot continue without it.")
endif()
set(KONCPC_VERSION "${CMAKE_MATCH_1}")

# A bump to the manifest must re-run configure, or an incremental build keeps the
# version baked at the last configure.  The makefile has an equivalent stamp;
# without this line CMake was the half of the fix that silently did nothing.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${CMAKE_SOURCE_DIR}/.release-please-manifest.json")
# The oldest macOS the app runs on: the makefile's MACOSX_DEPLOYMENT_TARGET.
# Must be set before project(); ignored on other platforms. vendor/SDL, added
# below, inherits it.
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS version")
project(koncepcja VERSION ${KONCPC_VERSION} LANGUAGES C CXX)
# Objective-C++ (src/*.mm) must be enabled here, at the top level and before
# vendor/SDL is added. Enabled later, next to the .mm glob, CMake 4 never set
# CMAKE_OBJCXX_CREATE_STATIC_LIBRARY and the macOS generate step failed.
if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ── Options ──────────────────────────────────────────────
option(WITH_CURL  "Enable libcurl (M4 HTTP)"  OFF)
option(WITH_JPEG  "Enable libjpeg (AVI rec)"  OFF)
# Release builds carry the updater (defines KONCPC_UPDATER); it needs a
# window, so it is ignored when KONCPC_BUILD_MODERN_UI is OFF.  Mirror of the
# makefile's KONCPC_RELEASE_BUILD=1.  CMake does not link Sparkle, and a
# macOS release build without it would quietly carry no updater, so it is
# refused: the macOS release bundle is built by the makefile (macos_bundle).
option(KONCPC_RELEASE_BUILD "Build with the updater" OFF)
if(APPLE AND KONCPC_RELEASE_BUILD)
    message(FATAL_ERROR
        "A macOS release build needs Sparkle, which only the makefile links: "
        "run scripts/fetch-sparkle.sh, then "
        "make ARCH=macos KONCPC_RELEASE_BUILD=1 macos_bundle")
endif()

# Modern UI gate (P1.5.1 step 4).  ON = the ImGui + SDL_GPU build.  OFF =
# leave the UI sources out and link a binary that always runs the headless
# loop, as if -H were given (beads-6oa); test_runner is not built then.
# Defaulting ON keeps every existing build (CI matrix, distro packages,
# local dev) as it was.  Mirror of the makefile's KONCPC_MODERN_UI.
option(KONCPC_BUILD_MODERN_UI "Build the ImGui + SDL_GPU modern UI" ON)

# ── Git hash ─────────────────────────────────────────────
execute_process(
    COMMAND git rev-parse --verify HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)

# ── SDL3 from vendor submodule ───────────────────────────
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
# A vcpkg -static triplet (what CI and the release zips use) builds
# libpng and zlib as static libraries against the static C++ runtime. Link
# ours, SDL and googletest the same way, so koncepcja.exe needs no DLL beside
# it. With a dynamic triplet everything stays on the DLL runtime as before.
set(KONCPC_STATIC_CRT OFF)
if(MSVC AND VCPKG_TARGET_TRIPLET MATCHES "-static$")
    set(KONCPC_STATIC_CRT ON)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(SDL_STATIC ON  CACHE BOOL "" FORCE)
set(SDL_TEST   OFF CACHE BOOL "" FORCE)
include(scripts/apply-sdl-patches.cmake)
add_subdirectory(vendor/SDL EXCLUDE_FROM_ALL)

# ── External dependencies (vcpkg provides these on Windows) ──
find_package(PNG REQUIRED)
find_package(ZLIB REQUIRED)

if(WITH_CURL)
    find_package(CURL)
endif()
if(WITH_JPEG)
    # REQUIRED: without it the build would quietly have no AVI recording.
    find_package(JPEG REQUIRED)
endif()

# ── Collect main sources ─────────────────────────────────
file(GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS
    src/*.cpp
    src/*.c
)

# Exclude .mm files on non-Apple platforms
if(NOT APPLE)
    list(FILTER APP_SOURCES EXCLUDE REGEX ".*\\.mm$")
else()
    file(GLOB_RECURSE MM_SOURCES CONFIGURE_DEPENDS src/*.mm)
    list(APPEND APP_SOURCES ${MM_SOURCES})
    # Enable ObjC++ compilation for .mm files
    set_source_files_properties(${MM_SOURCES} PROPERTIES
        LANGUAGE OBJCXX
        COMPILE_FLAGS "-x objective-c++"
    )
endif()

# ── UI-only source files (P1.5.1 step 4) ─────────────────
# Files that have hard dependencies on Dear ImGui and/or the modern
# UI widgets.  When KONCPC_BUILD_MODERN_UI=OFF these are excluded
# from the library so the headless variant doesn't drag in ImGui
# transitively.  Vendored ImGui itself is handled separately below.
#
# Keep in sync if a new UI-only TU is added; CI catches inclusion
# regressions because the modern build still compiles them as today.
# Keep this list in sync with MODERN_UI_FILES in the makefile.
set(MODERN_UI_FILES
    imgui_ui imgui_ui_host devtools_ui debug_target_local command_palette
    workspace_layout ui_symbols
)
list(JOIN MODERN_UI_FILES "|" MODERN_UI_FILES_JOINED)
set(MODERN_UI_SOURCES_REGEX "src/(${MODERN_UI_FILES_JOINED})\\.cpp$")

# The UI-free build is also SDL-free (beads-29zx, decision D5 on beads-cv2):
# it links no SDL library, only SDL's headers for the types the shared input
# code still names. These files are nothing but SDL host code (window, GPU,
# test window) and leave with the UI, as does the native macOS menu.
# Keep this list in sync with SDL_HOST_FILES in the makefile.
set(SDL_HOST_FILES video_host video_gpu test_window)
list(JOIN SDL_HOST_FILES "|" SDL_HOST_FILES_JOINED)
set(SDL_HOST_SOURCES_REGEX "src/(${SDL_HOST_FILES_JOINED})\\.cpp$")

if(NOT KONCPC_BUILD_MODERN_UI)
    message(STATUS "KONCPC_BUILD_MODERN_UI=OFF — excluding modern UI and SDL host sources from koncepcja_lib; no SDL is linked")
    list(FILTER APP_SOURCES EXCLUDE REGEX "${MODERN_UI_SOURCES_REGEX}")
    list(FILTER APP_SOURCES EXCLUDE REGEX "${SDL_HOST_SOURCES_REGEX}")
    list(FILTER APP_SOURCES EXCLUDE REGEX ".*\\.mm$")
endif()

# ── Vendored ImGui sources ───────────────────────────────
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/vendor/imgui)
if(KONCPC_BUILD_MODERN_UI)
    set(IMGUI_SOURCES
        ${IMGUI_DIR}/imgui.cpp
        ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp
        ${IMGUI_DIR}/imgui_widgets.cpp
        ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
        ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp
        ${IMGUI_DIR}/backends/imgui_impl_sdlgpu3.cpp
    )
else()
    set(IMGUI_SOURCES "")
endif()

# ── Vendored ImGuiColorTextEdit sources (relocation sweep, 2026-07-13) ───
# Lives under vendor/ now, so it's not picked up by the src/*.cpp glob above
# — add it back explicitly, gated the same way MODERN_UI_FILES gated it when
# it lived in src/. See makefile's VENDOR_TEXTEDITOR_SOURCES for the mirror.
set(VENDOR_TEXTEDITOR_SOURCES
    ${CMAKE_SOURCE_DIR}/vendor/ImGuiColorTextEdit/TextEditor.cpp
    ${CMAKE_SOURCE_DIR}/vendor/ImGuiColorTextEdit/LanguageDefinitions.cpp
)
if(KONCPC_BUILD_MODERN_UI)
    list(APPEND APP_SOURCES ${VENDOR_TEXTEDITOR_SOURCES})
endif()

# ── Shared source library (used by both main exe and tests) ──
add_library(koncepcja_lib STATIC
    ${APP_SOURCES}
    ${IMGUI_SOURCES}
)

target_include_directories(koncepcja_lib PUBLIC
    ${CMAKE_SOURCE_DIR}/src
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
    ${CMAKE_SOURCE_DIR}/vendor/msf_gif
    ${CMAKE_SOURCE_DIR}/vendor/ImGuiColorTextEdit
    ${CMAKE_SOURCE_DIR}/vendor/portable-file-dialogs
)

if(KONCPC_BUILD_MODERN_UI)
    target_link_libraries(koncepcja_lib PUBLIC SDL3::SDL3-static)
else()
    target_link_libraries(koncepcja_lib PUBLIC SDL3::Headers)
endif()
target_link_libraries(koncepcja_lib PUBLIC
    PNG::PNG
    ZLIB::ZLIB
)

# Opt in to the CoPyCat host. No driver, checkout or USB access in normal builds.
set(KONCPC_ULTRA_DIR "" CACHE PATH "CoPyCat sim/host/ultra client directory")
if(KONCPC_ULTRA_DIR)
    find_package(Threads REQUIRED)
    target_sources(koncepcja_lib PRIVATE "${KONCPC_ULTRA_DIR}/client.cpp")
    target_include_directories(koncepcja_lib PUBLIC "${KONCPC_ULTRA_DIR}")
    target_compile_definitions(koncepcja_lib PUBLIC KONCPC_ULTRA)
    target_link_libraries(koncepcja_lib PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()

# ── Compile definitions ──────────────────────────────────
if(GIT_HASH)
    target_compile_definitions(koncepcja_lib PUBLIC HASH="${GIT_HASH}")
endif()

# Bake the version into the binary.  Same compile-define pattern the
# makefile uses (see KONCPC_VERSION above).
target_compile_definitions(koncepcja_lib PUBLIC KONCPC_VERSION_STRING="v${PROJECT_VERSION}")



# Modern-UI guard define (P1.5.1 step 4).  Source files that have
# optional ImGui paths (currently: macos_menu.mm) check this to skip
# ImGui-only code in headless builds.
# KONCPC_SDL marks the code that talks to SDL (beads-29zx); only the UI
# build has it.
if(KONCPC_BUILD_MODERN_UI)
    target_compile_definitions(koncepcja_lib PUBLIC KONCPC_MODERN_UI KONCPC_SDL)
    if(KONCPC_RELEASE_BUILD)
        target_compile_definitions(koncepcja_lib PUBLIC KONCPC_UPDATER)
    endif()
endif()

if(WIN32)
    target_compile_definitions(koncepcja_lib PUBLIC WINDOWS _WIN32_WINNT=0x0601 NOMINMAX)
endif()

if(WITH_CURL AND CURL_FOUND)
    target_compile_definitions(koncepcja_lib PUBLIC HAS_LIBCURL)
    target_link_libraries(koncepcja_lib PUBLIC CURL::libcurl)
endif()

if(WITH_JPEG AND JPEG_FOUND)
    target_compile_definitions(koncepcja_lib PUBLIC HAS_LIBJPEG)
    target_link_libraries(koncepcja_lib PUBLIC JPEG::JPEG)
endif()

# ── Platform-specific linking ────────────────────────────
if(WIN32)
    target_link_libraries(koncepcja_lib PUBLIC ws2_32 winmm winhttp)
elseif(APPLE)
    find_library(COCOA_FRAMEWORK Cocoa REQUIRED)
    target_link_libraries(koncepcja_lib PUBLIC ${COCOA_FRAMEWORK})
endif()
# (Linux: no platform link flags — SDL_GPU's Vulkan backend doesn't need OpenGL.)

# ── Compiler flags ───────────────────────────────────────
if(MSVC)
    # Suppress common harmless warnings from legacy C/C++ code
    #   C4201: nameless struct/union (used heavily in register unions)
    #   C4244: conversion with possible data loss (int -> byte etc.)
    #   C4267: size_t -> int conversion
    #   C4100: unreferenced formal parameter
    target_compile_options(koncepcja_lib PUBLIC
        /W4
        /wd4201 /wd4244 /wd4267 /wd4100
        /utf-8
        /permissive-
        # Compile a target's files in parallel. Without it MSBuild builds one
        # file at a time per project, and `cmake --build -j` only overlaps
        # whole projects (7-10 min builds on 4-core CI runners). PUBLIC, so
        # the test runner and the executable get it too.
        /MP
    )
    # msvc_compat.h is included via koncepcja.h (#ifdef _MSC_VER)
    # NOT force-included via /FI — that pollutes Windows SDK headers
    # TODO: enable /WX once MSVC warnings are cleaned up
    # target_compile_options(koncepcja_lib PUBLIC $<$<CONFIG:Debug>:/WX>)
else()
    target_compile_options(koncepcja_lib PUBLIC
        -Wall -Wextra
        -Wformat=2
        -Wpointer-arith
        -Wredundant-decls
    )
endif()

# ── Relaxed warnings for vendored code ───────────────────
if(MSVC)
    set(VENDORED_WARN_FLAGS "/W0")
else()
    set(VENDORED_WARN_FLAGS "-w")
endif()

# ImGui sources: compile with minimal warnings
set_source_files_properties(${IMGUI_SOURCES} PROPERTIES
    COMPILE_FLAGS "${VENDORED_WARN_FLAGS}"
)

# Vendored TextEditor (now under vendor/ImGuiColorTextEdit — see
# VENDOR_TEXTEDITOR_SOURCES above)
set_source_files_properties(${VENDOR_TEXTEDITOR_SOURCES} PROPERTIES
    COMPILE_FLAGS "${VENDORED_WARN_FLAGS}"
)

# ── Main executable ──────────────────────────────────────
add_executable(koncepcja main.cpp)
target_link_libraries(koncepcja PRIVATE koncepcja_lib)

# Only the separately packaged Windows installer links WinSparkle. Leave
# its settings off the rest of the library, so repackaging the static ZIP
# build recompiles just the updater and relinks the executable.
if(KONCPC_WINSPARKLE_DIR)
    if(NOT MSVC OR NOT KONCPC_RELEASE_BUILD OR NOT KONCPC_BUILD_MODERN_UI)
        message(FATAL_ERROR "WinSparkle needs a Windows release with the UI")
    endif()
    if(NOT KONCPC_SPARKLE_KEY MATCHES "^[A-Za-z0-9+/]+=$")
        message(FATAL_ERROR "Missing Sparkle EdDSA public key")
    endif()
    set_property(SOURCE src/updater_generic.cpp APPEND PROPERTY
        INCLUDE_DIRECTORIES "${KONCPC_WINSPARKLE_DIR}/include")
    set_property(SOURCE src/updater_generic.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS KONCPC_WINSPARKLE_KEY="${KONCPC_SPARKLE_KEY}")
    # winsparkle.h also names the import library with pragma comment(lib).
    target_link_directories(koncepcja PRIVATE
        "${KONCPC_WINSPARKLE_DIR}/${CMAKE_GENERATOR_PLATFORM}/Release")
    target_link_libraries(koncepcja PRIVATE WinSparkle)
endif()

# tools/fb_dump: copies the latest frame out of a running core's frame ring
# (beads-0ir.3, docs/protocol/fb-ring-v1.md). Plain C, no emulator headers;
# test/integrated/kcpc/test_fb_ring.py runs it.
add_executable(fb_dump tools/fb_dump.c)
set_target_properties(fb_dump PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(fb_dump PRIVATE rt)
endif()

if(WIN32)
    # Link as a Windows GUI app (no console window) for Release. The UI-free
    # build has no window at all: it stays a console program, so the startup
    # manifest and the logs reach the terminal that started it.
    if(KONCPC_BUILD_MODERN_UI)
        set_target_properties(koncepcja PROPERTIES
            WIN32_EXECUTABLE $<NOT:$<CONFIG:Debug>>
        )
    endif()
    # Embed the application icon.  Without an ICON resource the executable
    # shows the generic Windows binary icon in Explorer, the taskbar and
    # Alt-Tab.  The .rc references koncepcja.ico relative to its own
    # directory, so the include path has to name that directory.
    target_sources(koncepcja PRIVATE resources/koncepcja.rc)
    set_source_files_properties(resources/koncepcja.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/resources/koncepcja.ico;${CMAKE_SOURCE_DIR}/resources/koncepcja.manifest"
    )
    # The manifest that makes the process code page UTF-8.  Microsoft's linker
    # merges it into the one it writes; a GNU link takes it from the .rc.
    if(MSVC)
        target_sources(koncepcja PRIVATE resources/koncepcja.manifest)
    else()
        set_property(SOURCE resources/koncepcja.rc
            APPEND PROPERTY COMPILE_DEFINITIONS KONCPC_RC_MANIFEST)
    endif()

    # Stage the runtime assets beside the executable so it runs from its own
    # directory -- double-clicked from Explorer, copied elsewhere, or launched
    # by a debugger.  Resource paths derive from the working directory, so
    # without this the binary aborts with "Couldn't open ROM file" anywhere
    # except the source root.
    #
    # The seed config is what makes it self-contained: getConfigurationFilename()
    # already prefers a koncepcja.cfg next to the binary and switches the
    # working directory to match, which is the path Finder/Explorer launches
    # take.  copy_directory_if_different keeps rebuilds cheap.
    add_custom_command(TARGET koncepcja POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                "${CMAKE_SOURCE_DIR}/rom" "$<TARGET_FILE_DIR:koncepcja>/rom"
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                "${CMAKE_SOURCE_DIR}/resources"
                "$<TARGET_FILE_DIR:koncepcja>/resources"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_SOURCE_DIR}/koncepcja.cfg.example"
                "$<TARGET_FILE_DIR:koncepcja>/koncepcja.cfg"
        COMMENT "Staging rom/, resources/ and a seed koncepcja.cfg next to koncepcja.exe"
        VERBATIM
    )
endif()

# ── Test executable ──────────────────────────────────────
# The unit tests cover the modern UI too (DevTools render tests, the pause
# hub, the command palette), so they link only into a UI build. A
# KONCPC_BUILD_MODERN_UI=OFF build is the `koncepcja -H` binary alone; CI
# checks it end to end (headless_smoke --ui-free, ipc_harness under -H).
if(NOT KONCPC_BUILD_MODERN_UI)
    message(STATUS "KONCPC_BUILD_MODERN_UI=OFF — test_runner not built")
else()
    # googletest: use local directory if present, otherwise fetch from GitHub
    if(KONCPC_STATIC_CRT)
        set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
    else()
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    endif()
    set(BUILD_GMOCK ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    if(EXISTS "${CMAKE_SOURCE_DIR}/googletest/CMakeLists.txt")
        add_subdirectory(googletest EXCLUDE_FROM_ALL)
    else()
        # The commit scripts/fetch-googletest.sh names, in one place.
        file(STRINGS scripts/fetch-googletest.sh GOOGLETEST_COMMIT
             REGEX "^COMMIT=")
        string(REGEX MATCH "[0-9a-f]+" GOOGLETEST_COMMIT "${GOOGLETEST_COMMIT}")
        include(FetchContent)
        FetchContent_Declare(
            googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG        ${GOOGLETEST_COMMIT}
        )
        FetchContent_MakeAvailable(googletest)
    endif()

    # Recursive: the makefile uses find, so test/hw (board_smoke, crtc, asic,
    # fuse/sst conformance, ...) must be in too — a plain GLOB silently dropped
    # them from the MSVC test_runner (beads-r9b2). No fixture .cpp live under
    # test/ (only test/main.cpp has main()).
    file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS test/*.cpp)

    add_executable(test_runner ${TEST_SOURCES})
    target_include_directories(test_runner PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/test
    )
    target_link_libraries(test_runner PRIVATE
        koncepcja_lib
        gtest
        gmock
    )

    # Absolute source-tree path so version_source_test can find the manifest whatever
    # directory ctest launches from.  TEST-ONLY: as a PUBLIC define on koncepcja_lib
    # it baked the build machine's path into every shipped object.
    target_compile_definitions(test_runner PRIVATE KONCPC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

    if(MSVC)
        # The program's manifest, so the tests read paths as it does (UTF-8).
        target_sources(test_runner PRIVATE resources/koncepcja.manifest)
        # Relax warnings for test code
        target_compile_options(test_runner PRIVATE /W3 /wd4201 /wd4244 /wd4267 /wd4100)
    elseif(WIN32)
        target_sources(test_runner PRIVATE resources/koncepcja.rc)
    endif()

    # Register tests with CTest
    include(CTest)
    add_test(NAME unit_tests COMMAND test_runner --gtest_shuffle)
endif()
