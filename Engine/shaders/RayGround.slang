// Sol des planètes proche dans les rayons (RayGround) : les sommets compacts d'une tuile (TileVertex.slang) recopiés
// en float pour la construction de sa structure basse, avec ce que le point touché demande pour être éclairé
// (Lighting.slang, RayGroundHit). Lus et écrits par adresse : aucune liaison. Compilé pour tous les GPU, utilisé
// seulement avec le ray tracing.

#include "TileVertex.slang"

// Doit correspondre à CopyParams dans RayGround.cpp.
struct RayGroundParams
{
    uint2 source; // adresse du premier sommet compact (2 x uint4 chacun)
    uint2 box;    // adresse de la boîte de la tuile (2 x float4)
    uint2 target; // adresse du premier sommet copié (RayGroundVertex)
    uint count;
    uint unused;
};
[[vk::push_constant]] ConstantBuffer<RayGroundParams> params;

uint64_t Address(uint2 address)
{
    return (uint64_t(address.y) << 32) | uint64_t(address.x);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void computeRayGround(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.count) {
        return;
    }
    uint4* source = (uint4*)Address(params.source);
    float4* box = (float4*)Address(params.box);
    uint* target = (uint*)Address(params.target);
    const uint4 a = source[id.x * 2u];
    const uint4 b = source[id.x * 2u + 1u];
    // Forme de la tuile elle-même, sans le glissement vers sa parente (qui suit la caméra) : l'écart reste sous celui
    // que le glissement corrige, et le départ décalé des rayons le couvre.
    const float3 position = TilePosition(MakeTileBox(box[0], box[1]), a);
    // RayGroundVertex : position, normale (mot 3), zones (mot 5) et sol (mot 6) tels quels.
    const uint first = id.x * 6u;
    target[first] = asuint(position.x);
    target[first + 1u] = asuint(position.y);
    target[first + 2u] = asuint(position.z);
    target[first + 3u] = a.w;
    target[first + 4u] = b.y;
    target[first + 5u] = b.z;
}
