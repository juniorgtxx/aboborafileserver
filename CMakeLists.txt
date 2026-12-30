cmake_minimum_required(VERSION 3.25)

project(abobora_server_file C)

add_executable(abobora_server_file
    main.c
    src/ftp/ftp_client.c
    src/ftp/ftp_server.c
    src/http/http_server.c
    src/filesystem/local_fs.c
)

target_include_directories(abobora_server_file PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

set_target_properties(abobora_server_file PROPERTIES
    C_STANDARD 17
    C_EXTENSIONS ON
)

target_compile_options(abobora_server_file PRIVATE
    -Wall
    -Wextra
    -Werror
)

xsdk_add_xex(abobora_server_file)
