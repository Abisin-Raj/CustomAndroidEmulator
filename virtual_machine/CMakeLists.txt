add_library(virtual_machine STATIC
    include/virtual_machine/android_storage_manager.h
    include/virtual_machine/gpt_disk_builder.h
    include/virtual_machine/navigation_path_runner.h
    include/virtual_machine/shared_folder_server.h
    include/virtual_machine/storage_health_checker.h
    include/virtual_machine/vm_profile.h
    include/virtual_machine/vm_configuration_builder.h
    include/virtual_machine/vm_manager.h
    src/vm_profile.cpp
    src/android_storage_manager.cpp
    src/gpt_disk_builder.cpp
    src/navigation_path_runner.cpp
    src/shared_folder_server.cpp
    src/storage_health_checker.cpp
    src/vm_configuration_builder.cpp
    src/vm_manager.cpp
)

set_target_properties(virtual_machine PROPERTIES
    AUTOMOC ON
    AUTOUIC ON
)

target_include_directories(virtual_machine PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(virtual_machine PUBLIC
    core
    models
    boot_assets
    qemu_backend
    boot_events
    boot_session
    kernel_runtime
    boot_pipeline
    behavior_exploration_tool
    emulator_runtime
    gles_remoting
    Qt6::Core
    nlohmann_json::nlohmann_json
)
