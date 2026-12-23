# SOS-BXG9UT: the production shader recompiler on each GPU family's interpolation route (Steam Deck AMD explicit, NVIDIA
# manual barycentrics, Intel Xe2 native barycentrics, Intel ARL driver-interpolation fallback), every module checked by
# spirv-val; the fallback module must carry no barycentric or AMD explicit-vertex capability, extension, built-in or
# decoration, keep its flat input Flat and its integer fix; a P10/P20 V_INTERP_MOV_F32 the fallback cannot express stops
# with status 23 naming the shader after draining the log. WSL runs these tests and their mutations.
# The packed vertex fixtures also run on native CLANG64 with SPIRV-Tools and Zydis.
# No window, GPU, launcher or game; the repository is only read.
[CmdletBinding()]
param([switch]$BaseOnly, [switch]$Native)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot '_common.ps1')
. (Join-Path $PSScriptRoot '_mutation.ps1')
. (Join-Path $PSScriptRoot '_wsl_deps.ps1')

function Invoke-NativePackedVertexTest {
    $tc = Resolve-Toolchain 'auto'
    $prefix = Split-Path $tc.Bin -Parent
    $validator = Join-Path $tc.Bin 'spirv-val.exe'
    if (-not (Test-Path -LiteralPath $validator) -or
        -not (Test-Path -LiteralPath (Join-Path $prefix 'include/Zydis/Zydis.h'))) {
        Write-Host '  [fail] CLANG64 SPIRV-Tools or Zydis headers are missing (tools\setup.ps1)'
        return 1
    }
    $dir = New-SosTestDirectory 'packed_vertex_spirv'
    $savedPath = $env:PATH
    try {
        $env:PATH = "$($tc.Bin);$savedPath"
        $includes = @('gpu/shim', 'gpu/shadps4', 'src', 'gpu/third_party/sirit/include',
            'gpu/third_party/sirit/src', 'gpu/third_party/sirit/externals/SPIRV-Headers/include',
            'gpu/third_party/magic_enum/include', 'gpu/third_party/half/include',
            'gpu/third_party/gcn/include', 'gpu/third_party/xbyak')
        $sources = @(Get-ChildItem -LiteralPath (Join-Path $root 'gpu/shadps4/shader_recompiler'),
            (Join-Path $root 'gpu/third_party/sirit/src') -Recurse -Filter '*.cpp' -File |
            Select-Object -ExpandProperty FullName)
        $sources += @('gpu/shim/common/assert.cpp', 'gpu/shim/common/device_lost.cpp',
            'gpu/shim/common/gpu_trace.cpp', 'gpu/shim/common/logging/log.cpp',
            'gpu/shadps4/common/error.cpp', 'gpu/shadps4/common/io_file.cpp',
            'gpu/shadps4/common/path_util.cpp',
            'gpu/shadps4/common/decoder.cpp', 'gpu/shadps4/common/signal_context.cpp',
            'gpu/shadps4/video_core/amdgpu/pixel_format.cpp',
            'tests/interpolation_fallback_spirv_tests.cpp') | ForEach-Object { Join-Path $root $_ }

        $flags = @('-std=gnu++23', '-O0', '-DNDEBUG', '-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN',
            '-DBOOST_ASIO_STANDALONE', '-Wno-missing-field-initializers', '-include',
            ('"' + (Join-Path $root 'gpu/shim/dcp_win_compat.h').Replace('\', '/') + '"'))
        $flags += $includes | ForEach-Object { '-I"' + (Join-Path $root $_).Replace('\', '/') + '"' }
        $rules = @("flags = $($flags -join ' ')", 'rule compile',
            '  command = clang++ $flags -c $in -o $out', '  description = Compiling $in',
            'rule link',
            '  command = clang++ $in -o $out -lfmt -lZydis -lonecore -lntdll -lws2_32 -lsynchronization -lwinmm',
            '  description = Linking $out')
        $objects = for ($i = 0; $i -lt $sources.Count; ++$i) {
            $name = "shader_$i.o"
            $source = $sources[$i].Replace('\', '/').Replace('$', '$$').Replace(':', '$:').Replace(' ', '$ ')
            $rules += "build ${name}: compile $source"
            $name
        }
        $rules += "build packed_vertex_spirv_tests.exe: link $($objects -join ' ')"
        $rules += 'default packed_vertex_spirv_tests.exe'
        [IO.File]::WriteAllLines((Join-Path $dir 'build.ninja'), $rules)
        $build = Invoke-TimedProgram (Join-Path $tc.Bin 'ninja.exe') 300 "-C `"$dir`" -j 4"
        if ($build.Code -ne 0) {
            $build.Text -split "\r?\n" | Where-Object { $_ -notmatch '^\[\d+/\d+\] Compiling ' } |
                ForEach-Object { Write-Host $_ }
            throw "packed vertex test build failed ($($build.Code))"
        }
        $run = Invoke-TimedProgram (Join-Path $dir 'packed_vertex_spirv_tests.exe') 60 "`"$dir`""
        Write-Host $run.Text.TrimEnd()
        if ($run.Code -ne 0) { return $run.Code }
        foreach ($name in 'packed_fallback', 'ordinary_float', 'packed_remapped', 'packed_native') {
            $module = Join-Path $dir "$name.spv"
            $valid = Invoke-TimedProgram $validator 60 "--target-env vulkan1.3 `"$module`""
            if ($valid.Code -ne 0) { throw $valid.Text }
            Write-Host "  [ok]  $name passes spirv-val"
        }
        return 0
    } finally {
        $env:PATH = $savedPath
        Remove-SosTestDirectory $dir
    }
}

if ($Native) { exit (Invoke-NativePackedVertexTest) }

$failures = 0
if (-not $BaseOnly -and (Invoke-NativePackedVertexTest) -ne 0) { $failures++ }

$missing = @(Get-MissingLinuxNeeds 'interpolation-spirv')
if ($missing.Count) {
    Write-Host "  [fail] the Linux interpolation fixtures were not run, UbuntuBuild lacks: $($missing -join ', ')"
    exit 1
}

function ConvertTo-WslPath([string]$Path) {
    return ((& wsl.exe -d UbuntuBuild -e wslpath -a ($Path.Replace('\', '/'))) | Select-Object -First 1).Trim()
}

function Quote-Sh([string]$Value) {
    return "'" + $Value.Replace("'", "'\''") + "'"
}

function Invoke-SpirvTest([string]$Overlay, [string]$Label) {
    $overlayWsl = if ($Overlay) { ConvertTo-WslPath $Overlay } else { '' }
    $out = Quote-Sh "$scratch/$Label"
    $script = "SOS_OBJECT_DIR=$(Quote-Sh "$scratch/obj") SOS_OVERLAY=$(Quote-Sh $overlayWsl) " +
        "sh $(Quote-Sh "$scratch/build.sh") $(Quote-Sh $repo) $out || exit 97; " +
        "cd $out && ./interpolation_fallback_spirv_tests"
    # Windows PowerShell 5.1 turns native stderr into terminating errors under Stop.
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $output = & wsl.exe -d UbuntuBuild -e sh -c $script 2>&1 | ForEach-Object { "$_" } }
    finally { $ErrorActionPreference = $previous }
    return [pscustomobject]@{ Code = $LASTEXITCODE; Lines = @($output) }
}

$temp = New-SosTestDirectory 'interp_spirv'
try {
    $repo = ConvertTo-WslPath $root
    $scratch = ConvertTo-WslPath $temp
    $scriptText = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'interpolation_spirv_build.sh'))
    # At most 4 compilers at once.
    [IO.File]::WriteAllText((Join-Path $temp 'build.sh'), $scriptText.Replace("`r`n", "`n").Replace(' -P 8 ', ' -P 4 '))
    $run = Invoke-SpirvTest '' 'base'
    $run.Lines | Where-Object { $_ -notmatch '^GPU \[' } | ForEach-Object { Write-Host "  $_" }
    if ($run.Code -eq 97) { throw 'the interpolation SPIR-V test did not build under WSL' }
    if ($run.Code -ne 0) { $failures++ }
    if ($BaseOnly) { exit $failures }

    $interp ='gpu/shadps4/shader_recompiler/frontend/translate/vector_interpolation.cpp'
    $emit = 'gpu/shadps4/shader_recompiler/backend/spirv/emit_spirv.cpp'
    $context = 'gpu/shadps4/shader_recompiler/backend/spirv/spirv_emit_context.cpp'
    $integer = 'gpu/shadps4/shader_recompiler/ir/passes/interpolated_integer_pass.cpp'
    $assert = 'gpu/shim/common/assert.cpp'
    $mutations = @(
        @{ Name = 'the fallback reads a flat P0 as a per-vertex attribute'; File = $interp; Old = "        interp.primary = Qualifier::Flat;`n        SetDst(inst.dst[0], ir.GetAttribute(attrib, inst.control.vintrp.chan));"; New = "        interp.primary = Qualifier::PerVertex;`n        SetDst(inst.dst[0], ir.GetAttribute(attrib, inst.control.vintrp.chan));" },
        @{ Name = 'the barycentric capability is declared without the extension'; File = $emit; Old = "        } else if (profile.supports_fragment_shader_barycentric) {`n            ctx.AddExtension(`"SPV_KHR_fragment_shader_barycentric`");"; New = "        } else {`n            ctx.AddExtension(`"SPV_KHR_fragment_shader_barycentric`");" },
        @{ Name = 'a flat input loses its Flat decoration'; File = $context; Old = 'Decorate(attr_id, primary == Qualifier::Flat ? spv::Decoration::Flat'; New = 'Decorate(attr_id, primary == Qualifier::Flat ? spv::Decoration::NoPerspective' },
        @{ Name = 'the interpolated-integer fix is not applied'; File = $integer; Old = 'inst.SetArg(0, ir.FPMul(value, ir.Imm32(InterpolatedIntegerScale)));'; New = 'inst.SetArg(0, value);' },
        @{ Name = 'the fallback stop does not name the shader'; File = $interp; Old = '"V_INTERP_MOV_F32 P{} of smooth attribute {} in shader {:#018x} needs per-vertex attributes "'; New = '"V_INTERP_MOV_F32 P{} of smooth attribute {} needs per-vertex attributes ({:#x}) "' },
        @{ Name = 'a GPU assertion ends without draining the log'; File = $assert; Old = "    if (auto* flush = Common::DeviceLost::Global().ExitFlush()) {`n        flush();`n    }`n"; New = '' }
    )
    $detected = 0
    $index = 0
    foreach ($mutation in $mutations) {
        $overlay = Join-Path $temp ('mut' + $index)
        Copy-ToWorkspace $overlay (Join-Path $root $mutation.File) $mutation.File | Out-Null
        Edit-WorkspaceText (Join-Path $overlay $mutation.File) $mutation.Old $mutation.New
        $mutated = Invoke-SpirvTest $overlay ('mut' + $index)
        if ($mutated.Code -eq 97) { Write-Host "  [fail] mutation did not build: $($mutation.Name)"; $failures++ }
        elseif (Test-CrashOnly $mutated.Code ($mutated.Lines -join "`n")) { Write-Host "  [fail] mutation crashed (exit $($mutated.Code)): $($mutation.Name)"; $failures++ }
        elseif ($mutated.Code -ne 0) { Write-Host "  mutation detected: $($mutation.Name)"; $detected++ }
        else { Write-Host "  [fail] mutation was not detected: $($mutation.Name)"; $failures++ }
        $index++
    }
    Write-Host "interpolation_spirv mutations: $detected of $($mutations.Count) detected"
} finally {
    Remove-SosTestDirectory $temp -AllowSubdirectories
}
exit $failures
