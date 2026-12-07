[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SpirvCross,
    [Parameter(Mandatory)][string]$LayoutTool,
    [Parameter(Mandatory)][string]$Vertex,
    [Parameter(Mandatory)][string]$Fragment,
    [Parameter(Mandatory)][string]$OutputPath,
    [string]$CMakeCommand = 'cmake'
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $SpirvCross -PathType Leaf)) {
    throw 'Configure OWL_SPIRV_CROSS_EXECUTABLE with the path to the SPIRV-Cross CLI from the Vulkan SDK.'
}
$layoutJson = & $LayoutTool
if ($LASTEXITCODE -ne 0) { throw 'Could not read the C++ texture mip pipeline layout.' }
$layout = $layoutJson | ConvertFrom-Json

function Read-TextureMipStage($module, $stage, $stageFlag) {
    $reflection = & $SpirvCross $module --reflect
    if ($LASTEXITCODE -ne 0) { throw "SPIRV-Cross failed for $module" }
    $shader = ($reflection -join [Environment]::NewLine) | ConvertFrom-Json
    if ($shader.entryPoints.Count -ne 1 -or $shader.entryPoints[0].mode -ne $stage -or
        $shader.entryPoints[0].name -cne 'main') {
        throw "$module must contain the $stage entry point main."
    }
    # An extra resource category (e.g. ubos or separate_images) also changes this interface.
    $knownSections = 'entryPoints', 'types', 'inputs', 'outputs', 'specialization_constants', 'textures', 'push_constants'
    foreach ($section in $shader.PSObject.Properties.Name) {
        if ($section -notin $knownSections) { throw "$stage has an unsupported reflection section '$section'." }
    }

    $descriptors = @()
    $expectsTexture = ($layout.descriptorStages -band $stageFlag) -ne 0
    if ($shader.textures.Count -ne [int]$expectsTexture) {
        throw "$stage declares $($shader.textures.Count) texture bindings, pipeline expects $([int]$expectsTexture)."
    }
    foreach ($texture in $shader.textures) {
        if ($texture.set -ne $layout.set -or $texture.binding -ne $layout.binding) {
            throw "$stage shader needs set $($texture.set) binding $($texture.binding), pipeline provides set $($layout.set) binding $($layout.binding)."
        }
        # Vulkan descriptor type 1 is VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER.
        if ($texture.type -cne 'sampler2D' -or $null -ne $texture.array -or
            $layout.descriptorType -ne 1 -or $layout.descriptorCount -ne 1) {
            throw "$stage texture must match a single combined 2D image sampler in the pipeline."
        }
        $descriptors += [ordered]@{ set = $texture.set; binding = $texture.binding; type = $texture.type; count = 1 }
    }

    if ($shader.push_constants.Count -ne 1 -or ($layout.pushStages -band $stageFlag) -eq 0) {
        throw "$stage push constant block and pipeline stage visibility disagree."
    }
    $blockType = $shader.push_constants[0].type
    $members = $shader.types.$blockType.members
    if ($members.Count -ne $layout.members.Count) { throw "$stage push constant member count differs from C++." }
    $end = 0
    $offset = [int]::MaxValue
    foreach ($expected in $layout.members) {
        $member = @($members | Where-Object { $_.name -ceq $expected.name })
        if ($member.Count -ne 1 -or $member[0].type -cne $expected.type -or $null -ne $member[0].array -or
            $member[0].offset -ne ($layout.pushOffset + $expected.offset)) {
            throw "$stage push constant '$($expected.name)' must be a scalar $($expected.type) at byte $($layout.pushOffset + $expected.offset)."
        }
        # This sample's two C++ members are 32-bit floats.
        $offset = [Math]::Min($offset, [int]$member[0].offset)
        $end = [Math]::Max($end, [int]$member[0].offset + 4)
    }
    if ($offset -ne $layout.pushOffset -or $end - $offset -ne $layout.pushSize) {
        throw "$stage reflected push constant range [$offset, $end) differs from the pipeline range."
    }
    return [ordered]@{
        stage = $stage
        entryPoint = $shader.entryPoints[0].name
        descriptors = $descriptors
        pushConstants = [ordered]@{ offset = $offset; size = $end - $offset; members = $members }
    }
}

$artifact = [ordered]@{
    schemaVersion = 1
    stages = @(
        Read-TextureMipStage $Vertex 'vert' 0x00000001 # VK_SHADER_STAGE_VERTEX_BIT
        Read-TextureMipStage $Fragment 'frag' 0x00000010 # VK_SHADER_STAGE_FRAGMENT_BIT
    )
}
$destination = [IO.Path]::GetFullPath($OutputPath)
$directory = [IO.Path]::GetDirectoryName($destination)
[void][IO.Directory]::CreateDirectory($directory)
$temporary = Join-Path $directory ([IO.Path]::GetRandomFileName())
try {
    [IO.File]::WriteAllText($temporary, ($artifact | ConvertTo-Json -Depth 8))
    & $CMakeCommand -E rename $temporary $destination
    if ($LASTEXITCODE -ne 0) { throw "Could not publish $destination" }
} finally {
    [IO.File]::Delete($temporary)
}
Write-Output "texture_mips layout verified. Wrote $destination"
