# Desktop simulator: the real app (core + app) with LVGL on a virtual screen.
#   cmake -S sim -B build/sim [-DLVGL_DIR=/path/to/lvgl]
cmake_minimum_required(VERSION 3.16)
project(espmaps_sim C)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(LVGL_DIR "" CACHE PATH "LVGL source tree (downloaded when empty)")
if(NOT LVGL_DIR)
  include(FetchContent)
  FetchContent_Declare(lvgl_src GIT_REPOSITORY https://github.com/lvgl/lvgl.git GIT_TAG v9.3.0 GIT_SHALLOW TRUE)
  FetchContent_GetProperties(lvgl_src)
  if(NOT lvgl_src_POPULATED)
    FetchContent_Populate(lvgl_src)
  endif()
  set(LVGL_DIR ${lvgl_src_SOURCE_DIR})
endif()

file(GLOB_RECURSE LVGL_SRC ${LVGL_DIR}/src/*.c)
add_library(lvgl STATIC ${LVGL_SRC})
target_include_directories(lvgl PUBLIC ${LVGL_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
target_compile_options(lvgl PRIVATE -w)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../core ${CMAKE_BINARY_DIR}/core)

add_executable(espmaps-sim main.c ../app/app.c ../app/ui.c)
target_include_directories(espmaps-sim PRIVATE ../app ../core/third_party)
target_link_libraries(espmaps-sim emcore lvgl m)
target_compile_options(espmaps-sim PRIVATE -Wall -Wno-unused-parameter -Wno-format-truncation)
