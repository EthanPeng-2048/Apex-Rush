cmake_minimum_required(VERSION 3.28)
project(mapconv LANGUAGES CXX)

# CSV map directory -> <name>.rushmap (KVRec). Built only when
# APEX_BUILD_TOOLS=ON (debug-tools preset; never in release).
#
# upgrade.cpp 是 v3 → v4 的一次性转换器（docs/track-v4.md §5）：它读 v3 的
# track.csv/sections.csv，产出 v4 作者源。v3 的读取代码只活在这里，运行时
# 与 mapconv 的常规路径都不认识断面折线。
add_executable(mapconv main.cpp upgrade.cpp)
target_link_libraries(mapconv PRIVATE rush::engine)
target_compile_features(mapconv PRIVATE cxx_std_23)
