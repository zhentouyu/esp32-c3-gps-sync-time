# ESP32-C3 GPS 高精度授时终端
# GPS 探测/配置 + NMEA/PPS 时间同步 + USB 二进制协议
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(gps-sync-time)
