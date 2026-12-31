// Ce qui fait de l'ombre, dessiné dans les cartes du soleil : modèles et sol des planètes (arbres : Tree.slang).
// Morceau de Mesh.slang, inclus par lui seul.

// Cartes d'ombres : la position vue du soleil (cascade params.cascade), et l'image seulement pour le seuil d'alpha.
struct ShadowOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD;
    nointerpolation uint material : MATERIAL;
};

ShadowOutput ShadowVertex(uint draw, float3 position, float2 uv)
{
    const FrameData f = frame[0];
    const uint c = params.cascade;
    float4 m[4] = {f.cascades[c * 4 + 0], f.cascades[c * 4 + 1], f.cascades[c * 4 + 2], f.cascades[c * 4 + 3]};
    ShadowOutput output;
    output.position = Transform(m, Transform(draws[draw].world, position).xyz);
    output.uv = uv;
    output.material = 0;
    return output;
}

[shader("vertex")]
ShadowOutput vertexShadow(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    const uint2 entry = instances[instance];
    ShadowOutput output = ShadowVertex(entry.x, input.position, input.uv);
    output.material = entry.y;
    return output;
}

[shader("vertex")]
ShadowOutput vertexShadowSkinned(SkinnedVertexInput input, uint instance : SV_VulkanInstanceID, uint vertex : SV_VulkanVertexID)
{
    const uint2 entry = instances[instance];
    float3 position;
    float3 normal;
    Skin(Morphed(input, vertex, entry.x), asuint(draws[entry.x].normal[1].w), position, normal);
    ShadowOutput output = ShadowVertex(entry.x, position, input.uv);
    output.material = entry.y;
    return output;
}

[shader("vertex")]
ShadowOutput vertexShadowPlanet(PlanetShadowInput packed, uint draw : SV_VulkanInstanceID)
{
    const TileBox box = ReadTileBox(draw);
    const float3 position = TilePosition(box, packed.a);
    return ShadowVertex(draw, position + TileMorphOffset(box, packed.a) * PlanetMorph(draw, position), float2(0.0));
}

[shader("fragment")]
void fragmentShadow(ShadowOutput input)
{
    const MaterialData material = materials[input.material];
    if (material.alphaCutoff > 0.0 && SampleMaterial(material.baseColorImage, input.uv).a * material.color.a < material.alphaCutoff) {
        discard;
    }
}
