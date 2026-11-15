cmake_minimum_required(VERSION 3.16)

# Shown on the dashboard page, in the boot log, in the footer of the panel and
# in /api/metrics, so an OTA update can be confirmed by reading the version back.
# Bump on every change: PATCH for a fix, MINOR for a feature, and only a broken
# partition layout or wire protocol earns a MAJOR.
set(PROJECT_VER "1.5.0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32_s3_monitor)
