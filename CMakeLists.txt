cmake_minimum_required(VERSION 3.16)
project(camera_radar CXX)
set(CMAKE_CXX_STANDARD 17)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBCAMERA REQUIRED libcamera)




# Portable libcamlite paths — override on CLI via -DCAMLITE_ROOT=/path/to/libcamlite
set(CAMLITE_ROOT "${CMAKE_SOURCE_DIR}/../libcamlite"
    CACHE PATH "Path to libcamlite repository root")

set(CAMLITE_INCLUDE "${CAMLITE_ROOT}/src"
    CACHE PATH "Path to libcamlite headers")
set(CAMLITE_DIR "${CAMLITE_ROOT}/build")


# TFLite — adjust path to where you installed it
find_library(TFLITE_LIB tensorflow-lite PATHS /usr/local/lib)
find_path(TFLITE_INCLUDE tensorflow/lite/c/c_api.h
    PATHS /usr/local/include)

add_executable(camera_radar
    main.cpp
    tflite_detector.cpp
    radar_gpio.cpp
    alert_sender.cpp
   preview_server.cpp
)
target_sources(camera_radar PRIVATE preview_server.cpp)
target_include_directories(camera_radar PRIVATE
    ${LIBCAMERA_INCLUDE_DIRS}
    ${TFLITE_INCLUDE}
    ${CAMLITE_INCLUDE} 
    ${CMAKE_SOURCE_DIR}   # for stb_image_write.h
)

target_link_libraries(camera_radar
    ${LIBCAMERA_LIBRARIES}
    ${TFLITE_LIB}
    ${CAMLITE_DIR}/libcamlite.so
    #camlite          # from libcamlite build
    gpiod
    mosquitto
    pthread
    stdc++fs         # filesystem
)
