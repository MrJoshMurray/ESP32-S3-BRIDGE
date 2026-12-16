# ESP32-S3-BRIDGE: USB CDC and Bluetooth LE <-> MMDVM_HS modem UART, with the hat's OLED.
# Build:  idf.py set-target esp32s3 && idf.py build
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32-s3-bridge)
