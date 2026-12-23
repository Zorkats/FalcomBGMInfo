cmake_minimum_required(VERSION 3.20)
project(FalcomBGMInfoToastTests LANGUAGES CXX)
enable_testing()
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../src/include/imgui")
add_executable(toast_scaling toast_scaling.cpp
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp")
target_compile_features(toast_scaling PRIVATE cxx_std_17)
target_include_directories(toast_scaling PRIVATE ../../src/include "${IMGUI_DIR}")
add_test(NAME toast_scaling COMMAND toast_scaling
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../..")
