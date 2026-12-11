cmake_minimum_required(VERSION 3.20)
project(gpu_tcg_experimental LANGUAGES CXX)

find_package(Vulkan REQUIRED)
find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)

set(SHADER_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/shaders/neon_batch.comp)
set(SHADER_BINARY ${CMAKE_CURRENT_BINARY_DIR}/neon_batch.comp.spv)
add_custom_command(
    OUTPUT ${SHADER_BINARY}
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.1 -o ${SHADER_BINARY} ${SHADER_SOURCE}
    DEPENDS ${SHADER_SOURCE}
    VERBATIM)
add_custom_target(gpu_tcg_shader DEPENDS ${SHADER_BINARY})

add_executable(gpu_tcg_bench src/main.cpp)
add_dependencies(gpu_tcg_bench gpu_tcg_shader)
target_compile_features(gpu_tcg_bench PRIVATE cxx_std_17)
target_link_libraries(gpu_tcg_bench PRIVATE Vulkan::Vulkan)
target_compile_definitions(gpu_tcg_bench PRIVATE GPU_TCG_SHADER_PATH="${SHADER_BINARY}")
if(MSVC)
    target_compile_options(gpu_tcg_bench PRIVATE /W4 /permissive-)
else()
    target_compile_options(gpu_tcg_bench PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
endif()
