// Ombres de contact du soleil (ContactShadowRenderer), entre la passe « G-buffer » et celle de l'éclairage : pour
// chaque pixel du G-buffer, quelques pas vers le soleil sur une courte distance (longueur du Ciel), chacun projeté dans
// la profondeur de l'écran. Un pas qui passe derrière la surface vue à cet endroit, de moins que l'épaisseur supposée
// des objets, est caché : le pixel est à l'ombre. Les cartes d'ombres ne voient pas ces ombres fines (texels de
// plusieurs centimètres, biais) : pied posé au sol, train d'atterrissage, rivets, caisse sur une table.
// Départ des pas tiré par pixel et par image : l'anticrénelage temporel (ou FSR) en fait la moyenne.
// Sortie : la part du soleil qui arrive (1 : rien ne le cache), multipliée par l'éclairage à l'ombre des nuages.
// Coupée avec les ombres en ray tracing (elles voient déjà ces contacts, exacts).

#include "Octahedron.slang"

// Doit correspondre à ContactShadowParams dans ContactShadowRenderer.cpp.
struct ContactShadowParams
{
    float4 right;    // xyz : droite de la caméra à l'échelle du champ ; w : décalage d'un sous-pixel en x (clip)
    float4 up;       // xyz : haut, de même ; w : décalage en y
    float4 forward;  // xyz : avant (unitaire) ; w : plan proche (profondeur = proche / distance devant la caméra)
    float4 toSun;    // xyz : vers le soleil (unitaire)
    float4 size;     // xy : taille de rendu ; z : mètres par pixel à 1 m devant la caméra ; w : longueur (m)
    float4 settings; // x : épaisseur supposée des objets (m) ; y : longueur la plus grande à l'écran (pixels)
    uint4 options;   // x : numéro de l'image (bruit) ; y : nombre de pas
};
[[vk::push_constant]] ConstantBuffer<ContactShadowParams> params;

[[vk::binding(0, 0)]] Sampler2D sceneDepth;
[[vk::binding(1, 0)]] Sampler2D gbufferBase;    // a : sorte de matière (0 : rien d'écrit)
[[vk::binding(2, 0)]] Sampler2D gbufferNormals; // zw : normale de la face (octaédrique)
[[vk::binding(3, 0)]] [[vk::image_format("r8")]] RWTexture2D<float> target;

static const uint GroupSize = 8; // ContactShadowRenderer.cpp
// Sorte de matière des imposteurs (GBufferImpostor, Mesh.slang) : un carré plat face à la caméra, sans relief à lire.
static const uint ImpostorKind = 4;
// Longueur à l'écran (pixels) sous laquelle rien n'est cherché, et au-dessus de laquelle l'ombre compte en entier.
static const float MinScreenLength = 2.0;
static const float FadeScreenLength = 6.0;
// Part de la fin de la longueur où un obstacle compte de moins en moins : l'ombre ne s'arrête pas net.
static const float EndFade = 0.3;
// Bord de l'écran (part de la taille) où l'ombre s'efface : ce qui est hors de l'image ne se voit pas.
static const float EdgeFade = 0.05;

// Distance devant la caméra du pixel, 0 pour le fond (reverse-Z infini : profondeur 0 à l'infini).
float ViewDepth(int2 pixel)
{
    const float depth = sceneDepth.Load(int3(pixel, 0)).r;
    return depth > 0.0 ? params.forward.w / depth : 0.0;
}

// Position relative à la caméra du pixel, à `viewDepth` devant elle.
float3 PixelPosition(int2 pixel, float viewDepth)
{
    const float2 uv = (float2(pixel) + 0.5) / params.size.xy;
    const float2 clip = uv * 2.0 - 1.0 - float2(params.right.w, params.up.w); // y vers le bas, sans le sous-pixel
    return (params.forward.xyz + params.right.xyz * clip.x - params.up.xyz * clip.y) * viewDepth;
}

// Inverse de PixelPosition : coordonnées (0 à 1) dans l'image d'un point relatif à la caméra, devant elle de `depth`.
float2 ScreenUv(float3 position, float depth)
{
    const float2 clip = float2(dot(position, params.right.xyz) / dot(params.right.xyz, params.right.xyz),
                               -dot(position, params.up.xyz) / dot(params.up.xyz, params.up.xyz)) / depth;
    return (clip + float2(params.right.w, params.up.w) + 1.0) * 0.5;
}

// Départ des pas : bruit à gradient entrelacé, décalé à chaque image (comme dans RayShadows.slang).
float Noise(float2 pixel)
{
    const float2 p = pixel + float(params.options.x % 64u) * 5.588238;
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

[shader("compute")]
[numthreads(GroupSize, GroupSize, 1)]
void computeContactShadows(uint3 id : SV_DispatchThreadID)
{
    const int2 size = int2(params.size.xy);
    const int2 pixel = int2(id.xy);
    if (any(pixel >= size)) {
        return;
    }
    const float viewDepth = ViewDepth(pixel);
    const float4 base = gbufferBase.Load(int3(pixel, 0));
    const uint kind = uint(base.a * 255.0 + 0.5);
    if (kind == 0u || kind == ImpostorKind || viewDepth == 0.0) {
        target[pixel] = 1.0;
        return;
    }
    const float3 toSun = params.toSun.xyz;
    const float3 faceNormal = DecodeOctahedron(gbufferNormals.Load(int3(pixel, 0)).zw);
    // Face tournée vers l'arrière du soleil : déjà dans son ombre (cascades), rien à chercher.
    if (dot(faceNormal, toSun) <= 0.0) {
        target[pixel] = 1.0;
        return;
    }
    // Longueur à l'écran : sous deux pixels, l'ombre ne se verrait pas (sol au loin). Bornée au-dessus, pour que les
    // lectures restent proches dans le cache (une surface tout près de la caméra).
    const float pixelSize = params.size.z * viewDepth; // mètres par pixel à cette distance
    const float screenLength = params.size.w / pixelSize;
    if (screenLength < MinScreenLength) {
        target[pixel] = 1.0;
        return;
    }
    const float fade = saturate((screenLength - MinScreenLength) / (FadeScreenLength - MinScreenLength));
    const float reach = params.size.w * min(1.0, params.settings.y / screenLength);
    // Départ d'un pixel au-dessus de la face : la profondeur plate des triangles ne cache pas leur propre surface.
    const float3 start = PixelPosition(pixel, viewDepth) + faceNormal * pixelSize;
    const uint steps = params.options.y;
    const float jitter = Noise(float2(pixel));
    // Épaisseur plus l'avance en profondeur d'un pas : sans elle, un pas sautait par-dessus la tranche cachée d'un
    // objet fin (lignes de l'abri en pointillés à 4 cm, plus rien à 2 cm, vu sur la RX 7700 XT le 2026-11-30) ; plus
    // grande seule, elle comptait les rayons passés derrière les barreaux et le bord des caisses.
    const float thickness = params.settings.x + abs(dot(toSun, params.forward.xyz)) * reach / float(steps);
    float shadow = 0.0;
    for (uint i = 0u; i < steps; ++i) {
        const float along = (float(i) + jitter) / float(steps);
        const float3 position = start + toSun * (reach * along);
        const float depth = dot(position, params.forward.xyz);
        if (depth <= params.forward.w) {
            break; // derrière le plan proche
        }
        const float2 uv = ScreenUv(position, depth);
        if (any(uv < 0.0) || any(uv >= 1.0)) {
            break;
        }
        const float seen = ViewDepth(int2(uv * params.size.xy));
        // Devant la surface vue (ou le fond) : rien ne cache ; deux pixels de marge (le pixel lu est entier, sa
        // profondeur celle de son centre). Derrière de plus que l'épaisseur : le pas passe derrière l'objet, sans le
        // traverser (un poteau fin ne projette pas une ombre sans fin).
        const float behind = depth - seen;
        if (seen > 0.0 && behind > 2.0 * pixelSize && behind < thickness) {
            const float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
            shadow = saturate((1.0 - along) / EndFade) * saturate(edge / EdgeFade);
            break;
        }
    }
    target[pixel] = 1.0 - shadow * fade;
}
