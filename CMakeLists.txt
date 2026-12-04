cmake_minimum_required(VERSION 3.22)
project(RandomJumpscare LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(FetchContent)
FetchContent_Declare(
  levilaunchroid
  GIT_REPOSITORY https://github.com/LiteLDev/LeviLaunchroid.git
  GIT_TAG v1.6.1
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR app/src/main/cpp/preloader
)
FetchContent_MakeAvailable(levilaunchroid)
add_library(random_jumpscare SHARED src/RandomJumpscare.cpp)
target_link_libraries(random_jumpscare PRIVATE preloader log)
target_compile_options(random_jumpscare PRIVATE -Wall -Wextra)
