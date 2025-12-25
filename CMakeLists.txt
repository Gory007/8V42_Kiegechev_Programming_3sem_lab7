cmake_minimum_required(VERSION 3.10.0)
project(bayan VERSION 0.1.0 LANGUAGES C CXX)

find_package(Boost REQUIRED COMPONENTS program_options filesystem regex)

add_executable(bayan 
    src/main.cpp
    src/bayan.cpp
    )

target_include_directories(bayan PRIVATE include)
target_link_libraries(bayan PRIVATE
    Boost::program_options
    Boost::filesystem
    Boost::regex
)