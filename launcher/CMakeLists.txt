qt_add_executable(launcher WIN32
    src/main.cpp
    src/mainwindow.cpp
    src/mainwindow.h
    src/sd_card_image_preparer.cpp
    src/sd_card_image_preparer.h
    src/display_viewport.cpp
    src/display_viewport.h
    src/detached_display_window.cpp
    src/detached_display_window.h
    src/hardware_button_widget.cpp
    src/hardware_button_widget.h
    src/photos_upload_monitor.cpp
    src/photos_upload_monitor.h
    src/storage_health_dialog.cpp
    src/storage_health_dialog.h
    src/integrated_shell_panel.cpp
    src/integrated_shell_panel.h
    src/android_task_manager.cpp
    src/android_task_manager.h
    src/ramdisk_preinit_dialog.cpp
    src/ramdisk_preinit_dialog.h
    src/windows_notification_bridge.cpp
    src/windows_notification_bridge.h
    src/navigation_path_dialog.cpp
    src/navigation_path_dialog.h
    src/studio_theme.cpp
    src/studio_theme.h
    include/hardware_keys.h
)

qt_add_resources(launcher "app_icon"
    PREFIX "/"
    BASE "assets/icons"
    FILES
        assets/icons/app.png
)

if(WIN32)
    target_sources(launcher PRIVATE assets/icons/launcher.rc)
endif()

target_include_directories(launcher PRIVATE
    include
    src
)

target_link_libraries(launcher PRIVATE
    rom_manager
    Qt6::Widgets
    Qt6::OpenGLWidgets
    Qt6::Sql
    Qt6::GuiPrivate
    $<$<PLATFORM_ID:Windows>:d3d11>
    $<$<PLATFORM_ID:Windows>:dxgi>
    core
    models
    image_parser
    boot_manager
    boot_assets
    qemu_backend
    virtual_machine
    boot_events
    boot_session
    kernel_runtime
    boot_pipeline
    behavior_exploration_tool
)

install(TARGETS launcher
    RUNTIME DESTINATION .
)

if(WIN32)
    # The launcher bundles the standard mtools utilities for offline FAT16
    # image preparation. Their UTF-8 manifest lets MinGW tools receive Windows
    # Unicode paths without lossy active-code-page conversion.
    find_program(MTOOLS_MFORMAT_EXECUTABLE mformat.exe
        PATHS "C:/msys64/mingw64/bin" REQUIRED)
    find_program(MTOOLS_MCOPY_EXECUTABLE mcopy.exe
        PATHS "C:/msys64/mingw64/bin" REQUIRED)
    find_program(MTOOLS_MDIR_EXECUTABLE mdir.exe
        PATHS "C:/msys64/mingw64/bin" REQUIRED)
    find_program(MTOOLS_MMD_EXECUTABLE mmd.exe
        PATHS "C:/msys64/mingw64/bin" REQUIRED)
    find_file(MTOOLS_ICONV_DLL libiconv-2.dll
        PATHS "C:/msys64/mingw64/bin" REQUIRED)
    find_file(MTOOLS_COPYING COPYING
        PATHS "C:/msys64/mingw64/share/licenses/mtools" REQUIRED)

    add_executable(native_sd_manifest_patcher src/native_sd_manifest_patcher.cpp)
    set_target_properties(native_sd_manifest_patcher PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/native_sd_build_tools")
    if(MINGW)
        target_link_options(native_sd_manifest_patcher PRIVATE -municode)
    endif()
    add_dependencies(launcher native_sd_manifest_patcher)

    set(NATIVE_SD_TOOLS_DIR "$<TARGET_FILE_DIR:launcher>/native_sd_tools")
    set(NATIVE_SD_RUNTIME_DIR "$<TARGET_FILE_DIR:launcher>/native_sd")
    set(SHARED_FOLDER_RUNTIME_DIR "$<TARGET_FILE_DIR:launcher>/shared_folder")
    set(DISPLAY_POWER_RUNTIME_DIR "$<TARGET_FILE_DIR:launcher>/display_power")
    set(NOTIF_BRIDGE_RUNTIME_DIR "$<TARGET_FILE_DIR:launcher>/notification_bridge")
    add_custom_command(TARGET launcher POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NATIVE_SD_TOOLS_DIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NATIVE_SD_RUNTIME_DIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${SHARED_FOLDER_RUNTIME_DIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${DISPLAY_POWER_RUNTIME_DIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NOTIF_BRIDGE_RUNTIME_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MTOOLS_MFORMAT_EXECUTABLE}" "${NATIVE_SD_TOOLS_DIR}/mformat.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MTOOLS_MCOPY_EXECUTABLE}" "${NATIVE_SD_TOOLS_DIR}/mcopy.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MTOOLS_MDIR_EXECUTABLE}" "${NATIVE_SD_TOOLS_DIR}/mdir.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MTOOLS_MMD_EXECUTABLE}" "${NATIVE_SD_TOOLS_DIR}/mmd.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MTOOLS_ICONV_DLL}" "${NATIVE_SD_TOOLS_DIR}/libiconv-2.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${MTOOLS_COPYING}" "${NATIVE_SD_TOOLS_DIR}/COPYING"
        COMMAND $<TARGET_FILE:native_sd_manifest_patcher>
            "${NATIVE_SD_TOOLS_DIR}/mformat.exe"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/native_sd_tools/mtools-utf8.manifest"
        COMMAND $<TARGET_FILE:native_sd_manifest_patcher>
            "${NATIVE_SD_TOOLS_DIR}/mcopy.exe"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/native_sd_tools/mtools-utf8.manifest"
        COMMAND $<TARGET_FILE:native_sd_manifest_patcher>
            "${NATIVE_SD_TOOLS_DIR}/mdir.exe"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/native_sd_tools/mtools-utf8.manifest"
        COMMAND $<TARGET_FILE:native_sd_manifest_patcher>
            "${NATIVE_SD_TOOLS_DIR}/mmd.exe"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/native_sd_tools/mtools-utf8.manifest"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/native_sd/virt_native_sd_slot2.dtb"
            "${NATIVE_SD_RUNTIME_DIR}/virt_native_sd_slot2.dtb"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/shared_folder/shared_folder_fuse"
            "${SHARED_FOLDER_RUNTIME_DIR}/shared_folder_fuse"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/display_power/display_power.jar"
            "${DISPLAY_POWER_RUNTIME_DIR}/display_power.jar"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/notification_bridge/notif_bridge.jar"
            "${NOTIF_BRIDGE_RUNTIME_DIR}/notif_bridge.jar"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/notification_bridge/notif_bridge.apk"
            "${NOTIF_BRIDGE_RUNTIME_DIR}/notif_bridge.apk"
        VERBATIM)
endif()
