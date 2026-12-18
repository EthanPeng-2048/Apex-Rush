cmake_minimum_required(VERSION 3.28)
project(mapimport LANGUAGES CXX)

# GeoJSON / KML centreline -> v3 author source (CSV dir) for mapconv.
# Built only when APEX_BUILD_TOOLS=ON (debug-tools preset; never in release).
add_executable(mapimport main.cpp)
target_link_libraries(mapimport PRIVATE rush::engine)
target_compile_features(mapimport PRIVATE cxx_std_23)
