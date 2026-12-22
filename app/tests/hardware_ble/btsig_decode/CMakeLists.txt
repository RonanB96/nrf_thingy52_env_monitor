cmake_minimum_required(VERSION 3.20)
project(thingy_btsig_host_decode LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT BTSIG_ROOT)
    get_filename_component(BTSIG_ROOT
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../../modules/lib/bluetooth-sig-python/btsig"
        ABSOLUTE)
endif()

add_subdirectory("${BTSIG_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/btsig")

add_executable(btsig_decode_live decode_live.c)
target_link_libraries(btsig_decode_live PRIVATE btsig::btsig)
if(NOT WIN32)
    target_link_libraries(btsig_decode_live PRIVATE m)
endif()
