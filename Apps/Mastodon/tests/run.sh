#!/bin/sh
# Builds and runs the host tests. They need the json-stream library of the Linux SDK:
# TACTILITY_SDK_PATH is the SDK root (with sdk/<version>/), ~/.tactility by default.
set -e
cd "$(dirname "$0")/.."
version=${TACTILITY_SDK_VERSION:-0.9.0-dev}
sdk="${TACTILITY_SDK_PATH:-$HOME/.tactility}/sdk/$version/platform-linux-$(uname -m)/TactilitySDK"
json="$sdk/Modules/json-stream-module"
http="$sdk/Modules/http-module/include"
kernel="$sdk/Libraries/TactilityKernel/include"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
flags="-std=c++17 -Wall -Wextra -Werror -g -fsanitize=address,undefined"

c++ $flags tests/PkceTests.cpp main/Source/Pkce.cpp -o "$out/pkce"
c++ $flags tests/TextTests.cpp main/Source/Text.cpp -o "$out/text"
c++ $flags -I "$json/include" tests/StatusTests.cpp main/Source/Status.cpp main/Source/Text.cpp \
    "$json/binary/libjson-stream-module.a" -o "$out/status"
c++ $flags -I "$json/include" -I "$http" -I "$kernel" tests/ApiTests.cpp main/Source/Api.cpp \
    main/Source/Status.cpp main/Source/Text.cpp "$json/binary/libjson-stream-module.a" -o "$out/api"
for test in pkce text status api; do
    "$out/$test"
    echo "$test: passed"
done
