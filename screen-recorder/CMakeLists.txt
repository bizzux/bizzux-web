cmake_minimum_required(VERSION 3.21)
project(BizzuxScreenRecorder VERSION 0.2.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
add_executable(BizzuxScreenRecorder WIN32
  src/main.cpp src/ui.cpp src/ui.h src/recorder.cpp src/recorder.h src/mixer.h
  src/license.cpp src/license.h src/license_pubkey.h src/licensedlg.cpp src/licensedlg.h
  resources/app.rc resources/resources.qrc)
target_compile_definitions(BizzuxScreenRecorder PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(BizzuxScreenRecorder PRIVATE /permissive- /W3 /utf-8 /EHsc)
target_link_libraries(BizzuxScreenRecorder PRIVATE Qt6::Widgets Qt6::Network)

# Developer tools, not installed: licence unit tests and a command-line licence client.
foreach(tool licensetest licensecli)
  add_executable(${tool} tools/${tool}.cpp src/license.cpp src/license.h src/recorder.cpp src/recorder.h src/mixer.h)
  target_compile_definitions(${tool} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_compile_options(${tool} PRIVATE /permissive- /W3 /utf-8 /EHsc)
  target_link_libraries(${tool} PRIVATE Qt6::Core Qt6::Network)
endforeach()
