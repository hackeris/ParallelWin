#!/usr/bin/env bash
if [[ -z ${DEVECO_SDK_HOME:-} ]]; then
    if [[ -z ${HARMONY_HOME:-} ]]; then
        wrapper=$(command -v hvigorw || true)
        if [[ -z "$wrapper" ]]; then
            echo '请设置 HARMONY_HOME 或 DEVECO_SDK_HOME。' >&2
            return 2
        fi
        HARMONY_HOME=$(cd "$(dirname "$wrapper")/.." && pwd -P)
    fi
    export DEVECO_SDK_HOME="$HARMONY_HOME/sdk"
fi
if [[ -n ${HARMONY_HOME:-} ]]; then
    export PATH="$HARMONY_HOME/bin:$PATH"
fi
export HONDOWS_NDK="$DEVECO_SDK_HOME/default/openharmony/native"
if [[ ! -f "$HONDOWS_NDK/build/cmake/ohos.toolchain.cmake" ]]; then
    echo "找不到 HarmonyOS Native SDK：$HONDOWS_NDK" >&2
    return 2
fi
