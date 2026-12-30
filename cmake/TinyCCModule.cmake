# Build both halves against the same bounded compiler and target SDK.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(TINYCC_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT SOLAROS_FIRMWARE_PROJECT_DIR)
    get_filename_component(SOLAROS_FIRMWARE_PROJECT_DIR "${TINYCC_ROOT}/../solar_os" ABSOLUTE)
endif()
if(NOT IDF_TARGET)
    set(IDF_TARGET esp32s3)
endif()
function(solar_os_tinycc_module artifact target)
    add_custom_target(${target} ALL
        COMMAND "${CMAKE_COMMAND}" -E env
            "SOLAROS_FIRMWARE_PROJECT_DIR=${SOLAROS_FIRMWARE_PROJECT_DIR}"
            "${Python3_EXECUTABLE}" "${TINYCC_ROOT}/compiler/native_build.py"
            --target "${IDF_TARGET}" --output "${CMAKE_CURRENT_BINARY_DIR}"
        BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/${artifact}"
        VERBATIM)
endfunction()
