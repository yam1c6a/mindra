cmake_minimum_required(VERSION 3.20)
project(mindra_ui_chatlog LANGUAGES CXX)

add_executable(mindra_ui_chatlog WIN32 main.cpp)

target_compile_features(mindra_ui_chatlog PRIVATE cxx_std_17)
target_compile_options(mindra_ui_chatlog PRIVATE /utf-8)

target_link_libraries(mindra_ui_chatlog PRIVATE
    shell32
    gdiplus
    user32
    gdi32
    ole32
)
