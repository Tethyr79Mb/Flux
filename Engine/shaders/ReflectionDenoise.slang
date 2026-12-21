// Autour du débruiteur NRD de NVIDIA (ReflectionDenoiser) : computeReflectionPrepare range dans le format qu'il demande
// ce que l'éclairage a écrit (Lighting.slang : un rayon par pixel et son poids), computeReflectionCompose ajoute son
// résultat à l'image de la scène. NRD ne voit que la lumière du rayon, sans la matière (le poids) : il peut moyenner
// des pixels voisins sans effacer les détails de leur couleur.
// Compilé par cmake/nrd, avec les dossiers de NRD : ses fonctions de rangement viennent de NRD.hlsli.

#include "NRD.hlsli"
#include "Octahedron.slang"

// Doit correspondre à DenoiseParams dans ReflectionDenoiser.cpp.
struct DenoiseParams
{
    // Rayon d'un pixel : forward + right * clip.x - up * clip.y ; right.w, up.w : décalage d'un sous-pixel, à retirer
    // du clip ; forward.w : plan proche (profondeur = plan proche / distance).
    float4 right;
    float4 up;
    float4 forward;
    // Lignes x, y et w de la matrice qui mène un point (relatif à la caméra) au clip de l'image précédente.
    float4 previousX;
    float4 previousY;
    float4 previousW;
    // x : lumière de cette image ramenée à l'exposition de l'historique ; y : l'inverse.
    float4 exposure;
};
[[vk::push_constant]] ConstantBuffer<DenoiseParams> params;

static const uint GroupSize = 8; // ReflectionDenoiser.cpp
// Distance d'un pixel sans reflet en rayon : au-delà de CommonSettings::denoisingRange, NRD l'ignore.
static const float NoReflection = 1.0e7;
// Distance du point touché ramenée entre 0 et 1 : ReblurSettings::hitDistanceParameters (ReflectionDenoiser.cpp).
static const float3 HitDistanceParameters = float3(3.0, 0.1, 20.0);

[[vk::binding(0, 0)]] Sampler2D sceneDepth;
[[vk::binding(1, 0)]] Sampler2D gbufferNormals; // xy : normale de la carte ; zw : de la face (octaédriques)
[[vk::binding(2, 0)]] Sampler2D objectMotion;   // mouvement propre des objets, en uv
[[vk::binding(3, 0)]] Sampler2D reflectionRays;   // rgb : lumière du rayon (pré-exposée) ; a : distance du point touché
[[vk::binding(4, 0)]] Sampler2D reflectionWeight; // rgb : ce qui la multiplie ; a : rugosité, -1 sans reflet en rayon
[[vk::binding(5, 0)]] RWTexture2D<float> outViewZ;
[[vk::binding(6, 0)]] RWTexture2D<float4> outNormalRoughness;
[[vk::binding(7, 0)]] RWTexture2D<float2> outMotion;
[[vk::binding(8, 0)]] RWTexture2D<float4> outRadiance;

// Un relief fin (joint entre deux dalles, bord de panneau) regarde ailleurs que la surface qui le porte : son reflet
// n'a rien à voir avec celui d'à côté. À la même profondeur, NRD mêlait pourtant leurs images précédentes : une ligne
// claire dédoublait chaque joint quand la caméra bougeait. Deux « matières » différentes ne se mêlent jamais : 0 pour
// la surface, 1 à 3 selon le côté où penche le relief (les deux bords d'un joint se font face).
static const float ReliefCosine = 0.95; // 18 degrés : en dessous, un relief doux garde les voisins de sa surface
float ReliefMaterial(float3 normal, float3 face)
{
    if (dot(normal, face) > ReliefCosine) {
        return 0.0;
    }
    const float3 tangent = normalize(cross(face, abs(face.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    const float turn = atan2(dot(normal, cross(face, tangent)), dot(normal, tangent)) / 6.2831853 + 0.5;
    return 1.0 + min(floor(turn * 3.0), 2.0);
}

[shader("compute")]
[numthreads(GroupSize, GroupSize, 1)]
void computeReflectionPrepare(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    outViewZ.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) {
        return;
    }
    const int3 texel = int3(id.xy, 0);
    const float roughness = reflectionWeight.Load(texel).a;
    const float depth = sceneDepth.Load(texel).r;
    if (roughness < 0.0 || depth <= 0.0) {
        outViewZ[id.xy] = NoReflection;
        outNormalRoughness[id.xy] = NRD_FrontEnd_PackNormalAndRoughness(float3(0.0, 0.0, 1.0), 1.0, 0.0);
        outMotion[id.xy] = float2(0.0);
        outRadiance[id.xy] = float4(0.0);
        return;
    }
    const float viewZ = params.forward.w / depth;
    const float2 clip = (float2(id.xy) + 0.5) / float2(size) * 2.0 - 1.0 - float2(params.right.w, params.up.w);
    const float4 position = float4((params.forward.xyz + params.right.xyz * clip.x - params.up.xyz * clip.y) * viewZ, 1.0);
    // Où ce point était à l'image précédente, moins où il est (uv) : la caméra, puis l'objet s'il bouge.
    const float previousW = dot(params.previousW, position);
    float2 motion = float2(0.0);
    if (previousW > 0.0) {
        const float2 previous = float2(dot(params.previousX, position), dot(params.previousY, position)) / previousW;
        motion = (previous - clip) * 0.5 + objectMotion.Load(texel).rg;
    }
    const float4 ray = reflectionRays.Load(texel);
    const float hitDistance = REBLUR_FrontEnd_GetNormHitDist(ray.a, viewZ, HitDistanceParameters, roughness);
    outViewZ[id.xy] = viewZ;
    const float4 normals = gbufferNormals.Load(texel);
    const float3 normal = DecodeOctahedron(normals.xy);
    outNormalRoughness[id.xy] = NRD_FrontEnd_PackNormalAndRoughness(normal, roughness, ReliefMaterial(normal, DecodeOctahedron(normals.zw)));
    outMotion[id.xy] = motion;
    outRadiance[id.xy] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(ray.rgb * params.exposure.x, hitDistance, true);
}

[[vk::binding(0, 1)]] Sampler2D composeWeight; // reflectionWeight
[[vk::binding(1, 1)]] Sampler2D denoised;
[[vk::binding(2, 1)]] RWTexture2D<float4> sceneColor;

[shader("compute")]
[numthreads(GroupSize, GroupSize, 1)]
void computeReflectionCompose(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    sceneColor.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) {
        return;
    }
    const int3 texel = int3(id.xy, 0);
    const float4 weight = composeWeight.Load(texel);
    if (weight.a < 0.0) {
        return;
    }
    const float3 radiance = max(REBLUR_BackEnd_UnpackRadianceAndNormHitDist(denoised.Load(texel)).rgb, float3(0.0));
    sceneColor[id.xy] = float4(min(sceneColor[id.xy].rgb + weight.rgb * radiance * params.exposure.y, float3(60000.0)), 1.0);
}
