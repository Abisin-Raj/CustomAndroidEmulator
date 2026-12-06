add_library(gles_remoting STATIC
    angle_host_server.cpp
)

target_include_directories(gles_remoting PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if(WIN32)
    target_link_libraries(gles_remoting PUBLIC EGL GLESv2 ws2_32)
endif()
