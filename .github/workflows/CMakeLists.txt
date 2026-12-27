cmake_minimum_required(VERSION 3.18)
project(WardrobeAML LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(WardrobeAML SHARED
    main.cpp
    deps/AML/mod/amlmod.cpp
    deps/AML/mod/logger.cpp
    deps/AML/mod/config.cpp
)

target_include_directories(WardrobeAML PRIVATE
    deps/AML
)

target_link_libraries(WardrobeAML PRIVATE log dl)
