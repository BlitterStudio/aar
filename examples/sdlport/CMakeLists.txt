# Build Snake with SDL2 on a PC. The AAR backend builds from the repository
# root (make check-a32-snake) and through the host runner (its snake target).
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)
project(snake C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

find_package(SDL2 REQUIRED)
add_executable(snake main.c game.c platform_sdl.c)
if(TARGET SDL2::SDL2)
  target_link_libraries(snake PRIVATE SDL2::SDL2)
elseif(TARGET SDL2::SDL2-static)
  target_link_libraries(snake PRIVATE SDL2::SDL2-static)
else()
  target_include_directories(snake PRIVATE ${SDL2_INCLUDE_DIRS})
  target_link_libraries(snake PRIVATE ${SDL2_LIBRARIES})
endif()
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(snake PRIVATE -Wall -Wextra -Werror)
endif()
