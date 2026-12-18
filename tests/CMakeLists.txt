add_executable(execute_test_runner
    src/test_main.cpp
)

target_link_libraries(execute_test_runner PRIVATE
    core
    models
    image_parser
    image_converter
    boot_manager
    rom_manager
    boot_assets
    qemu_backend
    virtual_machine
    boot_events
    boot_session
    kernel_runtime
    boot_pipeline
    kernel_analysis
    firmware
    behavior_exploration_tool
    spdlog::spdlog
    Qt6::Core
    Qt6::Network
)

add_executable(test_android_drm_pixel_source
    test_android_drm_pixel_source.cpp
)

target_link_libraries(test_android_drm_pixel_source PRIVATE
    emulator_runtime
)

add_executable(test_qmp_session
    test_qmp_session.cpp
)

target_link_libraries(test_qmp_session PRIVATE
    emulator_runtime
)



add_executable(test_adreno_gpu_renderer test_adreno_gpu_renderer.cpp)
target_link_libraries(test_adreno_gpu_renderer PRIVATE emulator_runtime)
add_test(NAME test_adreno_gpu_renderer COMMAND test_adreno_gpu_renderer)

add_executable(test_gles_remoting test_gles_remoting.cpp)
target_link_libraries(test_gles_remoting PRIVATE gles_remoting)
add_test(NAME test_gles_remoting COMMAND test_gles_remoting)

add_executable(test_qemu_logging_config test_qemu_logging_config.cpp)
target_link_libraries(test_qemu_logging_config PRIVATE core qemu_backend Qt6::Core)
add_test(NAME test_qemu_logging_config COMMAND test_qemu_logging_config)

add_executable(test_vnc_display_pipeline
    test_vnc_display_pipeline.cpp
    ../launcher/src/display_viewport.cpp
)
target_include_directories(test_vnc_display_pipeline PRIVATE
    ../launcher/include
    ../launcher/src
)
target_link_libraries(test_vnc_display_pipeline PRIVATE
    core
    qemu_backend
    virtual_machine
    Qt6::Core
    Qt6::Gui
    Qt6::GuiPrivate
    Qt6::Widgets
    Qt6::OpenGLWidgets
    Qt6::Network
    $<$<PLATFORM_ID:Windows>:d3d11>
    $<$<PLATFORM_ID:Windows>:dxgi>
)
add_test(NAME test_vnc_display_pipeline COMMAND test_vnc_display_pipeline)
set_tests_properties(test_vnc_display_pipeline PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 30
)

add_executable(test_drm_discovery_cancellation
    test_drm_discovery_cancellation.cpp
)
target_link_libraries(test_drm_discovery_cancellation PRIVATE
    emulator_runtime
    Qt6::Core
    Qt6::Network
)
add_test(NAME test_drm_discovery_cancellation
         COMMAND test_drm_discovery_cancellation)
set_tests_properties(test_drm_discovery_cancellation PROPERTIES TIMEOUT 30)

add_executable(test_runtime_storage_config
    test_runtime_storage_config.cpp
)
target_link_libraries(test_runtime_storage_config PRIVATE
    core
    virtual_machine
    Qt6::Core
)
add_test(NAME test_runtime_storage_config COMMAND test_runtime_storage_config)

add_executable(test_tap_dhcp_server
    test_tap_dhcp_server.cpp
)
target_link_libraries(test_tap_dhcp_server PRIVATE
    qemu_backend
    Qt6::Core
    Qt6::Network
)
add_test(NAME test_tap_dhcp_server COMMAND test_tap_dhcp_server)

if(WIN32)
    add_executable(test_sd_card_image_preparer
        test_sd_card_image_preparer.cpp
        ../launcher/src/sd_card_image_preparer.cpp
        ../launcher/src/sd_card_image_preparer.h
    )
    target_include_directories(test_sd_card_image_preparer PRIVATE
        ../launcher/src
    )
    target_link_libraries(test_sd_card_image_preparer PRIVATE
        core
        Qt6::Core
    )
    add_test(NAME test_sd_card_image_preparer
        COMMAND test_sd_card_image_preparer
            "$<TARGET_FILE_DIR:launcher>/native_sd_tools"
    )
    set_tests_properties(test_sd_card_image_preparer PROPERTIES TIMEOUT 1800)
endif()

add_executable(test_photos_upload_monitor
    test_photos_upload_monitor.cpp
    ../launcher/src/photos_upload_monitor.cpp
    ../launcher/src/photos_upload_monitor.h
)
target_include_directories(test_photos_upload_monitor PRIVATE
    ../launcher/src
)
target_link_libraries(test_photos_upload_monitor PRIVATE
    Qt6::Core
)
add_test(NAME test_photos_upload_monitor COMMAND test_photos_upload_monitor)

add_executable(test_shared_folder_server
    test_shared_folder_server.cpp
)
target_link_libraries(test_shared_folder_server PRIVATE
    virtual_machine
    Qt6::Core
    Qt6::Network
)
add_test(NAME test_shared_folder_server COMMAND test_shared_folder_server)

add_executable(test_nextgen_features
    test_nextgen_features.cpp
    ../launcher/src/display_viewport.cpp
    ../launcher/src/detached_display_window.cpp
    ../launcher/src/android_task_manager.cpp
    ../launcher/src/windows_notification_bridge.cpp
    ../launcher/src/studio_theme.cpp
    ../launcher/src/studio_theme.h
)
target_include_directories(test_nextgen_features PRIVATE
    ../launcher/include
    ../launcher/src
)
target_link_libraries(test_nextgen_features PRIVATE
    core
    boot_assets
    image_converter
    qemu_backend
    virtual_machine
    Qt6::Core
    Qt6::Gui
    Qt6::GuiPrivate
    Qt6::Widgets
    Qt6::OpenGLWidgets
    Qt6::Network
    Qt6::Sql
    $<$<PLATFORM_ID:Windows>:d3d11>
    $<$<PLATFORM_ID:Windows>:dxgi>
)
add_test(NAME test_nextgen_features COMMAND test_nextgen_features)
set_tests_properties(test_nextgen_features PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 60
)

add_executable(test_shared_display_receiver
    test_shared_display_receiver.cpp
)
target_link_libraries(test_shared_display_receiver PRIVATE
    core
    qemu_backend
    Qt6::Core
    Qt6::Test
)
add_test(NAME test_shared_display_receiver COMMAND test_shared_display_receiver)
set_tests_properties(test_shared_display_receiver PROPERTIES TIMEOUT 30)
