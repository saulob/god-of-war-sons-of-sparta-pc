#!/usr/bin/env bash
# Linux side of tools/test_vulkan_compat_gpu.ps1: the same harness and shaders built against the Linux product build's
# sirit. Missing glslang, sirit, fmt, a Vulkan loader or a device is reported as skipped, never as passed.
# Usage: tests/vulkan_compat_gpu_tests.sh <repository root> <product build directory> <scratch directory>
set -uo pipefail
root=$1 build=$2 work=$3
glslang=$(command -v glslangValidator || command -v glslang || true)
sirit="$build/gpu/third_party/sirit/src/libsirit.a"
if [[ -z $glslang ]]; then echo "  [skip] glslang is not installed: the GPU shader harness did not run"; exit 0; fi
if [[ ! -f $sirit ]]; then echo "  [skip] $sirit is missing (build the product once): the GPU shader harness did not run"; exit 0; fi
if ! pkg-config --exists fmt; then echo "  [skip] fmt is not installed: the GPU shader harness did not run"; exit 0; fi
mkdir -p "$work/shaders" || exit 1
compile_shader() {
    local source=$1 name=$2
    "$glslang" --target-env vulkan1.1 -o "$work/shaders/$name.h" --vn "${name^^}" "$source" >/dev/null || return 1
    sed -i 's/#pragma once/#pragma once\n#include <cstdint>/' "$work/shaders/$name.h"
}
for shader in compat_fill.vert compat_fill.frag compat_patch.vert compat_patch.frag compat_store.comp \
              compat_quad.vert compat_quad.frag compat_quad_clip.vert compat_quad_clip.frag \
              compat_vertex_overlay.vert compat_vertex_sprite.vert; do
    compile_shader "$root/tests/shaders/$shader" "${shader//./_}" || { echo "could not compile $shader"; exit 1; }
done
compile_shader "$root/gpu/shadps4/video_core/host_shaders/fault_buffer_process.comp" fault_buffer_process_comp ||
    { echo "could not compile fault_buffer_process.comp"; exit 1; }
# The product is linked without PIE, and its sirit is compiled that way.
flags=(-std=gnu++23 -O1 -fno-pie -Wall -Wextra -Wno-missing-field-initializers -I"$work/shaders" -I"$root/gpu/shim"
       -I"$root/gpu/shadps4" -I"$root/gpu/third_party/half/include" -I"$root/gpu/third_party/magic_enum/include"
       -I"$root/gpu/third_party/magic_enum/include/magic_enum" -I"$root/gpu/third_party/sirit/include"
       -I"$root/gpu/third_party/sirit/externals/SPIRV-Headers/include")
headers=$(printf '#include <spirv/unified1/spirv.hpp11>\n' | "${CXX:-clang++}" "${flags[@]}" -x c++ -M - ) || { echo "the pinned SPIR-V headers do not compile"; exit 1; }
[[ $headers == *"$root/gpu/third_party/sirit/externals/SPIRV-Headers/include/spirv/unified1/spirv.hpp11"* ]] ||
    { echo "spirv.hpp11 does not come from the pinned SPIRV-Headers: $headers"; exit 1; }
objects=()
for source in tests/vulkan_compat_gpu_tests.cpp gpu/shadps4/video_core/renderer_vulkan/vk_compat_device.cpp \
              gpu/shim/common/logging/log.cpp gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_quad_rect.cpp \
              gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv_bda.cpp; do
    extra=()
    [[ $source == *emit_spirv_quad_rect.cpp ]] && extra=(-Wno-sign-compare -Wno-unused-variable)
    object="$work/$(basename "${source%.cpp}").o"
    # shellcheck disable=SC2046
    "${CXX:-clang++}" "${flags[@]}" "${extra[@]}" $(pkg-config --cflags fmt) -c "$root/$source" -o "$object" ||
        { echo "could not compile $source"; exit 1; }
    objects+=("$object")
done
# shellcheck disable=SC2046
"${CXX:-clang++}" -no-pie "${objects[@]}" "$sirit" $(pkg-config --libs fmt) -ldl -pthread -o "$work/vulkan_compat_gpu_tests" ||
    { echo "could not link the GPU shader harness"; exit 1; }
# The distribution's Lavapipe can be older than Vulkan 1.2: a newer one installed for tests is preferred.
icd=${SOS_TEST_VULKAN_ICD:-/opt/stonekeep-test/mesa/share/vulkan/icd.d/lvp_icd.x86_64.json}
if [[ -z ${VK_ICD_FILENAMES:-} && -f $icd ]]; then
    export VK_ICD_FILENAMES=$icd GALLIVM_PERF=no_aos_sampling,nobrilinear,no_rho_approx
fi
timeout 120 "$work/vulkan_compat_gpu_tests" > "$work/out.txt" 2>&1
code=$?
while IFS= read -r line; do
    echo "$line"
    [[ $line == *SKIPPED* ]] && echo "  [skip] ${line#"${line%%[! ]*}"}"
done < "$work/out.txt"
exit $code
