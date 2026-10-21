cmake_minimum_required(VERSION 3.22)
project(vk_ppt LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT ANDROID)
  message(FATAL_ERROR "vk-ppt builds for Android only (use the NDK toolchain; build.ps1 does)")
endif()
if(NOT VULKAN_HEADERS)
  message(FATAL_ERROR "Set VULKAN_HEADERS to a Vulkan-Headers include directory")
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(VULKAN_REGISTRY "${VULKAN_HEADERS}/../registry/vk.xml" CACHE FILEPATH "Matching Vulkan registry")
set(CHAIN_SIZES "${CMAKE_CURRENT_BINARY_DIR}/device_chain_sizes.inc")
add_custom_command(OUTPUT "${CHAIN_SIZES}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_device_chain_sizes.py"
          "${VULKAN_REGISTRY}" "${VULKAN_HEADERS}/vulkan/vulkan_core.h" "${CHAIN_SIZES}"
  DEPENDS cmake/gen_device_chain_sizes.py "${VULKAN_REGISTRY}" "${VULKAN_HEADERS}/vulkan/vulkan_core.h"
  VERBATIM)
add_library(VkLayer_ppt SHARED layer/entry.cpp layer/draw.cpp layer/track.cpp layer/capture.cpp layer/csv.cpp layer/platform.cpp
  "${CHAIN_SIZES}")
target_include_directories(VkLayer_ppt PRIVATE "${VULKAN_HEADERS}" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(VkLayer_ppt PRIVATE log)
target_compile_definitions(VkLayer_ppt PRIVATE VK_NO_PROTOTYPES)
target_compile_options(VkLayer_ppt PRIVATE -fvisibility=hidden -Wall -Wextra -Wshadow)
target_link_options(VkLayer_ppt PRIVATE "-Wl,-Bsymbolic" "-Wl,--no-undefined" "-Wl,--exclude-libs,ALL" "-s")
