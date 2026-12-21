cmake_minimum_required(VERSION 3.20)
project(FalcomBGMInfoLoaderSmoke LANGUAGES CXX)
add_executable(loader_smoke loader_smoke.cpp)
target_compile_features(loader_smoke PRIVATE cxx_std_17)
