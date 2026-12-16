#
#  CMakeLists.txt
#  TSMoveables
#
#  Copyright 2010-2026 Saxon Herschel Nicholls
#
#  The CTest check.vcpkg builds this against ts-moveables as vcpkg installs it from the working tree, with
#  snicholls-core from the family registry: the installed package stands alone. C++17, as ts-moveables allows.

cmake_minimum_required(VERSION 3.20)
project(ts_moveables_vcpkg_consumer CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(ts_moveables CONFIG REQUIRED)
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE snicholls::ts_moveables)
