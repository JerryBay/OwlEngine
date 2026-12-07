# Triangle shaders

The Sandbox loads the two packaged SPIR-V modules at startup. A normal build copies
them next to the executable. DXC is needed only when editing the HLSL.

## Rebuild after editing HLSL

Use the Windows x64 DXC from Vulkan SDK 1.4.357.0. Its `dxc --version` reports
`1.9.0.5399 (a107ba613)`. CMake looks in `.tools/vulkan-sdk/1.4.357.0/Bin`,
the active Vulkan SDK's `Bin` directory and the usual program search paths.
For a custom location, pass `-DOWL_DXC_EXECUTABLE=<absolute-path-to-dxc.exe>`
when configuring. [LunarG SDK downloads](https://vulkan.lunarg.com/sdk/home#windows)

After configuring and building the Sandbox, run from the repository root:

```powershell
cmake --build --preset windows-vs2026-debug --target OwlTriangleShaders
./build/windows-vs2026/bin/Debug/OwlSandbox.exe --sample triangle
```

The VS2022 preset is `windows-vs2022-debug`. The authoring target compiles each changed
stage independently, then copies both successful outputs to this directory and to the
selected configuration's runtime assets. A compiler error includes the HLSL file and line
and leaves the previous packaged pair available. Commit the edited HLSL and its regenerated
`.spv` together.

## Shader interface

| Stage | Inputs | Outputs |
| --- | --- | --- |
| Vertex (`vs_6_0`) | Location 0 = `float2` position, location 1 = `float3` color | `SV_Position` = `(x, y, 0, 1)`, location 0 = color |
| Fragment (`ps_6_0`) | Location 0 = interpolated color | `SV_Target0` = `(r, g, b, 1)` |

Both entry points are `main`. DXC targets Vulkan 1.3 and generates SPIR-V 1.6.
The explicit vertex locations match the C++ pipeline's attribute descriptions. The vertex
output and fragment input share location 0 across stages. This triangle uses an empty
pipeline layout.
