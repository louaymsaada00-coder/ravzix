cmake_minimum_required(VERSION 3.16)
project(RAVZIX-CHEATS LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)

include(FetchContent)
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.90)
FetchContent_MakeAvailable(imgui)

add_executable(RavzixCheats WIN32 main.cpp)

target_sources(RavzixCheats PRIVATE
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)

target_include_directories(RavzixCheats PRIVATE
    ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)

target_link_libraries(RavzixCheats PRIVATE d3d11 dxgi dwmapi user32)
target_compile_options(RavzixCheats PRIVATE /W4 /permissive-)

set_target_properties(RavzixCheats PROPERTIES OUTPUT_NAME "RAVZIX CHEATS")
