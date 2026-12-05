cmake_minimum_required(VERSION 3.16)
project(memguard CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(memguard
    src/main.cpp
    src/common.cpp
    src/proc.cpp
    src/rules.cpp
    src/tomb.cpp
    src/http.cpp
)

target_include_directories(memguard PRIVATE src)
target_compile_options(memguard PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter -fno-ident)
target_link_options(memguard PRIVATE -static -pthread -s)
target_link_libraries(memguard PRIVATE pthread)
