# Building OwlEngine on Windows

## Supported M0 Environment

- 64-bit Windows 10 or Windows 11
- Git
- CMake 3.28 or newer for Visual Studio 2022
- CMake 4.2 or newer for Visual Studio 2026
- Visual Studio 2022 17.14+ with v143, or Visual Studio 2026 18.0+ with v145
- The Desktop development with C++ workload for the selected Visual Studio version
- Network access during the first dependency bootstrap

OwlEngine uses a repository-local pinned vcpkg checkout. A global vcpkg installation and
`VCPKG_ROOT` are not required.

Both Visual Studio versions use the same `vcpkg.json`, registry baseline, and `.tools/vcpkg`
checkout. Their compiled dependencies remain separate under each CMake binary directory:
`build/windows-vs2022/vcpkg_installed` and `build/windows-vs2026/vcpkg_installed`.

## Configure

From the repository root, run only the preset matching the Visual Studio version installed on
the current machine:

```powershell
# Visual Studio 2022
./scripts/configure.ps1 -Preset windows-vs2022

# Visual Studio 2026
./scripts/configure.ps1 -Preset windows-vs2026
```

On first use, the script clones the pinned vcpkg revision into `.tools/vcpkg`, bootstraps the
tool, installs manifest dependencies into the selected build tree, and configures that tree.
Later runs reuse the managed checkout when its pin and executable are current.

## Build

```powershell
# Replace vs2026 with vs2022 on the VS2022 workstation.
cmake --build --preset windows-vs2026-debug
cmake --build --preset windows-vs2026-relwithdebinfo
```

## Test

```powershell
# Replace vs2026 with vs2022 on the VS2022 workstation.
ctest --preset windows-vs2026-debug
ctest --preset windows-vs2026-relwithdebinfo
```

By default, CTest verifies CPU and command-line behavior and skips the local Vulkan integration
tests, so it does not open a GUI window.

Catch2 discovers tests at test time with a separate list per build configuration. This keeps
Debug and RelWithDebInfo executable paths independent when both configurations have been built.
Add `-N -V` to a CTest command to inspect its selected executable paths without running tests.

### Choose Tests for the Change

For each development step, select the smallest set of Debug cases that demonstrates its
acceptance criteria. Reuse an earlier milestone's case when it directly exercises changed
behavior or reproduces a suspected regression. For synchronization, upload and resource
lifetime, choose a representative real-GPU case with validation enabled. At milestone
acceptance, reuse passing evidence for unchanged paths. Expand coverage when a shared change
affects several paths, and add a second configuration when optimization or build settings matter.
Documentation-only changes need a diff/link check. Formatting changes need the relevant format check.
Manual controls and RenderDoc checks belong to new visible behavior or a concrete rendering issue.

Existing Catch2 tags select focused coverage without adding test executables:

```powershell
cmake --build --preset windows-vs2026-debug --target OwlUnitTests
# Example: command-line behavior only.
./build/windows-vs2026/tests/Debug/OwlUnitTests.exe '[command-line]'
# Example: the six representative frame-lifecycle cases, after enabling GPU tests/validation.
./build/windows-vs2026/tests/Debug/OwlUnitTests.exe '[frame-lifecycle]'
```

The latter opens test windows. Direct execution requires checking validation output as described
below. CI's default CTest invocation skips opt-in GPU cases; it does not replace local GPU evidence.

### GPU Upload Overlap Experiment

The opt-in `[upload-overlap]` case renders 32 offscreen batches. Verification reads four
pixels per batch. Run Debug with the Khronos validation layer available to the Vulkan loader.

```powershell
cmake --build --preset windows-vs2026-debug --target OwlUnitTests
$env:VK_LAYER_VALIDATE_SYNC = '1'
$env:OWL_UPLOAD_OVERLAP = 'verify'
./build/windows-vs2026/tests/Debug/OwlUnitTests.exe '[upload-overlap]'
```

For timings, use a fresh PowerShell session and a device with a dedicated transfer family.
Release compares identical pre-recorded workloads. It warms both routes four times and
alternates their order over 15 pairs. The host clock covers submission through the final
graphics fence. Resource creation, recording, pixel readback and presentation are outside
the measured interval.

```powershell
cmake --build build/windows-vs2026 --config Release --target OwlUnitTests
$env:VK_LOADER_LAYERS_DISABLE = '~all~'
$env:OWL_UPLOAD_OVERLAP = 'measure'
./build/windows-vs2026/tests/Release/OwlUnitTests.exe '[upload-overlap]'
```

### Current Coverage After Consolidation

The 2026-11-05 cleanup reduces discovered tests from 165 to 153. Command-line cases use one
sample table for routing and trailing-argument checks (14 cases become 7, retaining all sample
names). Five standalone GPU cases were removed:

| Removed case | Retained coverage |
| --- | --- |
| Instance/Surface-only bootstrap | Device bootstrap creates both parents and verifies their lifetime through device moves and destruction |
| Single-level texture window lifecycle without replacement | Single-level replacement lifecycle now draws the startup texture before requesting replacements |
| Static CPU mip window lifecycle | Static GPU mip WSI lifecycle, CPU mip pixel readback and CPU streaming/replacement WSI lifecycle |
| GPU streamed window lifecycle without replacement | GPU streamed replacement lifecycle, including upload counters and allocation baseline checks |
| CPU streamed window lifecycle without replacement | CPU streamed replacement lifecycle, including upload counters and allocation baseline checks |

Frame-lifecycle combinations are now six instead of ten: Clear, Triangle, static GPU mips,
single-level replacement, streamed GPU replacement and streamed CPU replacement. Each retains
automatic present fences and forced compatibility mode. The static-CPU-mips/full-WSI combination
is intentionally no longer repeated; CPU mip correctness and static geometry remain covered in
their respective tests. GPU/CPU pixel readback, upload stress, retirement and memory checks remain.

After consolidation, the Debug test target built and the affected 14 cases passed with actual
synchronization validation, no skips and no validation errors/warnings. Discovery confirms 153
current tests; the earlier 165/165 dual-configuration result is the pre-cleanup baseline, not a
new full run. Local evidence is under `build/diagnostics/test-pruning-20261105/` (ignored).

## Local Vulkan Integration Tests

On a Vulkan 1.3-capable machine with an interactive desktop, opt in to the bootstrap tests:

```powershell
# Use the preset matching the installed Visual Studio version.
$env:OWL_RUN_VULKAN_BOOTSTRAP_TEST = "1"
ctest --preset windows-vs2026-debug -R "^Vulkan .* locally$" -V
Remove-Item Env:OWL_RUN_VULKAN_BOOTSTRAP_TEST
```

These tests briefly create SDL windows and verify five scopes:

- Instance and Surface lifetime.
- Physical-device selection, Device and graphics/present queues, and move/replacement/destruction.
- Swapchain images/views, move/replacement, preflight rejection without resource loss, window-size
  changes, zero-extent deferral, and restoration without recreating device-level objects.
- Clear rendering: acquire, Dynamic Rendering attachment clear, Synchronization2 submission,
  present, rendered resize, minimized deferral, restoration, and explicit idle/cleanup. Each of
  the automatic presentation-fence and forced compatibility modes presents 300 frames.
- Indexed triangle rendering: the same frame/resize/minimize/restore and move/cleanup checks,
  with 300 presented frames per synchronization mode. Submitted draw counts are checked; this
  alone is not a pixel-output comparison. These tests read checked-in shaders from the source tree.

The resource-only swapchain test explicitly passes a zero extent because SDL can retain a
nonzero pixel size while minimized. The clear renderer also checks actual minimized/hidden
window state and suspends submission. Resize tests verify recreation and continued presentation;
they do not force a driver to return `VK_ERROR_OUT_OF_DATE_KHR`. Result-policy tests cover that
branch, but native failure injection remains pending. Replace `debug` with `relwithdebinfo` to
exercise that build configuration.

The renderer prefers optional `VK_KHR_swapchain_maintenance1`, then its EXT counterpart, when
their instance dependencies and device feature are available. These paths use presentation
fences for resource release. Without them, recreation/shutdown uses a conventional device-idle
fallback with a warning: core Vulkan idle waits do not strictly prove presentation-resource
release. The runtime log reports which path was enabled.

Debug and RelWithDebInfo request validation when `VK_LAYER_KHRONOS_validation` is available.
A missing layer produces a warning without failing the tests; such a pass is runtime evidence,
not evidence of a validation-clean run.

## Validation-Enabled Acceptance

The optional [LunarG Vulkan SDK](https://vulkan.lunarg.com/sdk/home) supplies
`VK_LAYER_KHRONOS_validation`; the project's vcpkg Headers and Loader do not supply it.
Keep CMake using the pinned vcpkg dependencies when adding SDK diagnostics tools.
A normal SDK installation registers its layers. For an extracted/copy-only SDK, point
`VK_LAYER_PATH` at its `Bin` directory in the test shell. Use a non-elevated shell for that
override: the Loader ignores layer-path environment overrides in elevated processes.

Explicitly enable synchronization validation for M1 acceptance:

```powershell
# For a copy-only SDK, first set VK_LAYER_PATH to that SDK's Bin directory.
$env:VK_KHRONOS_VALIDATION_VALIDATE_SYNC = 'true'
$env:VK_KHRONOS_VALIDATION_SYNCVAL_SUBMIT_TIME_VALIDATION = 'true'
$env:OWL_RUN_VULKAN_BOOTSTRAP_TEST = '1'
ctest --preset windows-vs2026-debug -R '^Vulkan .* locally$' -V *> build/validation-debug.log
ctest --preset windows-vs2026-relwithdebinfo -R '^Vulkan .* locally$' -V *> build/validation-relwithdebinfo.log
Remove-Item Env:OWL_RUN_VULKAN_BOOTSTRAP_TEST

# Run the formal sample after the integration tests.
./build/windows-vs2026/bin/Debug/OwlSandbox.exe --sample triangle *> build/validation-triangle.log
$LASTEXITCODE
```

Confirm `Device test validation enabled` and the Khronos layer startup messages in the logs.
Inspect the complete logs for `[VulkanValidation]` errors, including initialization and shutdown;
CTest marks a discovered unit/integration test as failed when it reports
`[error] [VulkanValidation]`, even if all Catch2 assertions pass. Direct `OwlUnitTests` execution
and Sandbox still only log these errors; their exit codes alone do not prove validation success.
Check warnings individually, since third-party implicit layers can also produce loader warnings.
The [official layer settings](https://vulkan.lunarg.com/doc/view/latest/windows/khronos_validation_layer.html)
describe the synchronization options above.

For the long run, leave the sample rendering for at least a few minutes, exercise the window
checks below, then close normally. Require the final `presented` count to reach 10,000;
elapsed time alone is not proof, especially while minimized. Record exit code, frame counts,
GPU/driver, build configuration, layer version/settings, and validation messages. A successful
RenderDoc capture is a separate check. See [M1 acceptance](../learning/m1-vulkan-bootstrap.md).

## Run the Visible Smoke Sample

```powershell
# Use build/windows-vs2022 on the VS2022 workstation.
./build/windows-vs2026/bin/Debug/OwlSandbox.exe --sample smoke
$LASTEXITCODE
```

The sample opens a resizable window. Press Escape or close the window; a successful run returns
exit code zero.

## Run the Visible Vulkan Clear Sample

```powershell
./build/windows-vs2026/bin/Debug/OwlSandbox.exe --sample clear
$LASTEXITCODE
```

This opens a persistent 1280x720 green clear window using the existing Vulkan frame lifecycle.
It requires a Vulkan 1.3-capable GPU and driver, but not a full Vulkan SDK installation. Validation
is requested when its layer is installed; a missing layer is reported and does not prevent running.

Check the following manually:

1. The client area is green, with no stale border after enlarging or maximizing the window.
2. Shrink, minimize, and restore the window; rendering resumes without a hang or crash.
3. Press Escape or close the window. The log reports frame counts and `Shutdown complete.`, and
   the exit code is zero. Exit code 3 indicates a Platform/window failure; 4 indicates a Vulkan failure.

The Sandbox owns event polling and sample pacing, including deferred frames while minimized.
It destroys the renderer before its borrowed Window, then shuts down Platform and logging.
The interactive loop is not a default CTest test; CPU tests cover parsing/help and an intentional
SDL initialization failure without opening a window.

On MSVC, Sandbox delay-loads `vulkan-1.dll`, preserving the non-Vulkan startup path for `--help`,
the default command, and `--sample smoke`. Its build uses vcpkg's PowerShell app-local deployer
because the pinned native deployer skips delay imports. Each configuration copies its matching
Vulkan Loader beside the executable; this does not install a GPU driver or a Validation Layer.

## Run the Indexed Triangle Sample

The triangle uses staging plus a GPU copy into device-local vertex/index geometry. M2B-1 uses
VMA 3.4.0 from the pinned vcpkg manifest for buffer allocation; it needs no extra SDK or DLL.
Startup logs report 66 copied bytes, the VMA allocation slice size (not the memory block size), and
selected staging/destination memory flags; resizing does not upload the geometry again.

For resource acceptance, enable the process-local validation settings above, set
`OWL_RUN_VULKAN_BOOTSTRAP_TEST=1`, and run both full CTest presets. The full run includes VMA
mapping isolation/host intent/moves/allocation release, exact buffer upload/readback, Image/View/Sampler
creation/lifetime, exact image/mip upload and per-level readback, and Clear/Triangle/Texture lifecycle tests.
The older `^Vulkan .* locally$` filter misses
resource cases. Check actual Khronos
layer activation and the full logs. A run reporting an unavailable layer is only runtime evidence.

For image-resource and upload checks, use `ctest --preset windows-vs2026-debug -R '(Image|image|Sampler|sampler|mip|Mip)'`
with the same GPU opt-in and validation environment; replace `debug` with `relwithdebinfo` for the other
configuration. These cases check resource lifetimes, uploaded bytes, both mip generation paths and
each CPU-generated mip's bytes. GPU blit checks read back lower levels. Frame tests also exercise
LOD 0-6 and implicit minification with seven-level textures through resize/minimize/restore.
The two `[sampling]` tests independently draw to a 64x64 UNORM target and read pixels back:
LOD 0 marker/light/dark, LOD 6 analytical average, and implicit sampling matching LOD 4 while
different from LOD 0. RenderDoc inspection complements this; lifecycle tests alone cannot establish it.

```powershell
./build/windows-vs2026/bin/Debug/OwlSandbox.exe --sample triangle
$LASTEXITCODE
```

Expected output is a centered RGB triangle over the green clear color. Check resizing, maximizing,
minimizing/restoring, and Escape/window-close exit as for Clear. The exit log also reports submitted
indexed draws. Missing or invalid Shader assets report the path and return code 4.

Shader paths resolve from the executable directory through Platform, not the current working
directory. Build copies both `.spv` files into `bin/<configuration>/assets/m1/` on every requested
Sandbox build, including asset-only updates and missing outputs. Keep that directory with the
executable when moving the runtime bundle. Smoke and Clear do not read these files.

The ordinary build requires no shader compiler. To edit shaders, see the adjacent
[shader sources and regeneration instructions](../../samples/owl_sandbox/assets/m1/README.md).
The first pipeline's [ownership and memory notes](../learning/m1-triangle.md) explain its deliberate
limits; general shader compilation, reflection, and resource allocation systems remain later work.

## Check Persistent Buffer Mapping

With the same GPU opt-in and process-local validation environment used for resource tests, run:

```powershell
ctest --preset windows-vs2026-debug -R '(Buffer|buffer|Upload arena)' -V
```

Replace `debug` with `relwithdebinfo` after building that configuration. Mapping fixtures exercise
both default transient and opt-in persistent access, partial/boundary operations, moves,
allocation isolation/release and exact GPU copy/readback. Persistent mapping does not change
the Sandbox image. Inspect actual Khronos layer activation
and validation output. Coherent memory cannot establish native non-coherent cache behavior.

## Check Frame-Slot Upload Storage

After building, use the same GPU opt-in and validation environment:

```powershell
ctest --preset windows-vs2026-debug -R '(Upload arena|Frame upload storage)' -V
```

This runs CPU range/state checks and GPU storage tests. The latter submit copies from two
independent arenas before waiting, compare odd/aligned payloads by readback, reject early reuse
and exhaustion, exercise pending-owner/native-parent moves, then replace/reuse completed storage.
Live allocation counts and bytes must return to baseline. Invalid, mismatched-device and repeated
slot initialization must leave existing storage unchanged. Native allocation/flush failures are
not fault-injected. These are short-lived test windows. Replace `debug` with `relwithdebinfo` for
that build. The two mip Sandbox samples now use these arenas for per-frame geometry uploads.

To check the integrated streaming path with the same GPU/validation environment:

```powershell
./build/windows-vs2026/tests/Debug/OwlUnitTests.exe '[frame-upload],[upload-arena][stress],[streaming]'
```

Expect seven cases: two frame-upload policy cases, two streamed replacement lifecycle cases,
one 64-batch dual-slot stress case and two streamed pixel cases.
The stress case verifies distinct aligned/odd payloads by GPU readback, stale completion rejection,
stable source handles/capacity/allocation count and cleanup to the VMA baseline. The pixel cases
cover full/half-size geometry, explicit LOD 0/6 and implicit minification for both GPU-generated and
CPU-generated mips. Validation must report no errors or warnings.

## Inspect Graphics Submission Progress

Each successful renderer graphics submit receives a serial. `submittedSerial` is the latest
accepted submission; `completedSerial` is the latest completion observed through a successful
fence wait. The latter can lag actual GPU execution until the CPU checks completion.

For a focused CPU check, build first and run from the repository root:

```powershell
./build/windows-vs2026/tests/Debug/OwlUnitTests.exe '[submission]'
```

Expect five cases to pass. They check failed submits/waits, fence reuse, monotonic completion,
initial no-submission state and exhaustion without wrapping to zero. No Vulkan window is needed.
With the GPU opt-in and process-local validation environment above, the full CTest presets also
verify progress through Clear/Triangle/Texture/mip frame loops, including minimize/restore,
recreation, moves and both presentation modes. The current local full result is 163/163 for each
VS2026 configuration (M2C-3 Task 3), without skips or validation errors/warnings.

Run any Vulkan Sandbox sample, render some frames, then exit normally. Its exit log includes
`submitted serial` and `completed serial`; after successful WaitIdle they should be equal and
nonzero. This checks graphics submission completion, not display scanout or presentation-resource
release. Startup geometry/texture uploads have their own completion contract and are not counted.

## Run the Textured Quad Sample

```powershell
./build/windows-vs2026/bin/Debug/OwlSandbox.exe --sample texture
$LASTEXITCODE
```

The quad shows a sharp 8x8 checkerboard over the green clear color. Its red tile is at the
top-left, making the UV orientation visible. Resize and minimize/restore the window, then exit
with Escape or the close button. The texture, view, sampler, descriptor and geometry are created
once; an extent-only Swapchain recreation does not re-upload them. The clip-space quad follows
the window aspect ratio, so tiles are rectangular in a non-square window.

The build copies the checked-in texture SPIR-V files to `bin/<configuration>/assets/m2/`.
Running does not require a shader compiler; to edit them, follow the adjacent
[shader regeneration instructions](../../samples/owl_sandbox/assets/m2/README.md).
With the GPU opt-in and validation environment above, both full CTest presets include the texture
frame lifecycle test. A RenderDoc capture should contain one six-index draw with a sampled 64x64
RGBA8 image at set 0, binding 0. Build/test success alone does not prove the final pixels.

## Inspect Mip Sampling

```powershell
./build/windows-vs2026/bin/Debug/OwlSandbox.exe --sample texture-mips
# Force the CPU generation path for comparison.
./build/windows-vs2026/bin/Debug/OwlSandbox.exe --sample texture-mips-cpu
```

These are persistent windows; the ordinary `texture` sample still uses one mip. Startup logs and
the title report the actual GPU-blit or CPU-filtering path. The image contains seven levels,
64x64 down to 1x1, with a full-range view and sampler `maxLod = 6`.

- Top-row digits **0-6** select a fixed LOD while keeping the quad large. LOD 0 matches the
  original checkerboard; LOD 3 is an 8x8 image; LOD 6 is one averaged texel filling the quad.
- **A** selects implicit LOD and starts a 16-second shrink/grow cycle from scale 1 to 1/128.
  Watch the reduced texture converge to its averaged color. **Space** pauses/resumes the zoom.
- **R** requests a new texture, alternating blue/white and orange/white checkerboards with a
  magenta origin marker. The title's `Texture swaps` count advances after publication. Try repeated
  presses at LOD 0/6 and during automatic zoom; an accepted upload is bounded to one at a time.
  If busy, the sample reports it and keeps the current binding; press again after completion.
- Resize/minimize/restore, then exit with Escape or close. No texture re-upload or descriptor
  update occurs when changing the mode. Each submitted frame uploads 76 bytes of CPU-scaled
  vertices/indices through that slot's arena; the shader receives scale 1 and the selected LOD.

On normal exit, `frame upload capacity bytes` should be 131072 (two fixed 64 KiB arenas), and
`frame uploaded bytes` should equal 76 times `Submitted`. Capacity counts logical staging bytes,
not destination storage or VMA reserved memory. Startup uploads and alignment padding do not
count toward uploaded payload bytes. Static Clear/Triangle/Texture paths report zero for both.
Texture replacement uploads have their own completion fence and do not count as frame geometry
bytes or frame submissions. On normal exit, `pending texture retirements` should be 0 and
`texture replacement pending` should be `no`. Try resize/minimize/restore while replacing, then
close immediately after R to exercise the upload and retirement drain.

Replacement publishes a new Image/View/Sampler/Descriptor Set after its upload completes; it
does not edit a pending descriptor. The old binding waits for its last successful graphics-use
serial. Steady-state replacement polls completion without queue/device-idle waits; existing
resize/shutdown waits remain. CPU preparation and native allocation may still have a cost.

For automated replacement, pixel readback and bounded retirement checks, build first and run
with the GPU opt-in and process-local validation setup above:

```powershell
./build/windows-vs2026/tests/Debug/OwlUnitTests.exe '[texture-replacement]'
```

The public renderer request is deliberately sample-local: exactly 64x64 packed RGBA8 UNORM,
using the current mip policy, with input copied before `Accepted`. It is not a general texture API.
Automated tests do not establish manual R-key or new RenderDoc acceptance.

Sampling within each level stays nearest; fractional LOD blends adjacent levels. This makes
individual mip texels visible and avoids adding a spatial linear-filtering requirement.
At 1x1 the asymmetric marker contributes only to the average, so it no longer appears as a tile.

In RenderDoc inspect the six-index draw: set 0/binding 0, seven image/view levels, LOD clamp 0-6,
and push-constant offsets 0/4. For the mip Sandbox samples, inspect the preceding 76-byte buffer
copy and the destination bound as both vertex and index buffer (index offset 64); push scale
stays 1 while uploaded positions change. Capture fixed LOD 0 and 6 plus a small automatic frame and compare
the render targets. Use the same RenderDoc version for capture and MCP replay (currently 1.43).

M2C-2 acceptance on 2026-11-04 includes user-confirmed controls for both samples, Debug captures
of their streamed LOD-0 frames, and normal exits with matching serials and upload counters.
The captures verify copy-before-draw and the shared vertex/index destination; they do not replace
the independent pixel tests. RenderDoc muted validation output in those runs, so synchronization
validation is evidenced by the separate full CTest runs. See the
[verification record](../superpowers/plans/2026-10-09-owlengine-m2c2-frame-upload-storage.md#5-verification-record).

## Image Upload and Readback Tests

The focused upload tests cover exact RGBA8 UNORM/SRGB roundtrips at 1x1, 1x7, 7x1, 7x3 and 17x9,
using checkerboard and asymmetric channel patterns. Repeated readback checks layout restoration.
The same tests check pending ownership, moves, input rejection and live allocations returning to baseline.

From the repository root, build first and enable GPU tests in a non-elevated PowerShell:

```powershell
cmake --build --preset windows-vs2026-debug
# For a copy-only SDK, set VK_LAYER_PATH to its Bin directory as described above.
$env:VK_KHRONOS_VALIDATION_VALIDATE_SYNC = 'true'
$env:VK_KHRONOS_VALIDATION_SYNCVAL_SUBMIT_TIME_VALIDATION = 'true'
$env:OWL_RUN_VULKAN_BOOTSTRAP_TEST = '1'
ctest --preset windows-vs2026-debug -R '^Image upload|^Vulkan image upload' -V
$LASTEXITCODE
Remove-Item Env:OWL_RUN_VULKAN_BOOTSTRAP_TEST
```

Expect 8 passed, no skips, exit code 0 and no Vulkan validation errors. Confirm actual Khronos
layer activation; missing validation is not a validation-clean result. Without GPU opt-in, four CPU
tests pass and four GPU cases intentionally skip. GPU cases briefly create a resource-test window;
they do not display the uploaded texture. Replace `debug` with `relwithdebinfo` after building that
configuration. Full regression uses the same environment and omits `-R`.

## Reconfigure from a Clean Build Directory

Resolve and validate the specific preset directory before deleting it:

```powershell
$preset = 'windows-vs2026' # Use windows-vs2022 on the VS2022 workstation.
if ($preset -notin @('windows-vs2022', 'windows-vs2026')) {
    throw "Unsupported preset: $preset"
}

$repositoryRoot = (Resolve-Path -LiteralPath '.').Path
$expectedBuildDirectory = [System.IO.Path]::GetFullPath(
    (Join-Path $repositoryRoot "build/$preset"))
$buildDirectory = (Resolve-Path -LiteralPath $expectedBuildDirectory).Path

if (-not [string]::Equals(
    $buildDirectory,
    $expectedBuildDirectory,
    [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to remove unexpected path: $buildDirectory"
}

Remove-Item -LiteralPath $buildDirectory -Recurse -Force
./scripts/configure.ps1 -Preset $preset
```

Deleting one build tree also deletes only that toolchain's `vcpkg_installed` tree. It does not
delete the shared `.tools/vcpkg` checkout or the user-level vcpkg binary cache. Delete
`.tools/vcpkg` only when the bootstrap script reports that the managed checkout is dirty or
corrupt.

## Common Failures

- `cmake` not found or too old: install CMake 3.28+ for VS2022 or 4.2+ for VS2026, then reopen
  PowerShell.
- Visual Studio generator not found: install the Visual Studio version named by the preset and
  its Desktop development with C++ workload.
- vcpkg clone or package download fails: verify GitHub and network access, then rerun configure.
- Managed vcpkg checkout is dirty: remove only `.tools/vcpkg`, then rerun configure.
- CTest passes but no window was tested: run the visible smoke command manually.
