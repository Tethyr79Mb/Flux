// Relit les cartes météo (Tests/src/WeatherMapTests.cpp) : output[i] = rouge du pixel i, ligne après ligne.

struct Constants
{
    uint width;
    uint height;
};

[[vk::binding(0, 0)]] Sampler2D<float4> map;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> output;
[[vk::push_constant]] ConstantBuffer<Constants> constants;

[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= constants.width || id.y >= constants.height) {
        return;
    }
    output[id.y * constants.width + id.x] = map.Load(int3(int2(id.xy), 0)).r;
}
