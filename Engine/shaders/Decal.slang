// Décalcomanies (DecalRenderer) : entre la passe « G-buffer » et l'éclairage, une boîte par décalcomanie ; chacun de
// ses pixels retrouve le point de la scène depuis la profondeur et, s'il est dans la boîte, sur un modèle opaque
// (GBufferStandard) tourné vers le +z de la boîte, y pose l'image : couleur de base et matière (métal, rugosité)
// mélangées par la carte graphique, normales recalculées depuis leur copie (DecalCopy.slang) et réécrites.
// Fichier à part de Mesh.slang, comme Litter.slang : le groupe 3 y est pris par les pages de géométrie.

#include "Mesh.slang"

// Doit correspondre à DecalData dans DecalRenderer.cpp.
struct DecalData
{
    float4 toBox[3];   // lignes : point relatif à la caméra -> boîte de -0,5 à 0,5
    float4 toWorld[3]; // lignes : boîte de -0,5 à 0,5 -> relatif à la caméra (colonnes : ses axes, à sa taille)
    float4 tint;       // rgb linéaire ; a : opacité de la couleur
    float4 surface;    // x : métal ; y : rugosité ; z : opacité de la matière ; w : force du relief
    uint colorImage;   // dans materialImages (0 : blanc)
    uint normalImage;  // 0 : pas de relief
    uint padding0;
    uint padding1;
};

// Groupe 3 : textures du graphe de rendu à la taille de rendu, et les décalcomanies de l'image (DecalRenderer).
[[vk::binding(0, 3)]] Sampler2D decalDepth;
[[vk::binding(1, 3)]] Sampler2D decalNormals; // copie : xy normale de la carte, zw de la face (EncodeOctahedron)
[[vk::binding(2, 3)]] Sampler2D decalKind;    // copie de l'alpha de la couleur de base (GBufferStandard…)
[[vk::binding(3, 3)]] StructuredBuffer<DecalData> decals;

// Coins (bits 0, 1, 2 : x, y, z) des 12 triangles d'une boîte, en sens antihoraire vus du dehors.
static const uint DecalCorners[36] = {
    1, 3, 7, 1, 7, 5, // +x
    0, 4, 6, 0, 6, 2, // -x
    2, 6, 7, 2, 7, 3, // +y
    0, 1, 5, 0, 5, 4, // -y
    4, 5, 7, 4, 7, 6, // +z
    0, 2, 3, 0, 3, 1, // -z
};

struct DecalVertexOutput
{
    float4 position : SV_Position;
    nointerpolation uint decal : DECAL;
};

// Toutes les décalcomanies en un appel : 36 sommets chacune.
[shader("vertex")]
DecalVertexOutput vertexDecal(uint vertex : SV_VulkanVertexID)
{
    const uint index = vertex / 36u;
    const uint corner = DecalCorners[vertex % 36u];
    const float4 box = float4(float3(float(corner & 1u), float((corner >> 1) & 1u), float((corner >> 2) & 1u)) - 0.5, 1.0);
    const DecalData decal = decals[index];
    const float3 position = float3(dot(decal.toWorld[0], box), dot(decal.toWorld[1], box), dot(decal.toWorld[2], box));
    DecalVertexOutput output;
    output.position = Transform(frame[0].viewProjection, position);
    output.decal = index;
    return output;
}

struct DecalOutput
{
    float4 base    : SV_Target0; // rgb : couleur ; a : sa part (l'alpha du G-buffer, la sorte de matière, est gardé)
    float4 normals : SV_Target1; // remplacées : la copie là où rien n'est posé
    float4 surface : SV_Target2; // seuls x (métal) et y (rugosité) écrits ; a : leur part
};

[shader("fragment")]
DecalOutput fragmentDecal(DecalVertexOutput input)
{
    const int3 texel = int3(int2(input.position.xy), 0);
    const float depth = decalDepth.Load(texel).r;
    const float4 normals = decalNormals.Load(texel);
    const FrameData f = frame[0];
    // Point de la scène au pixel, comme fragmentLitter.
    uint2 size;
    decalDepth.GetDimensions(size.x, size.y);
    const float2 clip = (floor(input.position.xy) + 0.5) / float2(size) * 2.0 - 1.0 - float2(f.cameraRight.w, f.cameraUp.w);
    const float4 worldPosition = float4((f.cameraForward.xyz + f.cameraRight.xyz * clip.x - f.cameraUp.xyz * clip.y)
                                        * (params.color.x / max(depth, 1.0e-12)), 1.0);
    const DecalData decal = decals[input.decal];
    const float3 local = float3(dot(decal.toBox[0], worldPosition), dot(decal.toBox[1], worldPosition),
                                dot(decal.toBox[2], worldPosition));

    // Axes de la boîte dans la scène : x et y ceux de l'image, z celui le long duquel elle se pose.
    const float3 axisX = normalize(float3(decal.toWorld[0].x, decal.toWorld[1].x, decal.toWorld[2].x));
    const float3 axisZ = normalize(float3(decal.toWorld[0].z, decal.toWorld[1].z, decal.toWorld[2].z));
    float mask = all(abs(local) <= 0.5) ? 1.0 : 0.0;
    // Bords avant et arrière adoucis ; effacée sur les surfaces vues de biais (flanc d'une coque) ou de dos.
    mask *= 1.0 - smoothstep(0.35, 0.5, abs(local.z));
    const float3 geometryNormal = DecodeOctahedron(normals.zw);
    mask *= smoothstep(0.25, 0.5, dot(geometryNormal, axisZ));
    // Seulement les modèles opaques et le sol (pas le feuillage, l'herbe ni les arbres lointains), et pas le fond.
    mask *= abs(decalKind.Load(texel).r - GBufferStandard) < 0.5 / 255.0 ? 1.0 : 0.0;
    mask *= depth > 0.0 ? 1.0 : 0.0;

    // Images lues pour tous les pixels avant de décider (dérivées des pixels voisins) ; le haut de l'image vers +y.
    const float2 uv = float2(local.x + 0.5, 0.5 - local.y);
    const float4 color = SampleMaterialView(decal.colorImage, uv) * float4(decal.tint.rgb, 1.0);
    const float3 mapped = SampleReliefGrad(decal.normalImage, uv, ddx(uv), ddy(uv)).xyz * 2.0 - 1.0;
    mask *= color.a;

    DecalOutput output;
    output.base = float4(color.rgb, mask * decal.tint.a);
    output.surface = float4(decal.surface.x, decal.surface.y, 0.0, mask * decal.surface.z);
    output.normals = normals;
    if (decal.normalImage != 0u && mask > 0.0) {
        // Relief de l'image dans le repère de la surface : x de l'image le long du x de la boîte, ramené sur la surface
        // (la boîte n'est pas forcément à plat sur une coque courbe).
        const float3 normal = DecodeOctahedron(normals.xy);
        const float3 tangent = normalize(axisX - normal * dot(normal, axisX) + 1.0e-6);
        const float3 bitangent = cross(normal, tangent);
        const float2 slope = mapped.xy * decal.surface.w;
        const float3 relief = normalize(tangent * slope.x + bitangent * slope.y + normal * max(mapped.z, 0.05));
        output.normals.xy = EncodeOctahedron(normalize(lerp(normal, relief, mask)));
    }
    return output;
}
