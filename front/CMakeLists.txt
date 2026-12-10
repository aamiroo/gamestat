cmake_minimum_required(VERSION 3.15)
project("GameStat Overlay" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Find required libraries
find_package(PkgConfig REQUIRED)
pkg_check_modules(GLFW3 REQUIRED glfw3)
find_package(Vulkan REQUIRED)
pkg_check_modules(PNG REQUIRED libpng)
# X11 + XShape (+ XRandr, required by GLFW native X11 header): used to make the overlay window override-redirect so it can sit above
# fullscreen games on X11 (see x11_overlay.h). Optional: without them the overlay still
# builds and behaves as a normal Always-on-Top window.
pkg_check_modules(GS_X11 QUIET x11 xext xrandr)

# Add Dear ImGui source files from project directory
# Default: <project root>/imgui (this file is in <project root>/front)
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../imgui" CACHE PATH "Dear ImGui source directory")

# Collect ImGui source files
file(GLOB IMGUI_SOURCES
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_demo.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
)

# Collect ImGui backend files (GLFW + Vulkan)
file(GLOB IMGUI_BACKEND_SOURCES
    "${IMGUI_DIR}/backends/imgui_impl_glfw.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp"
)

file(GLOB IMGUI_BACKEND_HEADERS
    "${IMGUI_DIR}/imgui.h"
    "${IMGUI_DIR}/imgui_internal.h"
    "${IMGUI_DIR}/imconfig.h"
    "${IMGUI_DIR}/backends/imgui_impl_glfw.h"
    "${IMGUI_DIR}/backends/imgui_impl_vulkan.h"
    "${IMGUI_DIR}/imstb_rectpack.h"
    "${IMGUI_DIR}/imstb_texfont.h"
    "${IMGUI_DIR}/imstb_textedit.h"
    "${IMGUI_DIR}/imstb_truetype.h"
)

# Application source files
set(APP_SOURCES
    main.cpp
    backend.cpp
    overlay.cpp
    metrics.cpp
    x11_overlay.cpp
)

# Application headers
set(APP_HEADERS
    backend.h
    overlay.h
    metrics.h
    x11_overlay.h
)

add_library(imgui STATIC ${IMGUI_SOURCES} ${IMGUI_BACKEND_SOURCES})
target_include_directories(imgui PUBLIC
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
    ${GLFW3_INCLUDE_DIRS}
)
target_link_libraries(imgui PUBLIC Vulkan::Vulkan)
# Make <GLFW/glfw3.h> pull in <vulkan/vulkan.h> (needed for glfwCreateWindowSurface etc.)
# and not the OpenGL headers. Propagates to game_stat_overlay through the imgui target.
target_compile_definitions(imgui PUBLIC GLFW_INCLUDE_NONE GLFW_INCLUDE_VULKAN)

add_executable(game_stat_overlay
    ${APP_SOURCES}
    ${APP_HEADERS}
)

target_link_libraries(game_stat_overlay PRIVATE
    imgui
    Vulkan::Vulkan
    ${GLFW3_LDFLAGS}
    ${PNG_LIBRARIES}
    m
)

if(GS_X11_FOUND)
    target_compile_definitions(game_stat_overlay PRIVATE GAMESTAT_HAVE_X11)
    target_include_directories(game_stat_overlay PRIVATE ${GS_X11_INCLUDE_DIRS})
    target_link_libraries(game_stat_overlay PRIVATE ${GS_X11_LDFLAGS})
else()
    message(WARNING "x11/xext/xrandr not found: overlay cannot rise above fullscreen games on X11")
endif()

# Include directories
target_include_directories(game_stat_overlay PRIVATE
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
    "${CMAKE_CURRENT_SOURCE_DIR}/nlohmann"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    ${GLFW3_INCLUDE_DIRS}
    ${PNG_INCLUDE_DIRS}
)

# Set target properties for better performance and behavior
set_target_properties(game_stat_overlay PROPERTIES
    CXX_VISIBILITY_PRESET "hidden"
    SYMBOLOGY "DEBUG"
    BUILD_RPATH "$ORIGIN"
)