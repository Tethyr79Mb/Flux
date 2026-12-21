// Formes (morph targets) d'une entité, mélangées selon ses poids (MorphTargets) : un fil par sommet du modèle additionne
// les écarts non nuls de ses formes, rangés par sommet (ModelMorphs dans Flux/Assets/Model.hpp), et écrit le total dans
// la place de l'entité. Les vertex shaders des modèles animés l'ajoutent au sommet avant les os (MorphOffset dans
// Mesh.slang). Refait seulement quand les poids changent.

static const uint GroupSize = 64;

// Doit correspondre à MorphConstants dans MorphTargets.cpp.
struct MorphConstants
{
    uint vertexCount;
    uint deltaBase;  // premier sommet de l'entité dans deltas
    uint weightBase; // premier poids de l'entité dans weights
    uint deltaWord;  // premier mot des écarts dans source (après les vertexCount + 1 offsets)
};

// Du modèle : offsets (vertexCount + 1 mots), puis 8 mots par écart (ModelMorphDelta) : position, forme, normale, vide.
[[vk::binding(0, 0)]] StructuredBuffer<uint> source;
[[vk::binding(1, 0)]] StructuredBuffer<float> weights;
// Deux par sommet : écart de position (xyz), puis de normale (xyz).
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> deltas;
[[vk::push_constant]] ConstantBuffer<MorphConstants> constants;

[shader("compute")]
[numthreads(GroupSize, 1, 1)]
void morphMain(uint3 id : SV_DispatchThreadID)
{
    const uint v = id.x;
    if (v >= constants.vertexCount) {
        return;
    }
    float3 position = float3(0.0);
    float3 normal = float3(0.0);
    const uint end = source[v + 1];
    for (uint e = source[v]; e < end; ++e) {
        const uint word = constants.deltaWord + e * 8;
        const float weight = weights[constants.weightBase + source[word + 3]];
        position += weight * asfloat(uint3(source[word], source[word + 1], source[word + 2]));
        normal += weight * asfloat(uint3(source[word + 4], source[word + 5], source[word + 6]));
    }
    const uint target = (constants.deltaBase + v) * 2;
    deltas[target] = float4(position, 0.0);
    deltas[target + 1] = float4(normal, 0.0);
}
