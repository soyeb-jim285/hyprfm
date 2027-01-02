cmake_minimum_required(VERSION 3.20)
project(hyprfm VERSION 0.7.1 LANGUAGES CXX)

include(GNUInstallDirs)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0 gio-unix-2.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 DBus Svg Network Concurrent)
find_package(KF6WindowSystem QUIET)

set(HYPRFM_PROFILE standard CACHE STRING "Built-in plugin profile: minimal, standard, full")
set_property(CACHE HYPRFM_PROFILE PROPERTY STRINGS minimal standard full)
if(NOT HYPRFM_PROFILE MATCHES "^(minimal|standard|full)$")
    message(FATAL_ERROR "Unknown HYPRFM_PROFILE=${HYPRFM_PROFILE}")
endif()
set(hyprfm_optional_default ON)
if(HYPRFM_PROFILE STREQUAL "minimal")
    set(hyprfm_optional_default OFF)
endif()
function(hyprfm_plugin_option key description default)
    set(${key} AUTO CACHE STRING "${description} (AUTO follows the profile)")
    set_property(CACHE ${key} PROPERTY STRINGS AUTO ON OFF)
    if("${${key}}" STREQUAL "AUTO")
        set(${key} ${default} PARENT_SCOPE)
    elseif(NOT "${${key}}" MATCHES "^(ON|OFF|TRUE|FALSE|0|1)$")
        message(FATAL_ERROR "Invalid ${key}=${${key}}")
    endif()
endfunction()
hyprfm_plugin_option(HYPRFM_WORKERS "Isolated community JavaScript formatters" ${hyprfm_optional_default})
if(HYPRFM_WORKERS)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND Qt6_VERSION VERSION_GREATER_EQUAL 6.6)
        pkg_check_modules(SECCOMP QUIET IMPORTED_TARGET libseccomp)
    endif()
    if(NOT TARGET PkgConfig::SECCOMP)
        if(NOT "$CACHE{HYPRFM_WORKERS}" STREQUAL "AUTO")
            message(FATAL_ERROR "HYPRFM_WORKERS requires Linux, Qt 6.6+ and libseccomp")
        endif()
        set(HYPRFM_WORKERS OFF)
    endif()
endif()
set(hyprfm_plugins git disk-usage metadata terminal bulk-rename view-detailed view-miller
    quick-preview recents devices cloud remote search thumbnails preview-pdf archive sidebar bookmarks
    preview-text preview-markdown preview-code preview-table preview-font preview-image preview-video)
foreach(id IN LISTS hyprfm_plugins)
    if(NOT id STREQUAL "terminal")
        string(MAKE_C_IDENTIFIER "${id}" key)
        string(TOUPPER "${key}" key)
        hyprfm_plugin_option(HYPRFM_${key} "Build ${id}" ${hyprfm_optional_default})
        if(HYPRFM_PROFILE STREQUAL "full" AND NOT HYPRFM_${key})
            message(FATAL_ERROR "The full profile requires ${id}")
        endif()
    endif()
endforeach()

# Resolve each request independently. A failed optional request must not
# leave providers enabled solely for that request.
find_program(HYPRFM_ZIG zig)
if(HYPRFM_ZIG AND hyprfm_optional_default)
    set(hyprfm_terminal_default ON)
else()
    set(hyprfm_terminal_default OFF)
endif()
hyprfm_plugin_option(HYPRFM_TERMINAL "Built-in terminal (libghostty-vt, needs zig)" ${hyprfm_terminal_default})

foreach(id IN LISTS hyprfm_plugins)
    set(manifest_path "${PROJECT_SOURCE_DIR}/plugins/${id}/plugin.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest_path}")
    file(READ "${manifest_path}" manifest)
    string(JSON count LENGTH "${manifest}" requires)
    string(MAKE_C_IDENTIFIER "${id}" key)
    string(TOUPPER "HYPRFM_${key}" option_key)
    set(option_for_${id} "${option_key}")
    set(requires_${id} "")
    while(count GREATER 0)
        math(EXPR count "${count}-1")
        string(JSON dep GET "${manifest}" requires ${count})
        if(NOT dep IN_LIST hyprfm_plugins)
            message(FATAL_ERROR "Unknown dependency ${dep} for ${id}")
        endif()
        list(APPEND requires_${id} "${dep}")
    endwhile()
endforeach()

function(hyprfm_resolve id stack)
    if(id IN_LIST stack)
        message(FATAL_ERROR "Plugin dependency cycle: ${stack};${id}")
    endif()
    list(APPEND stack "${id}")
    set(key "${option_for_${id}}")
    if(NOT ${key} AND NOT "$CACHE{${key}}" STREQUAL "AUTO")
        set(missing "${id}" PARENT_SCOPE)
        return()
    endif()
    set(resolved "${id}")
    foreach(dep IN LISTS requires_${id})
        hyprfm_resolve("${dep}" "${stack}")
        if(missing)
            set(missing "${missing}" PARENT_SCOPE)
            return()
        endif()
        list(APPEND resolved ${closure})
    endforeach()
    set(closure "${resolved}" PARENT_SCOPE)
endfunction()

set(selected "")
foreach(id IN LISTS hyprfm_plugins)
    set(key "${option_for_${id}}")
    if(${key})
        set(missing "")
        hyprfm_resolve("${id}" "")
        if(NOT missing)
            list(APPEND selected ${closure})
        elseif(NOT "$CACHE{${key}}" STREQUAL "AUTO")
            message(FATAL_ERROR "${id} requires ${missing}")
        endif()
    endif()
endforeach()
foreach(id IN LISTS hyprfm_plugins)
    if(id IN_LIST selected)
        set(${option_for_${id}} ON)
    else()
        set(${option_for_${id}} OFF)
    endif()
endforeach()

# Built-in terminal on libghostty-vt, Ghostty's terminal core (MIT). Its C API
# is only on Ghostty's main branch so far, hence the pinned commit; building it
# needs Zig 0.17 on PATH, so the terminal is left out where there is no zig.
if(HYPRFM_PROFILE STREQUAL "full" AND NOT HYPRFM_TERMINAL)
    message(FATAL_ERROR "The full profile requires HYPRFM_TERMINAL (Zig 0.17)")
endif()
if(HYPRFM_TERMINAL)
    enable_language(C)
    include(FetchContent)
    set(ZIG_EXECUTABLE "${HYPRFM_ZIG}" CACHE FILEPATH "Zig compiler for libghostty-vt")
    # The wrapper only optimises release build types; an unoptimised terminal
    # core is too slow to type into, whatever HyprFM itself is built as.
    if(NOT CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$")
        set(GHOSTTY_ZIG_BUILD_FLAGS "-Doptimize=ReleaseFast" CACHE STRING "" FORCE)
    endif()
    # Without an explicit version Ghostty asks git, and git finds HyprFM's
    # checkout around build/_deps: on a release tag (v0.7.0) Ghostty panics
    # "tagged releases must be in vX.Y.Z format matching build.zig". The
    # value is cosmetic; it only has to be a semantic version.
    set(_ghostty_flags "${GHOSTTY_ZIG_BUILD_FLAGS}")
    if(NOT _ghostty_flags MATCHES "-Dversion-string=")
        list(APPEND _ghostty_flags "-Dversion-string=1.3.2-dev")
        set(GHOSTTY_ZIG_BUILD_FLAGS "${_ghostty_flags}" CACHE STRING "" FORCE)
    endif()
    # Zig targets the build machine's CPU by default. The CI runner has
    # AVX-512, so the AppImage died with SIGILL (in Zig's memset) on CPUs
    # without it. Nix and Flatpak already pass this; make it the default.
    if(NOT _ghostty_flags MATCHES "-Dcpu=")
        list(APPEND _ghostty_flags "-Dcpu=baseline")
        set(GHOSTTY_ZIG_BUILD_FLAGS "${_ghostty_flags}" CACHE STRING "" FORCE)
    endif()
    FetchContent_Declare(ghostty
        URL https://github.com/ghostty-org/ghostty/archive/da5936c2287cd7f466acdad3cc000de5ce35ccaa.tar.gz
        URL_HASH SHA256=aba3c7bd4488cf2915edc8abe03c06e0057c2a8d820dbb34ee424d527bc88855
        # Only the static library HyprFM links; none of Ghostty's install rules.
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(ghostty)
endif()

add_subdirectory(src)

# Install themes
install(DIRECTORY themes/ DESTINATION share/hyprfm/themes FILES_MATCHING PATTERN "*.toml")

# Install the generated HyprFM QML module: qmldir + qml/ tree + qmltypes.
# The qmldir keeps Qt's `prefer :/HyprFM/`, so at runtime the module resolves
# to the qmlcachegen-compiled qrc payload and nothing is recompiled on launch
# (a random AppImage mount path defeats the on-disk .qmlc cache every start).
# The on-disk tree is only the fallback main.cpp uses when the qrc load fails,
# as it did with Qt 6.7.3 NO_CACHEGEN in v0.4.14 ("SettingsPanel is not a
# type"); release builds force HYPRFM_ENABLE_QML_CACHEGEN=ON for that reason.
install(DIRECTORY ${CMAKE_BINARY_DIR}/src/HyprFM/
    DESTINATION share/hyprfm/HyprFM
    FILES_MATCHING
        PATTERN "*.qml"
        PATTERN "qmldir"
        PATTERN "*.qmltypes")


option(BUILD_TESTS "Build tests" ON)
if(BUILD_TESTS)
    enable_testing()
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_subdirectory(tests)
endif()
