cmake_minimum_required(VERSION 3.16)
project(RAVZIX-CHEATS LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)

include(FetchContent)
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.90.0)
FetchContent_MakeAvailable(imgui)

add_executable("RAVZIX CHEATS" WIN32 main.cpp)

target_sources("RAVZIX CHEATS" PRIVATE
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)

target_include_directories("RAVZIX CHEATS" PRIVATE
    ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)

target_link_libraries("RAVZIX CHEATS" PRIVATE d3d11 dxgi dwmapi user32)
target_compile_options("RAVZIX CHEATS" PRIVATE /W4 /permissive-)

set_target_properties("RAVZIX CHEATS" PROPERTIES OUTPUT_NAME "RAVZIX CHEATS")
