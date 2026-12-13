include("$ENV{TACTILITY_SDK_PATH}/TactilitySDK.cmake")

file(GLOB_RECURSE SOURCE_FILES Source/*.cpp)
tactility_component_register(
    SRCS ${SOURCE_FILES}
    INCLUDE_DIRS ../include
        "${TACTILITY_SDK_PATH}/Modules/platform-esp32/include"
        "${TACTILITY_SDK_PATH}/Modules/notification-module/include"
    REQUIRES esp_driver_uart notification-module
)
