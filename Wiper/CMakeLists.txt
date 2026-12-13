cmake_minimum_required(VERSION 3.21)
project(Wiper CXX)

# Default to an optimised build. With no CMAKE_BUILD_TYPE a single-config
# generator (Makefiles, Ninja) compiles with no -O flag at all, i.e. -O0 --
# which is how every plugin here was built, render loop included, until this
# was noticed. Only a default: -DCMAKE_BUILD_TYPE=Debug still wins, and
# multi-config generators (Xcode) pick per build instead.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (default Release)" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

if(NOT APPLE)
    message(FATAL_ERROR "Wiper currently only targets macOS (FFGL .bundle build).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Wiper is a standalone project (its own CMAKE_SOURCE_DIR), sharing only the
# repo-root FFGL SDK/tooling with the sibling plugins -- not each other's plugin
# code. REPO_ROOT is the one indirection needed to reach those.
set(REPO_ROOT "${CMAKE_SOURCE_DIR}/..")

# FFGL SDK example plugins are not built: FFGL_BUILD_EXAMPLE_PLUGINS defaults to OFF
# automatically here because we're including the SDK as a subdirectory of our own
# project (CMAKE_SOURCE_DIR != vendor/ffgl's CMAKE_CURRENT_SOURCE_DIR).
add_subdirectory("${REPO_ROOT}/vendor/ffgl" "${CMAKE_BINARY_DIR}/vendor-ffgl")

# tinyxml2 is two plain committed files here rather than a submodule, following
# Outliner/Tiler rather than Chaser/Bumper/Random -- see CLAUDE.md.
add_library(Wiper MODULE
    src/WiperPlugin.h
    src/WiperPlugin.cpp
    src/WipeMath.h
    src/WipeMath.cpp
    src/DirectionsParser.h
    src/DirectionsParser.cpp
    src/ScreenSetupParser.h
    src/ScreenSetupParser.cpp
    src/SequenceFileParser.h
    src/SequenceFileParser.cpp
    src/StatusWriter.h
    vendor/tinyxml2/tinyxml2.h
    vendor/tinyxml2/tinyxml2.cpp
)

target_link_libraries(Wiper PRIVATE
    ffgl::sdk
    "-framework OpenGL"
    "-framework CoreFoundation"
)

target_include_directories(Wiper PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/vendor/tinyxml2"
)

# Dev-loop shader loading: read straight from disk so edits show up on the
# next build without a re-embed step, same convention as Chaser/Tiler.
target_compile_definitions(Wiper PRIVATE
    WIPER_SHADER_DIR="${CMAKE_SOURCE_DIR}/shaders"
)

# Verzija bundla (CFBundleShortVersionString in CFBundleVersion). Enaka v vseh
# enajstih vticnikih; scripts/make_release.sh jo poda z -DP6_BUNDLE_VERSION.
set(P6_BUNDLE_VERSION "1.0.0" CACHE STRING "Bundle version (CFBundleShortVersionString and CFBundleVersion)")

# Izdajna gradnja (scripts/make_release.sh): shaderji gredo v
# Contents/Resources bundla in vticnik jih bere od tam, ker uporabnikov Mac te
# izvorne mape nima. Privzeto OFF: razvojna gradnja jih bere iz shaders/.
option(P6_SHADERS_IN_BUNDLE "Copy the shaders into the bundle and load them from there (release builds)" OFF)
if(P6_SHADERS_IN_BUNDLE)
    file(GLOB P6_SHADER_FILES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/shaders/*.vert"
        "${CMAKE_SOURCE_DIR}/shaders/*.frag"
    )
    target_sources(Wiper PRIVATE ${P6_SHADER_FILES})
    set_source_files_properties(${P6_SHADER_FILES} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_compile_definitions(Wiper PRIVATE P6_SHADERS_IN_BUNDLE=1)
endif()

set_target_properties(Wiper PROPERTIES
    BUNDLE TRUE
    BUNDLE_EXTENSION "bundle"
    OUTPUT_NAME "Wiper"
    PREFIX ""
    MACOSX_BUNDLE_INFO_PLIST "${REPO_ROOT}/cmake/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.gregorkunc.wiper"
    MACOSX_BUNDLE_BUNDLE_NAME "Wiper"
    MACOSX_BUNDLE_BUNDLE_VERSION "${P6_BUNDLE_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${P6_BUNDLE_VERSION}"
)

# Ad hoc podpis celega bundla po vsaki gradnji. Linker podpise samo binarno
# datoteko, zato je podpis bundla neveljaven ("code has no resources but
# signature indicates they must be present") in novejsi macOS ga v Arena
# zavrne. scripts/make_release.sh na koncu podpise se enkrat.
add_custom_command(TARGET Wiper POST_BUILD
    COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:Wiper>"
    VERBATIM
)

# Dev-loop install target: symlinks the built .bundle into Resolume's
# "Extra Effects" folder so `cmake --build build --target install_dev`
# is all that's needed between edit/build/test cycles.
add_custom_target(install_dev
    COMMAND "${REPO_ROOT}/scripts/install_dev.sh" "$<TARGET_BUNDLE_DIR:Wiper>"
    DEPENDS Wiper
    COMMENT "Symlinking Wiper.bundle into ~/Documents/Resolume/Extra Effects"
)
