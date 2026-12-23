cmake_minimum_required(VERSION 3.14)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if(DEFINED ENV{VITASDK})
        set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
    else()
        message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
    endif()
endif()

project(SceLibcBridge)
include("${VITASDK}/share/vita.cmake" REQUIRED)

find_program(VITAGL_MAKE_EXECUTABLE NAMES make gmake mingw32-make REQUIRED)
find_program(VITA_LIBS_GEN_EXECUTABLE NAMES vita-libs-gen REQUIRED)

add_custom_target(SceLibcBridge ALL
        COMMAND ${VITA_LIBS_GEN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/nids.yml ${CMAKE_CURRENT_BINARY_DIR}/stubs
        COMMAND ${VITAGL_MAKE_EXECUTABLE} -C ${CMAKE_CURRENT_BINARY_DIR}/stubs
        BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/stubs/libSceLibcBridge_stub.a
        COMMENT "Building stubs for SceLibcBridge"
)

install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/stubs/
        DESTINATION lib
        FILES_MATCHING PATTERN "*.a"
)
