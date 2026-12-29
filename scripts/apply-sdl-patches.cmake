# Applies vendor/sdl-patches/*.patch to vendor/SDL, before SDL is built. A patch
# that is in already is left alone; one that does not fit stops the build.
#
# Every build of the bundled SDL goes through here: CMakeLists.txt includes this
# file, the others run it (scripts/apply-sdl-patches.sh, or cmake -P). CMake,
# because building SDL needs it anyway and Windows may have no bash.
get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_sdl "${_root}/vendor/SDL")
if(NOT EXISTS "${_sdl}/CMakeLists.txt")
    message(FATAL_ERROR "No SDL sources in ${_sdl}: run "
                        "git submodule update --init --recursive")
endif()

# git when vendor/SDL is a repository of its own. Otherwise (a source tarball,
# or no git) patch: inside another repository, git apply skips every file and
# still reports success.
find_program(KONCPC_GIT git)
find_program(KONCPC_PATCH patch)
mark_as_advanced(KONCPC_GIT KONCPC_PATCH)
set(_own_repository FALSE)
if(KONCPC_GIT)
    execute_process(
        COMMAND "${KONCPC_GIT}" rev-parse --show-prefix
        WORKING_DIRECTORY "${_sdl}" RESULT_VARIABLE _failed
        OUTPUT_VARIABLE _prefix OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NOT _failed AND _prefix STREQUAL "")
        set(_own_repository TRUE)
    endif()
endif()
if(_own_repository)
    set(_is_in "${KONCPC_GIT}" apply --reverse --check)
    set(_fits "${KONCPC_GIT}" apply --check)
    set(_apply "${KONCPC_GIT}" apply)
elseif(KONCPC_PATCH)
    set(_is_in "${KONCPC_PATCH}" -p1 -s -f -R --dry-run -i)
    set(_fits "${KONCPC_PATCH}" -p1 -s -f --dry-run -i)
    set(_apply "${KONCPC_PATCH}" -p1 -s -f -i)
else()
    message(FATAL_ERROR "Patching ${_sdl} needs git or patch")
endif()

file(GLOB _patches "${_root}/vendor/sdl-patches/*.patch")
if(NOT _patches)
    message(FATAL_ERROR "No patches in ${_root}/vendor/sdl-patches")
endif()
list(SORT _patches)
foreach(_patch IN LISTS _patches)
    get_filename_component(_name "${_patch}" NAME)
    execute_process(COMMAND ${_is_in} "${_patch}" WORKING_DIRECTORY "${_sdl}"
                    RESULT_VARIABLE _failed OUTPUT_QUIET ERROR_QUIET)
    if(NOT _failed)
        message(STATUS "SDL patch already applied: ${_name}")
        continue()
    endif()
    # Checked first: patch would leave the hunks that fit behind.
    execute_process(COMMAND ${_fits} "${_patch}" WORKING_DIRECTORY "${_sdl}"
                    RESULT_VARIABLE _failed)
    if(NOT _failed)
        execute_process(COMMAND ${_apply} "${_patch}"
                        WORKING_DIRECTORY "${_sdl}" RESULT_VARIABLE _failed)
    endif()
    if(_failed)
        message(FATAL_ERROR "SDL patch does not apply: ${_name}")
    endif()
    message(STATUS "SDL patch applied: ${_name}")
endforeach()
