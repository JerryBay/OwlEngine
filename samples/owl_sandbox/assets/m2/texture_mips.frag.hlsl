struct MipDraw
{
    float scale;
    float lod;
};

[[vk::push_constant]] ConstantBuffer<MipDraw> draw;
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D<float4> mipTexture;
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState mipSampler;

float4 main([[vk::location(0)]] float2 uv : TEXCOORD0) : SV_Target0
{
    return draw.lod < 0.0
        ? mipTexture.Sample(mipSampler, uv)
        : mipTexture.SampleLevel(mipSampler, uv, draw.lod);
}
