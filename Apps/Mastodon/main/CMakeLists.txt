include("$ENV{TACTILITY_SDK_PATH}/TactilitySDK.cmake")

file(GLOB_RECURSE SOURCE_FILES Source/*.cpp third_party/webimage/*.cpp)
tactility_component_register(
    SRCS ${SOURCE_FILES}
    # The simulator SDK doesn't add the json-stream-module headers by itself
    INCLUDE_DIRS third_party/webimage "$ENV{TACTILITY_SDK_PATH}/Modules/json-stream-module/include"
    REQUIRES http-module json-stream-module crypt-module lvgl-module lvgl-window-manager-module
)
