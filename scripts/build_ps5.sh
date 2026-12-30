#!/usr/bin/env bash
# Build the Hercules Recompiled PS5 title (PPSA99222) from this repository.
#
# Nothing is downloaded automatically.  Supply the external authorized toolchain
# and PS5 homebrew SDKs through the environment variables documented in
# BUILDING.md; the repository source and shaders are used by default.
#
# Usage:
#   scripts/build_ps5.sh [--check-only] [--jobs N] [extra build_ps5.py args...]
# Environment:
#   HERC_VULKAN=1 (default; final v3.0.0 rofix4 build) or 0 for the OpenGL build
#   HERC_EXTERNAL=<dir>   base dir for external/ toolchains (default ./external)
#   PS5APP, PS5_OPENGL_PREFIX, PS5_OPENGL_GROUP, PS5_ZLIB_PREFIX, PS5_CLANG,
#   PS5_PAYLOAD_SDK, PS5_PLATFORM_LIB, PS5_VULKAN, VULKAN_HEADERS, HERC_BUILD
#   JOBS=8, GLSLC=glslc, REGEN_VKGEN=1
set -euo pipefail

CHECK_ONLY=0
if [[ "${1:-}" == "--check-only" ]]; then
  CHECK_ONLY=1
  shift
fi

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VULKAN="${HERC_VULKAN:-1}"
EXT="${HERC_EXTERNAL:-$ROOT/external}"

PS5APP="${PS5APP:-$EXT/ps5-homebrew-ui}"
export PS5APP
export HERC_SRC="${HERC_SRC:-$ROOT/herc-src/port}"
export PS5_OPENGL_PREFIX="${PS5_OPENGL_PREFIX:-$EXT/ps5-opengl-sdk-1.0.0/sdk}"
export PS5_OPENGL_GROUP="${PS5_OPENGL_GROUP:-$PS5APP/.deps/ps5-opengl/libps5opengl-group.a}"
export PS5_ZLIB_PREFIX="${PS5_ZLIB_PREFIX:-$PS5APP/.deps/native/zlib/root/usr}"
export PS5_CLANG="${PS5_CLANG:-$EXT/llvm/bin/clang}"
export PS5_VULKAN="${PS5_VULKAN:-$EXT/PS5_Vulkan}"
export VULKAN_HEADERS="${VULKAN_HEADERS:-$EXT/vulkanheaders/include}"
if [[ "$VULKAN" == "1" ]]; then
  export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-$EXT/ps5-payload-sdk}"
  export HERC_BUILD="${HERC_BUILD:-$ROOT/build/herc_build_vk}"
else
  export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-$PS5APP/.deps/native/ps5-payload-sdk}"
  export HERC_BUILD="${HERC_BUILD:-$ROOT/build/herc_build}"
fi
export HERC_VULKAN="$VULKAN"

missing=()
need_file() { [[ -f "$1" ]] || missing+=("$2: $1"); }
need_file "$PS5APP/tooling/prospero-clang18" "PS5APP (ps5-homebrew-ui/ps5title)"
need_file "$PS5APP/build/host/ps5-native-tool" "PS5APP (run 'make -C \"\$PS5APP\" app' first)"
need_file "$PS5APP/build/obj/app_crt.o" "PS5APP"
need_file "$PS5APP/build/obj/app_cpp_runtime.o" "PS5APP"
need_file "$PS5APP/sce_sys/param.json" "PS5APP"
need_file "$PS5APP/runtime/libc.prx" "PS5APP"
need_file "$PS5APP/tooling/native/ps5-pie.ld" "PS5APP"
need_file "$PS5APP/tooling/native/app-symbols.map" "PS5APP"
need_file "$PS5_OPENGL_PREFIX/include/ps5_opengl_display.h" "PS5_OPENGL_PREFIX (ps5-opengl-sdk 1.0.0)"
need_file "$PS5_CLANG" "PS5_CLANG (LLVM 18 clang)"
if [[ "$VULKAN" == "1" ]]; then
  need_file "$PS5_PAYLOAD_SDK/bin/prospero-lld" "PS5_PAYLOAD_SDK"
  need_file "$PS5_PAYLOAD_SDK/bin/llvm-nm" "PS5_PAYLOAD_SDK"
  need_file "${PS5_PLATFORM_LIB:-$PS5_PAYLOAD_SDK/target/lib/libps5platform.a}" "PS5_PLATFORM_LIB / PS5_PAYLOAD_SDK"
  need_file "$PS5_VULKAN/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a" "PS5_VULKAN (PS5_Vulkan RADV release)"
  need_file "$PS5_VULKAN/tooling/native/app_crt.cpp" "PS5_VULKAN tooling"
  need_file "$PS5_VULKAN/vendor/ps5/sdk/stubs/agc_canary_link_stub.c" "PS5_VULKAN tooling"
  need_file "$VULKAN_HEADERS/vulkan/vulkan.h" "VULKAN_HEADERS (v1.4.345 headers)"
else
  need_file "$PS5_PAYLOAD_SDK/bin/prospero-lld" "PS5_PAYLOAD_SDK"
  need_file "$PS5_PAYLOAD_SDK/target/lib/libps5platform.a" "PS5_PAYLOAD_SDK"
  need_file "$PS5_OPENGL_GROUP" "PS5_OPENGL_GROUP (libps5opengl-group.a)"
  need_file "$PS5_ZLIB_PREFIX/lib/libz.a" "PS5_ZLIB_PREFIX"
fi
if (( ${#missing[@]} )); then
  echo "Missing external toolchain inputs (nothing is auto-fetched):" >&2
  printf '  - %s\n' "${missing[@]}" >&2
  echo "See BUILDING.md for the expected toolchain layout and environment variables." >&2
  exit 2
fi

if [[ "$CHECK_ONLY" == "1" ]]; then
  echo "build prerequisites OK (check-only; no compilation performed)"
  exit 0
fi

# Vulkan shaders: use the verified pre-generated header from this repository
# unless REGEN_VKGEN=1 (or the header is absent) and glslc is available.
if [[ "$VULKAN" == "1" ]]; then
  mkdir -p "$HERC_BUILD/vkgen"
  VKGEN="$HERC_BUILD/vkgen/vk_shaders_spv.h"
  if [[ ! -f "$VKGEN" || "${REGEN_VKGEN:-0}" == "1" ]]; then
    if command -v "${GLSLC:-glslc}" >/dev/null 2>&1; then
      python3 "$HERC_SRC/psxrecomp/tools/embed_spirv.py" --glslc "${GLSLC:-glslc}" --out "$VKGEN" \
        "$HERC_SRC"/psxrecomp/runtime/shaders/*.vert \
        "$HERC_SRC"/psxrecomp/runtime/shaders/*.frag \
        "$HERC_SRC"/psxrecomp/runtime/shaders/*.comp
    elif [[ -f "$ROOT/ps5port/vkgen/vk_shaders_spv.h" ]]; then
      cp "$ROOT/ps5port/vkgen/vk_shaders_spv.h" "$VKGEN"
    else
      echo "glslc not found and no pre-generated shader header available" >&2
      exit 2
    fi
  fi
fi

JOBS="${JOBS:-8}"
exec python3 "$ROOT/ps5port/build_ps5.py" --jobs "$JOBS" "$@"
