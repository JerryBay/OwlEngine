#pragma once

namespace owl::tests
{
    struct GpuContext;
    class UploadOverlapScene;

    // Host milliseconds from the first submit through completion of the final draw.
    double RunUploadOverlap(const GpuContext& context, const UploadOverlapScene& scene,
                            bool dedicated, bool verify);
} // namespace owl::tests
