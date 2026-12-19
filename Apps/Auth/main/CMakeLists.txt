include("$ENV{TACTILITY_SDK_PATH}/TactilitySDK.cmake")

file(GLOB SOURCE_FILES Source/*.cpp third_party/monocypher/*.c third_party/sha256/*.c third_party/quirc/*.c)
tactility_component_register(
    SRCS ${SOURCE_FILES}
    INCLUDE_DIRS third_party/monocypher third_party/sha256 third_party/quirc
    REQUIRES lvgl-module lvgl-window-manager-module crypt-module http-module
)
