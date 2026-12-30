set(cc_linker_fragments)
if(SOLAR_CC_BUILTIN)
    list(APPEND cc_linker_fragments "${SOLAR_ROOT}/src/cc_memory.lf")
endif()
idf_component_register(SRCS "main.c" INCLUDE_DIRS
    "${SOLAR_ROOT}/include"
    "${TINYCC_ROOT}/compiler/include"
    "${SOLAR_ROOT}/modules/examples/hello-library/main"
    "${TINYCC_ROOT}/.pio/tinycc/native"
    REQUIRES espressif__elf_loader esp_timer LDFRAGMENTS ${cc_linker_fragments})
if(SOLAR_CC_BUILTIN)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(SOLAR_OS_PROJECT_DIR "${SOLAR_ROOT}")
    set(SOLAROS_TINYCC_DIR "${TINYCC_ROOT}")
    include("${SOLAR_ROOT}/cmake/solar_os_cc_builtin.cmake")
    solar_os_link_builtin_cc(${COMPONENT_LIB})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SOLAR_CC_BUILTIN=1)
else()
    target_add_binary_data(${COMPONENT_LIB} "${TINYCC_ROOT}/.pio/tinycc/native/tinycc.library.elf" BINARY RENAME_TO compiler)
    target_add_binary_data(${COMPONENT_LIB} "${TINYCC_ROOT}/.pio/tinycc/native/cc.app.elf" BINARY RENAME_TO client)
endif()
if(SOLAR_CC_DIFFERENTIAL)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SOLAR_CC_DIFFERENTIAL=1)
    target_include_directories(${COMPONENT_LIB} PRIVATE
        "${TINYCC_ROOT}/.pio/tinycc/differential"
        "${SOLAR_ROOT}/src/services")
    target_sources(${COMPONENT_LIB} PRIVATE
        "${TINYCC_ROOT}/compiler/differential/runner.c"
        "${SOLAR_ROOT}/src/services/solar_os_native_elf.c")
endif()
