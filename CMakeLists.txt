cmake_minimum_required(VERSION 3.16)
project(ubcm_assembler LANGUAGES CXX)

add_executable(ubcm-as src/main.cpp)
target_compile_features(ubcm-as PRIVATE cxx_std_17)

if(MSVC)
    target_compile_options(ubcm-as PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(ubcm-as PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
find_package(Python3 COMPONENTS Interpreter)

set(UBCM_VM_DIR "" CACHE PATH "Path to the ubcm2.0 virtual machine repository")
if(NOT UBCM_VM_DIR AND DEFINED ENV{UBCM_VM_DIR})
    set(UBCM_VM_DIR "$ENV{UBCM_VM_DIR}")
endif()

if(Python3_Interpreter_FOUND AND UBCM_VM_DIR)
    enable_language(C)

    set(UBCM_VM_SOURCES
        ${UBCM_VM_DIR}/src/vm.c
        ${UBCM_VM_DIR}/src/bitstream.c
        ${UBCM_VM_DIR}/src/encoding.c
        ${UBCM_VM_DIR}/src/registers.c
        ${UBCM_VM_DIR}/src/references.c
        ${UBCM_VM_DIR}/src/resolving_network.c
    )
    set(UBCM_VM_RUNNER_SOURCE ${UBCM_VM_DIR}/tests/test_integration.c)
    set(UBCM_VM_GENERATOR ${UBCM_VM_DIR}/tests/generate_integration.py)

    if(NOT EXISTS ${UBCM_VM_RUNNER_SOURCE} OR NOT EXISTS ${UBCM_VM_GENERATOR})
        message(FATAL_ERROR
            "UBCM_VM_DIR does not point to ubcm2.0: ${UBCM_VM_DIR}")
    endif()

    add_executable(ubcm-vm-test-runner
        ${UBCM_VM_RUNNER_SOURCE}
        ${UBCM_VM_SOURCES}
    )
    target_include_directories(ubcm-vm-test-runner PRIVATE ${UBCM_VM_DIR}/src)
    set_target_properties(ubcm-vm-test-runner PROPERTIES C_STANDARD 11)

    if(MSVC)
        target_compile_options(ubcm-vm-test-runner PRIVATE /W4)
    else()
        target_compile_options(ubcm-vm-test-runner PRIVATE
            -Wall -Wextra -Wpedantic)
    endif()

    add_test(
        NAME assembler_tests
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_assembler.py
                $<TARGET_FILE:ubcm-as>
                --vm-repo ${UBCM_VM_DIR}
                --vm-runner $<TARGET_FILE:ubcm-vm-test-runner>
    )
elseif(Python3_Interpreter_FOUND)
    message(STATUS
        "UBCM_VM_DIR is not set; VM integration tests will not be configured")
endif()
