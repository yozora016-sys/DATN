cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(datn_mouse)

target_include_directories(app PRIVATE ../common)
target_sources(app PRIVATE
  src/main.c
  src/config.c
  src/sensor.c
  src/esb_link.c
  src/ble_link.c
)
