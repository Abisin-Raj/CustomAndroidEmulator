cmake_minimum_required(VERSION 3.20)
project(CustomAndroidEmulator VERSION 0.1.0 LANGUAGES CXX)

option(CUSTOM_ANDROID_NO_LOGGING "Compile the launcher without application log calls" OFF)
if(CUSTOM_ANDROID_NO_LOGGING)
    add_compile_definitions(CUSTOM_ANDROID_NO_LOGGING)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Enable automatic compilation of Qt files
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Find required packages
find_package(Qt6 REQUIRED COMPONENTS Core Gui GuiPrivate Widgets Network OpenGLWidgets Sql Test)
find_package(nlohmann_json REQUIRED)
find_package(spdlog REQUIRED)
find_package(LibArchive REQUIRED)

# Print package status
message(STATUS "Found Qt6: ${Qt6_VERSION}")
message(STATUS "Found LibArchive: ${LibArchive_VERSION}")

# Add subdirectories
add_subdirectory(src/logger)
add_subdirectory(src/gdb)
add_subdirectory(src/storage)
add_subdirectory(src/smc)
add_subdirectory(src/binder)
add_subdirectory(src/input)
add_subdirectory(src/milestones)
add_subdirectory(src/runtime)
add_subdirectory(src/gles_remoting)
add_subdirectory(core)







add_subdirectory(behavior_exploration_tool)
add_subdirectory(models)
add_subdirectory(image_converter)
add_subdirectory(image_parser)
add_subdirectory(boot_manager)
add_subdirectory(boot_assets)
add_subdirectory(boot_events)
add_subdirectory(boot_session)
add_subdirectory(kernel_runtime)
add_subdirectory(qemu_backend)
add_subdirectory(boot_pipeline)
add_subdirectory(virtual_machine)
add_subdirectory(rom_manager)
add_subdirectory(firmware)
add_subdirectory(kernel_analysis)
add_subdirectory(launcher)
add_subdirectory(tests)

# Interactive Emulator Main Executable
add_executable(emulator src/main.cpp)
target_link_libraries(emulator PRIVATE
    emulator_runtime
    emulator_milestones
    emulator_input
    emulator_binder
    emulator_smc
    emulator_storage
    emulator_gdb
    emulator_logger
    nlohmann_json::nlohmann_json
)
if(WIN32)
    target_link_libraries(emulator PRIVATE gdi32 user32 ws2_32)
endif()



