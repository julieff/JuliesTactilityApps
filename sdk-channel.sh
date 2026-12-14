#!/usr/bin/env bash
# Sets TT_SDK_CHANNEL. Must be sourced to affect the calling shell:
#   source sdk-channel.sh beta
case "${1-}" in
  develop|beta|stable)
    export TT_SDK_CHANNEL="$1"
    echo "TT_SDK_CHANNEL=$TT_SDK_CHANNEL"
    ;;
  *)
    echo "Usage: source sdk-channel.sh <develop|beta|stable>" >&2
    return 1 2>/dev/null || exit 1
    ;;
esac
