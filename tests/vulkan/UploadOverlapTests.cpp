#include "GpuTestContext.h"
#include "UploadOverlapRun.h"
#include "UploadOverlapScene.h"

#include <SDL3/SDL_stdinc.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string_view>

namespace
{
    constexpr std::size_t MeasuredPairs = 15;
    using Samples = std::array<double, MeasuredPairs>;

    void Report(const char* route, Samples samples)
    {
        std::ranges::sort(samples);
        std::printf("%s: median %.3f ms, range %.3f to %.3f ms (%zu runs)\n", route,
                    samples[MeasuredPairs / 2], samples.front(), samples.back(), samples.size());
    }
}

TEST_CASE("Offscreen streaming compares graphics and dedicated upload queues",
          "[vulkan][integration][upload-overlap]")
{
    using namespace owl::tests;
    const auto* setting = SDL_getenv("OWL_UPLOAD_OVERLAP");
    if (!setting)
        SKIP("Set OWL_UPLOAD_OVERLAP to verify or measure for this experiment");
    const std::string_view mode(setting);
    REQUIRE((mode == "verify" || mode == "measure"));
    const bool verify = mode == "verify";

    std::string error;
    auto context = CreateGpuContext(error, true, true);
    INFO(error);
    REQUIRE(context);
    INFO("Use Debug with Khronos validation for verify and Release without layers for measure");
    REQUIRE(context->instance->ValidationEnabled() == verify);
    const auto dedicatedFamily = context->device->DedicatedTransferFamily();
    REQUIRE(dedicatedFamily == context->selection->QueueFamilies().dedicatedTransferFamily);
    if (!verify && !dedicatedFamily)
        SKIP("No dedicated transfer family available for the comparison");

    UploadOverlapScene graphics;
    graphics.Initialize(*context);
    if (verify)
    {
        RunUploadOverlap(*context, graphics, false, true);
        graphics.CheckPixels();
        if (!dedicatedFamily)
            SKIP("Graphics pixels verified; dedicated transfer family unavailable");
    }
    // Exclusive staging buffers keep their first queue family for the life of each scene.
    UploadOverlapScene transfer;
    transfer.Initialize(*context);
    std::printf("graphics family %u, transfer family %u, %u batches, %llu bytes per batch\n",
                *context->device->QueueFamilies().graphicsFamily, *dedicatedFamily,
                UploadOverlapScene::BatchCount,
                static_cast<unsigned long long>(UploadOverlapScene::PayloadBytes));
    if (verify)
    {
        RunUploadOverlap(*context, transfer, true, true);
        transfer.CheckPixels();
        return;
    }

    for (int warmup = 0; warmup < 4; ++warmup)
    {
        RunUploadOverlap(*context, graphics, false, false);
        RunUploadOverlap(*context, transfer, true, false);
    }
    Samples graphicsMs{}, transferMs{};
    for (std::size_t pair = 0; pair < MeasuredPairs; ++pair)
    {
        const bool transferFirst = pair % 2 != 0;
        for (const bool dedicated : {transferFirst, !transferFirst})
        {
            auto& samples = dedicated ? transferMs : graphicsMs;
            samples[pair] = RunUploadOverlap(*context, dedicated ? transfer : graphics,
                                             dedicated, false);
        }
        std::printf("Pair %02zu: graphics %.3f ms, transfer %.3f ms\n", pair + 1,
                    graphicsMs[pair], transferMs[pair]);
    }
    Report("Graphics", graphicsMs);
    Report("Dedicated transfer", transferMs);
}
