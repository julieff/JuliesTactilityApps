include("$ENV{TACTILITY_SDK_PATH}/TactilitySDK.cmake")

file(GLOB_RECURSE SOURCE_FILES Source/*.cpp)
if (ESP_PLATFORM AND CONFIG_IDF_TARGET_ARCH_RISCV)
    set(JSON_STREAM_DIR "${CMAKE_CURRENT_LIST_DIR}/third_party/json-stream")
    list(APPEND SOURCE_FILES
        "${JSON_STREAM_DIR}/source/Error.cpp"
        "${JSON_STREAM_DIR}/source/Reader.cpp"
        "${JSON_STREAM_DIR}/source/json_reader.cpp"
    )
    set(TRANSIT_INCLUDE_DIRS "${JSON_STREAM_DIR}/include" "${JSON_STREAM_DIR}/include-cpp")
elseif (NOT ESP_PLATFORM)
    set(TRANSIT_INCLUDE_DIRS "${TACTILITY_SDK_PATH}/Modules/json-stream-module/include")
endif()
tactility_component_register(
    SRCS ${SOURCE_FILES}
    INCLUDE_DIRS ${TRANSIT_INCLUDE_DIRS}
    REQUIRES http-module json-stream-module esp_http_client esp_timer mbedtls
)
