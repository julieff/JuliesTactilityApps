include("$ENV{TACTILITY_SDK_PATH}/TactilitySDK.cmake")

file(GLOB_RECURSE SOURCE_FILES Source/*.cpp)
tactility_component_register(
    SRCS ${SOURCE_FILES}
    INCLUDE_DIRS ../../a7682e-module/include
    REQUIRES lvgl-module lvgl-window-manager-module
)
