# SentinelDrive firmware — ESP-IDF meta-build entry point (CMake ≥ 3.16)
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sentineldrive)
# Pack spiffs_image/ (command images, initial files) into the 'storage' partition at flash time
spiffs_create_partition_image(storage spiffs_image FLASH_IN_PROJECT)
