# M2 textured quad shaders

The single-mip `texture` shaders use GLSL 450. The `texture_mips` shaders use HLSL.
Both samples ship with precompiled SPIR-V binaries. The
Sandbox build copies the `.spv` files without requiring a shader compiler or Vulkan SDK.

Both entry points are `main`. The vertex shader reads clip-space `vec2` position at
location 0 and `vec2` UV at location 1, passing UV to fragment location 0. The fragment
shader samples the combined image sampler at descriptor set 0, binding 0 and writes to
color attachment location 0. The application must create a compatible descriptor set
layout and pipeline layout. The original `texture` shaders have no push constants.

`texture_mips` uses the same geometry/descriptor interface and adds one 8-byte push-constant
block in both stages: `float scale` at offset 0 and `float lod` at offset 4. The vertex stage
scales the quad. A negative LOD selects `Sample`, which uses UV derivatives to select
the mip level. A nonnegative LOD selects `SampleLevel` with the supplied level. The HLSL
texture and sampler share `[[vk::combinedImageSampler]]` and `[[vk::binding(0, 0)]]` so
the fragment module consumes the pipeline's single combined image sampler.

## Rebuild the mip shaders

Use the [pinned DXC toolchain](../m1/README.md#rebuild-after-editing-hlsl) and the
SPIRV-Cross CLI from the Vulkan SDK. From the configured checkout, run

```powershell
cmake --build --preset windows-vs2026-debug --target OwlTextureMipShaders
```

The target compiles changed HLSL stages into the build directory and checks the staged
pair against the C++ layout. After both stages pass, it copies them to this source
directory and the selected Sandbox configuration's runtime assets. A compilation or
layout error leaves the previous published pair available. Commit the HLSL and its
regenerated SPIR-V together.

## Check the mip shader layout

From a configured VS2026 checkout, run the CPU-only authoring target after changing either
packaged `texture_mips` shader or the C++ pipeline layout.

```powershell
cmake --build --preset windows-vs2026-debug --target OwlTextureMipReflection
```

The target uses the Vulkan SDK's `spirv-cross` CLI and PowerShell. Configure
`OWL_SPIRV_CROSS_EXECUTABLE` to select a custom CLI path. A small host executable reads
the same private C++ declarations used to create the pipeline and record draws.
The checker compares the reflected entry points, texture binding, stage visibility and
the named `scale` and `lod` members with the host layout. A successful check writes
`tools/shaders/Debug/texture_mips.reflection.json` under the preset build directory.
Schema version 1 records descriptors and push constants per stage. A mismatch prints
the conflicting interface and preserves the last successful artifact.

## Regenerate the single-mip GLSL shaders

Use the pinned [glslang 16.5.0 Windows x86-64 release](https://github.com/KhronosGroup/glslang/releases/tag/16.5.0).
Extract `glslang-16.5.0-windows-x86_64-release.zip` into
the ignored `.tools/glslang-16.5.0` directory. The archive SHA-256 is:

```text
06b71298b750268c127f2ee7ae0ef7525e2068120c6c8a3a08b2f58ca6f325ce
```

From the repository root, run:

```powershell
$textureCompiler = '.tools/glslang-16.5.0/bin/glslang.exe'
& $textureCompiler -V --target-env vulkan1.3 --spirv-val -e main -o samples/owl_sandbox/assets/m2/texture.vert.spv samples/owl_sandbox/assets/m2/texture.vert
if ($LASTEXITCODE -ne 0) { throw 'Vertex shader compilation or validation failed' }
& $textureCompiler -V --target-env vulkan1.3 --spirv-val -e main -o samples/owl_sandbox/assets/m2/texture.frag.spv samples/owl_sandbox/assets/m2/texture.frag
if ($LASTEXITCODE -ne 0) { throw 'Fragment shader compilation or validation failed' }
& $textureCompiler -l -q samples/owl_sandbox/assets/m2/texture.vert samples/owl_sandbox/assets/m2/texture.frag
if ($LASTEXITCODE -ne 0) { throw 'Shader stage interface validation failed' }
```

The target is Vulkan 1.3 / SPIR-V 1.6. `--spirv-val` validates each module, and the
link command checks the stage interface. Shader validation alone does not check the
application's descriptor binding or actual rendered pixels.

The single-mip binaries were generated with glslang 16.5.0 and validated with
`spirv-val --target-env vulkan1.3`:

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `texture.vert.spv` | 976 | `9e1b014c3da92b84029cc77f9b9a029c90ac71df63b7c047ff4b475a2f8c0adc` |
| `texture.frag.spv` | 572 | `3674883755c5c16270ebbee573fca01e7253eec5363a6c7ac1c5abf304a2aa30` |
