cmake_minimum_required(VERSION 3.16)
project(layer4_load_balancer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(nlohmann_json REQUIRED)

add_executable(layer4_lb
    src/main.cpp
    src/backend_pool.cpp
    src/load_balancer.cpp
    src/config.cpp
    src/metrics_server.cpp
)

target_include_directories(layer4_lb PRIVATE include)

target_link_libraries(layer4_lb PRIVATE Threads::Threads OpenSSL::SSL OpenSSL::Crypto nlohmann_json::nlohmann_json)

if(UNIX)
    target_compile_options(layer4_lb PRIVATE -Wall -Wextra -Wpedantic)
endif()
