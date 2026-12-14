cmake_minimum_required(VERSION 3.25)
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
endif()
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)

project(DirtTownResilientLoader LANGUAGES C CXX ASM_MASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(LOADER_VERSION "4.1.0" CACHE STRING "Mod loader version")
set(DEFAULT_UPDATE_REPO "StizzyBee/DirtTownResilientLoader" CACHE STRING "Default GitHub owner/repo for auto-updates")

add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _CRT_SECURE_NO_WARNINGS
    DT_LOADER_VERSION="${LOADER_VERSION}"
    DT_DEFAULT_UPDATE_REPO="${DEFAULT_UPDATE_REPO}"
)

# --- Stage 1: Thin static version.dll proxy + auto-updater ---
add_library(version SHARED
    src/proxy/version_proxy.cpp
    src/proxy/version.def
    src/proxy/version.rc
)
set_target_properties(version PROPERTIES
    OUTPUT_NAME "version"
    PREFIX ""
    SUFFIX ".dll"
)
target_compile_options(version PRIVATE /W3 /EHsc /O2)
target_link_libraries(version PRIVATE user32 winhttp bcrypt)

# --- Dear ImGui 1.92.9 docking (matched to dirttown.exe layout) ---
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui-1.92.9-docking")
add_library(imgui_game STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
)
target_include_directories(imgui_game PUBLIC "${IMGUI_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src/core")
target_compile_definitions(imgui_game PUBLIC IMGUI_USER_CONFIG="loader_imconfig.h")
target_compile_options(imgui_game PRIVATE /W1 /EHsc /O2)

# --- Stage 2: CoreLoader.dll (resilient resolver + compatible runtime) ---
add_library(CoreLoader SHARED
    src/core/core_main.cpp
    src/core/core_exports.def
    src/core/core.rc
    src/resolver/pe_resolver.cpp
    src/core/kit_resilient.cpp
    src/core/kit_bring.cpp
    src/core/kit_light.cpp
    src/core/kit_notice.cpp
    src/core/kit_spawner.cpp
    src/core/kit_thunks.asm
    src/core/luau_bridge.cpp
    src/core/inspector.cpp
    src/core/manifest.cpp
    src/core/ml_api.cpp
    src/core/mod_config.cpp
    src/core/mod_dirs.cpp
    src/core/official.cpp
)
target_include_directories(CoreLoader PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resolver"
    "${CMAKE_CURRENT_SOURCE_DIR}/sdk"
)
target_compile_options(CoreLoader PRIVATE /W3 /EHsc /O2)
target_link_libraries(CoreLoader PRIVATE imgui_game user32 bcrypt)

# --- Offline C++ resolver verification tool ---
add_executable(test_cpp_resolver
    tools/test_cpp_resolver.cpp
    src/resolver/pe_resolver.cpp
)
target_include_directories(test_cpp_resolver PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/resolver")
target_compile_options(test_cpp_resolver PRIVATE /W3 /EHsc /O2)
