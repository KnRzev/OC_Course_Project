cmake_minimum_required(VERSION 3.16)
project(Course_Project C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_executable(Course_Project main.c)
target_compile_options(Course_Project PRIVATE -Wall -Wextra -Wpedantic)
