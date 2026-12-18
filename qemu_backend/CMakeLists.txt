add_library(qemu_backend STATIC
    include/qemu_backend/qemu_detector.h
    include/qemu_backend/qemu_arguments.h
    include/qemu_backend/qemu_launcher.h
    include/qemu_backend/gdb_rsp_client.h
    include/qemu_backend/cpu_wake_backend.h
    include/qemu_backend/qemu_cpu_wake_backend.h
    include/qemu_backend/smc_interceptor.h
    include/qemu_backend/vnc_frame_receiver.h
    include/qemu_backend/shared_display_receiver.h
    include/qemu_backend/tap_dhcp_server.h
    src/qemu_detector.cpp
    src/qemu_arguments.cpp
    src/qemu_launcher.cpp
    src/gdb_rsp_client.cpp
    src/qemu_cpu_wake_backend.cpp
    src/smc_interceptor.cpp
    src/vnc_frame_receiver.cpp
    src/shared_display_receiver.cpp
    src/tap_dhcp_server.cpp
)

set_target_properties(qemu_backend PROPERTIES
    AUTOMOC ON
    AUTOUIC ON
)

target_include_directories(qemu_backend PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(qemu_backend PUBLIC
    core
    models
    firmware
    kernel_analysis
    behavior_exploration_tool
    Qt6::Core
    Qt6::Network
    $<$<PLATFORM_ID:Windows>:ws2_32>
)
