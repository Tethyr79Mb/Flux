// Calculs et dessin de test des ressources poussées (Tests/src/PushedResourcesTests.cpp).

struct Constants
{
    uint width; // de l'image, ou nombre de valeurs
    float value;
};

[[vk::push_constant]] ConstantBuffer<Constants> constants;

[[vk::binding(0, 0)]] StructuredBuffer<float> input;
[[vk::binding(1, 0)]] RWStructuredBuffer<float> output;

// output[i] = input[i] + value.
[shader("compute")]
[numthreads(64, 1, 1)]
void computeAdd(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= constants.width) { return; }
    output[id.x] = input[id.x] + constants.value;
}

[[vk::binding(1, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> written;

// Texel (x, y) = input[y * width + x] + value.
[shader("compute")]
[numthreads(8, 8, 1)]
void computeWriteImage(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= constants.width || id.y >= constants.width) { return; }
    written[id.xy] = float4(input[id.y * constants.width + id.x] + constants.value, 0.0, 0.0, 1.0);
}

[[vk::binding(0, 0)]] Sampler2D image;

// output[y * width + x] = rouge du texel (x, y).
[shader("compute")]
[numthreads(8, 8, 1)]
void computeReadImage(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= constants.width || id.y >= constants.width) { return; }
    output[id.y * constants.width + id.x] = image.Load(int3(id.xy, 0)).r;
}

[shader("vertex")]
float4 vertexMain(uint id : SV_VulkanVertexID) : SV_Position
{
    // Un triangle qui couvre tout l'écran.
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.5, 1.0);
}

[shader("fragment")]
float4 fragmentMain() : SV_Target
{
    return float4(input[0] + constants.value, 0.0, 0.0, 1.0);
}
