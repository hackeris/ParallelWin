#!/usr/bin/env bash
if [[ -z ${DEVECO_SDK_HOME:-} && -z ${HARMONY_HOME:-} ]]; then
    wrapper=$(command -v hvigorw || true)
    if [[ -n "$wrapper" ]]; then
        HARMONY_HOME=$(cd "$(dirname "$wrapper")/.." && pwd -P)
    fi
fi
if [[ -n ${HARMONY_HOME:-} ]]; then
    export PATH="$HARMONY_HOME/bin:$PATH"
    export DEVECO_SDK_HOME="${DEVECO_SDK_HOME:-$HARMONY_HOME/sdk}"
fi
if [[ -z ${OHOS_NATIVE_SDK:-} ]]; then
    if [[ -z ${DEVECO_SDK_HOME:-} ]]; then
        echo '请设置 HARMONY_HOME、DEVECO_SDK_HOME 或 OHOS_NATIVE_SDK。' >&2
        return 2
    fi
    OHOS_NATIVE_SDK="$DEVECO_SDK_HOME/default/openharmony/native"
fi
if [[ ! -f "$OHOS_NATIVE_SDK/build/cmake/ohos.toolchain.cmake" ]]; then
    echo "找不到 HarmonyOS Native SDK：$OHOS_NATIVE_SDK" >&2
    return 2
fi
export OHOS_NATIVE_SDK
