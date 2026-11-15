cmake_minimum_required(VERSION 3.16)

# Shown on the dashboard page, in the boot log and in /api/metrics, so an OTA
# update can be confirmed by reading the version back.
set(PROJECT_VER "1.2.0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32_s3_monitor)
