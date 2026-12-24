cmake_minimum_required(VERSION 3.16)
project(hoja_battery_helpers C)

enable_testing()
add_executable(hoja_battery_helpers battery_helpers.c)
target_compile_features(hoja_battery_helpers PRIVATE c_std_11)
target_include_directories(hoja_battery_helpers PRIVATE ../../include)
add_test(NAME hoja_battery_helpers COMMAND hoja_battery_helpers)
