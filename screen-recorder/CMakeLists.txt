cmake_minimum_required(VERSION 3.21)
project(BizzuxScreenRecorder VERSION 0.1.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(BizzuxScreenRecorder WIN32
  src/main.cpp src/ui.cpp src/ui.h src/recorder.cpp src/recorder.h src/mixer.h
  resources/app.rc resources/resources.qrc)
target_compile_definitions(BizzuxScreenRecorder PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(BizzuxScreenRecorder PRIVATE /permissive- /W3 /utf-8 /EHsc)
target_link_libraries(BizzuxScreenRecorder PRIVATE Qt6::Widgets)
