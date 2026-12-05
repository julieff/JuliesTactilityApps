include("$ENV{TACTILITY_SDK_PATH}/TactilitySDK.cmake")

file(GLOB_RECURSE SOURCE_FILES Source/*.cpp)
if (NOT ESP_PLATFORM)
    set(TRANSIT_INCLUDE_DIRS "${TACTILITY_SDK_PATH}/Modules/json-stream-module/include")
endif()
tactility_component_register(
    SRCS ${SOURCE_FILES}
    INCLUDE_DIRS ${TRANSIT_INCLUDE_DIRS}
    REQUIRES http-module json-stream-module esp_http_client esp_timer mbedtls
)
