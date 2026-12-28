// Arbres des planètes vus de loin : capture des vues, dessin et ombre. Morceau de Mesh.slang, inclus par lui seul.

// Imposteurs des arbres (Planetology::TreeImpostors) : chaque espèce photographiée une fois, au chargement, sous
// ImpostorGrid x ImpostorGrid directions de la demi-sphère du haut (un arbre ne se voit jamais par-dessous), rangées
// en demi-octaèdre dans un atlas : couleur (alpha : couverture) et normales du repère de l'arbre. Au loin, un arbre est
// un carré tourné vers la caméra, qui mélange les trois vues les plus proches de la direction d'où on le regarde : il
// garde son volume et sa lumière de tous les côtés, pour le prix de deux triangles.
// Doit correspondre à TreeImpostors::Grid.
static const uint ImpostorGrid = 8;

// Direction de la demi-sphère du haut (y >= 0) <-> point de [-1, 1]² (demi-octaèdre tourné d'un quart de tour, qui
// remplit le carré).
float2 EncodeHemiOctahedron(float3 d)
{
    const float2 p = d.xz / (abs(d.x) + abs(d.y) + abs(d.z));
    return float2(p.x + p.y, p.x - p.y);
}

float3 DecodeHemiOctahedron(float2 e)
{
    const float2 p = float2(e.x + e.y, e.x - e.y) * 0.5;
    return normalize(float3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y));
}

// Direction de la vue (i, j) de la grille : les coins compris, pour que l'horizon ait ses vues.
float3 ImpostorViewDirection(uint2 view)
{
    return DecodeHemiOctahedron(float2(view) / float(ImpostorGrid - 1) * 2.0 - 1.0);
}

// Repère d'une vue regardée depuis `toEye` (unitaire, repère de l'arbre) : droite et haut de l'image. Le même à la
// capture et au dessin.
void ImpostorBasis(float3 toEye, out float3 right, out float3 up)
{
    const float3 reference = abs(toEye.y) > 0.999 ? float3(0.0, 0.0, -1.0) : float3(0.0, 1.0, 0.0);
    right = normalize(cross(reference, toEye));
    up = cross(toEye, right);
}

struct ImpostorBakeOutput
{
    float4 position : SV_Position;
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD;
    nointerpolation float3 toEye : TO_EYE;
    nointerpolation uint material : MATERIAL;
};

// Capture : une primitive du modèle détaillé, vue `instance` (j x ImpostorGrid + i), projetée sans perspective dans sa
// case de l'atlas. params.color : sphère du modèle (centre, rayon) ; params.material : matériau de la primitive.
[shader("vertex")]
ImpostorBakeOutput vertexImpostorBake(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    const uint2 view = uint2(instance % ImpostorGrid, instance / ImpostorGrid);
    const float3 toEye = ImpostorViewDirection(view);
    float3 right;
    float3 up;
    ImpostorBasis(toEye, right, up);
    const float4 sphere = params.color;
    const float3 local = (input.position - sphere.xyz) / sphere.w; // dans la sphère unité
    const float cell = 2.0 / float(ImpostorGrid);
    ImpostorBakeOutput output;
    // y de Vulkan vers le bas : le haut de l'arbre en haut de sa case. Profondeur en reverse-Z (plus grand = plus près).
    output.position = float4(-1.0 + cell * (float(view.x) + 0.5 + 0.5 * dot(local, right)),
                             -1.0 + cell * (float(view.y) + 0.5 - 0.5 * dot(local, up)),
                             saturate(0.5 + 0.5 * dot(local, toEye)), 1.0);
    output.normal = input.normal;
    output.uv = input.uv;
    output.toEye = toEye;
    output.material = params.material;
    return output;
}

struct ImpostorBakeTargets
{
    float4 color  : SV_Target0; // linéaire (cible sRGB) ; alpha 1 là où il y a l'arbre, 0 ailleurs (effacée)
    float4 normal : SV_Target1; // repère de l'arbre, de [-1, 1] vers [0, 1] ; alpha : profondeur dans la vue
};

[shader("fragment")]
ImpostorBakeTargets fragmentImpostorBake(ImpostorBakeOutput input)
{
    const MaterialData material = materials[input.material];
    const float4 base = SampleMaterial(material.baseColorImage, input.uv) * material.color;
    if (material.alphaCutoff > 0.0 && base.a < material.alphaCutoff) {
        discard;
    }
    // Face vue de dos (feuille double face) : éclairée comme vue de son côté, comme MeshColor. L'écorce, fermée, ne
    // montre que des faces avant.
    float3 normal = normalize(input.normal);
    normal = dot(normal, input.toEye) < 0.0 ? -normal : normal;
    // Profondeur de la vue (reverse-Z, 1 : le bord de la sphère côté œil), gardée à côté de la normale : l'imposteur
    // en refait le point 3D de l'arbre, et son ombre sur lui-même vers le soleil (ImpostorSunVisibility).
    ImpostorBakeTargets output;
    output.color = float4(base.rgb, 1.0);
    output.normal = float4(normal * 0.5 + 0.5, input.position.z);
    return output;
}

struct ImpostorVertexOutput
{
    float4 position : SV_Position;
    float3 worldPosition : POSITION;
    // Le point du carré vu dans chacune des trois vues mélangées : projeté sur leur image comme à la capture, de
    // (0, 0) en haut à gauche de sa case à (1, 1). Linéaire sur le carré, donc exact une fois interpolé.
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float2 uv2 : TEXCOORD2;
    nointerpolation float3 tint : TINT;
    nointerpolation uint3 views : VIEWS;      // les trois vues mélangées (j x ImpostorGrid + i)
    nointerpolation float3 weights : WEIGHTS; // leur part (somme 1)
    nointerpolation uint3 sunViews : SUN_VIEWS;      // de même vers le soleil (ImpostorSunVisibility)
    nointerpolation float3 sunWeights : SUN_WEIGHTS;
    nointerpolation float4 rotation : ROTATION; // de l'arbre (quaternion), pour ses normales
    nointerpolation float width : WIDTH; // TreeWidth
    nointerpolation float radius : RADIUS;
    nointerpolation float fade : FADE; // part de l'imposteur gardée (ImpostorFade)
};

// Fondu de l'imposteur sur le modèle de près (VegetationRenderer::ImpostorFadeShare) : dans la bande avant farDistance,
// l'arbre est dessiné en entier par son modèle et par son imposteur, dont une part de pixels de plus en plus petite
// reste en approchant. Le modèle apparaît derrière l'imposteur au lieu de le remplacer d'un coup. params.emissive :
// début de la bande et 1 / sa largeur (0 : pas de fondu).
float ImpostorFade(float3 center)
{
    return params.emissive.y > 0.0 ? saturate((length(center) - params.emissive.x) * params.emissive.y) : 1.0;
}

// Trame au pixel (bruit à gradient entrelacé, Jimenez 2014), décalée à chaque image : le TAA en fait un fondu continu.
float ImpostorDither(float2 pixel)
{
    const float shift = float(uint(frame[0].cameraForward.w * 60.0) % 64u) * 5.588238;
    pixel += shift;
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// Point `local` (repère de l'arbre, sphère unité) sur l'image de la vue `view`, comme vertexImpostorBake.
float2 ImpostorUv(uint view, float3 local)
{
    float3 right;
    float3 up;
    ImpostorBasis(ImpostorViewDirection(uint2(view % ImpostorGrid, view / ImpostorGrid)), right, up);
    return float2(0.5 + 0.5 * dot(local, right), 0.5 - 0.5 * dot(local, up));
}

// Les trois vues capturées autour de la direction `toEye` (repère de l'arbre, demi-sphère du haut) et leur part : la
// case de la grille où tombe la direction, coupée en deux triangles.
void ImpostorViews(float3 toEye, out uint3 views, out float3 weights)
{
    const float2 grid = (EncodeHemiOctahedron(toEye) * 0.5 + 0.5) * float(ImpostorGrid - 1);
    const float2 cell = min(floor(grid), float(ImpostorGrid - 2));
    const float2 f = saturate(grid - cell);
    const uint2 c = uint2(cell);
    if (f.x + f.y < 1.0) {
        views = uint3(c.y * ImpostorGrid + c.x, c.y * ImpostorGrid + c.x + 1, (c.y + 1) * ImpostorGrid + c.x);
        weights = float3(1.0 - f.x - f.y, f.x, f.y);
    } else {
        views = uint3((c.y + 1) * ImpostorGrid + c.x + 1, (c.y + 1) * ImpostorGrid + c.x, c.y * ImpostorGrid + c.x + 1);
        weights = float3(f.x + f.y - 1.0, 1.0 - f.x, 1.0 - f.y);
    }
}

// Point de l'arbre vu en `uv` (dans sa case, comme ImpostorUv) dans la vue `view`, à la profondeur `depth` capturée
// (fragmentImpostorBake) : dans la sphère unité de l'arbre.
float3 ImpostorPoint(uint view, float2 uv, float depth)
{
    const float3 toEye = ImpostorViewDirection(uint2(view % ImpostorGrid, view / ImpostorGrid));
    float3 right;
    float3 up;
    ImpostorBasis(toEye, right, up);
    return right * (2.0 * uv.x - 1.0) + up * (1.0 - 2.0 * uv.y) + toEye * (2.0 * depth - 1.0);
}

// Texel de l'atlas `image` (Grid x Grid cases) au point `uv` de la case de la vue `view`.
int3 ImpostorTexel(uint image, uint view, float2 uv)
{
    uint width;
    uint height;
    materialImages[NonUniformResourceIndex(image)].GetDimensions(width, height);
    const float2 atlas = (float2(view % ImpostorGrid, view / ImpostorGrid) + clamp(uv, 0.0, 0.999)) / float(ImpostorGrid);
    return int3(int2(atlas * float2(width, height)), 0);
}

// Part du soleil qui atteint le point `local` de l'arbre à travers ses propres branches : comme une carte d'ombres,
// le point comparé à la profondeur capturée dans les vues vers le soleil (`sunViews`, mélangées), 2 x 2 texels
// chacune. Le modèle détaillé reçoit cette ombre des cascades ; l'imposteur, un seul carré, la lit ici (sa propre
// ombre dans les cascades est sautée, shadowLift dans Lighting.slang). `normals` : l'atlas des normales ; `normal` :
// celle du point (repère de l'arbre).
float ImpostorSunVisibility(uint normals, float3 local, float3 normal, uint3 sunViews, float3 sunWeights)
{
    // Profondeur rangée sur 8 bits (1 / 255 du diamètre) : deux pas et demi de marge, et le point avancé de deux
    // texels le long de sa normale côté soleil (une feuille de biais s'ombrait elle-même par plaques).
    const float bias = 0.01;
    const float normalOffset = 4.0 / 256.0;
    float visible = 0.0;
    [unroll]
    for (uint k = 0; k < 3; ++k) {
        const uint view = sunViews[k];
        const float3 toSun = ImpostorViewDirection(uint2(view % ImpostorGrid, view / ImpostorGrid));
        const float3 probe = local + normal * (dot(normal, toSun) < 0.0 ? -normalOffset : normalOffset);
        const float depth = saturate(0.5 + 0.5 * dot(probe, toSun));
        const int3 texel = ImpostorTexel(normals, view, ImpostorUv(view, probe));
        float lit = 0.0;
        [unroll]
        for (uint t = 0; t < 4; ++t) {
            // 0 : rien de capturé (fond effacé), donc rien devant.
            const float front = materialImages[NonUniformResourceIndex(normals)].Load(texel + int3(t & 1u, t >> 1u, 0)).a;
            lit += front <= depth + bias ? 0.25 : 0.0;
        }
        visible += lit * sunWeights[k];
    }
    return visible;
}

// Un arbre au loin (liste Far de VegetationRenderer) : sommets 0 à 3 de son carré (index 0 1 2 2 1 3), sans tampon
// de sommets. params.color : sphère du modèle détaillé ; params.material : case de l'atlas de couleur (normales : la
// suivante) ; params.draw : entité neutre des arbres.
// Le carré fait face à la caméra ; chaque vue y est projetée selon sa propre direction (et non collée au carré) : la
// cime reste en place quand on tourne autour ou qu'on passe au-dessus. Un peu plus grand que la sphère, pour garder
// les bords de l'arbre vus d'une vue voisine (jusqu'à 1 / cos de l'écart entre deux vues).
[shader("vertex")]
ImpostorVertexOutput vertexImpostor(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const float4 placement = treeInstances[instance * 2];
    float4 rotation = treeInstances[instance * 2 + 1];
    rotation.w = sqrt(saturate(1.0 - dot(rotation.xyz, rotation.xyz)));
    const float4 sphere = params.color;
    // Arbre élargi : tout se passe dans le repère du modèle, où il a la forme capturée (directions divisées, points
    // multipliés par stretch).
    const float width = TreeWidth(placement);
    const float3 stretch = float3(width, 1.0, width);
    const float3 center = placement.xyz + TreeRotate(rotation, sphere.xyz * stretch * placement.w);
    const float radius = sphere.w * placement.w;
    // D'où on le regarde, dans son repère ; jamais par-dessous (vu d'en bas, la vue de l'horizon).
    const float4 inverse = float4(-rotation.xyz, rotation.w);
    float3 toEye = TreeRotate(inverse, normalize(-center)) / stretch;
    toEye = normalize(float3(toEye.x, max(toEye.y, 0.0), toEye.z) + float3(0.0, 1.0e-4, 0.0));
    ImpostorVertexOutput output;
    ImpostorViews(toEye, output.views, output.weights);
    // Le soleil dans le même repère, pour l'ombre de l'arbre sur lui-même ; jamais par-dessous, comme vertexImpostorShadow.
    float3 toSun = TreeRotate(inverse, frame[0].toSun.xyz) / stretch;
    toSun = normalize(float3(toSun.x, max(toSun.y, 0.0), toSun.z) + float3(0.0, 1.0e-4, 0.0));
    ImpostorViews(toSun, output.sunViews, output.sunWeights);
    float3 right;
    float3 up;
    ImpostorBasis(toEye, right, up);
    const float2 corner = float2((vertex & 1u) != 0u ? 1.0 : -1.0, (vertex & 2u) != 0u ? -1.0 : 1.0) * 1.15;
    const float3 local = right * corner.x + up * corner.y;
    output.uv0 = ImpostorUv(output.views.x, local);
    output.uv1 = ImpostorUv(output.views.y, local);
    output.uv2 = ImpostorUv(output.views.z, local);
    output.worldPosition = center + TreeRotate(rotation, local * stretch) * radius;
    output.position = Transform(frame[0].viewProjection, output.worldPosition);
    output.tint = TreeTint(instance);
    output.rotation = rotation;
    output.width = stretch.x;
    output.radius = radius * max(stretch.x, 1.0);
    output.fade = ImpostorFade(center);
    return output;
}

// Dans le G-buffer (GBufferImpostor), éclairé par la passe d'éclairage.
[shader("fragment")]
GBufferOutput fragmentImpostor(ImpostorVertexOutput input)
{
    if (input.fade < 1.0 && ImpostorDither(input.position.xy) >= input.fade) {
        discard;
    }
    float4 color = float4(0.0);
    float4 packed = float4(0.0);
    const float2 uvs[3] = {input.uv0, input.uv1, input.uv2};
    [unroll]
    for (uint k = 0; k < 3; ++k) {
        const uint view = input.views[k];
        // Hors de sa case : le bord, vide (la sphère y est inscrite), plutôt que la case voisine.
        const float2 uv = (float2(view % ImpostorGrid, view / ImpostorGrid) + clamp(uvs[k], 0.002, 0.998)) / float(ImpostorGrid);
        color += SampleMaterial(params.material, uv) * input.weights[k];
        packed += SampleMaterial(params.material + 1, uv) * input.weights[k];
    }
    // Alpha : part de l'arbre dans le texel (les niveaux de mip moyennent la couverture). La couleur et les normales,
    // moyennées avec le fond noir de l'atlas, sont ramenées à celles de l'arbre seul.
    // Couverture tramée autour de 0,5, comme le feuillage de près (AlphaCoverage).
    if (CoverageHidden(AlphaCoverage(color.a, 0.5), input.position.xy)) {
        discard;
    }
    const float coverage = max(color.a, 0.01);
    const float3 base = color.rgb / coverage * input.tint;
    // Normales ramenées par la couverture (alpha de la couleur).
    const float3 treeNormal = normalize(packed.rgb / coverage * 2.0 - 1.0);
    const float3 normal = TreeRotate(input.rotation, normalize(treeNormal / float3(input.width, 1.0, input.width)));
    // Le point de l'arbre vu ici, refait de la profondeur capturée par chaque vue qui l'a (texel exact, sans mip), puis
    // son ombre sur lui-même vers le soleil.
    const uint normals = params.material + 1;
    float3 local = float3(0.0);
    float found = 0.0;
    [unroll]
    for (uint k = 0; k < 3; ++k) {
        const uint view = input.views[k];
        const float depth = materialImages[NonUniformResourceIndex(normals)].Load(ImpostorTexel(normals, view, uvs[k])).a;
        if (depth > 0.0) {
            local += ImpostorPoint(view, uvs[k], depth) * input.weights[k];
            found += input.weights[k];
        }
    }
    // Aucune vue ne l'a au texel près (bord d'une branche) : le plan du carré, par le centre.
    local = found > 0.0 ? local / found : ImpostorPoint(input.views.x, input.uv0, 0.5);
    const float shade = ImpostorSunVisibility(normals, local, treeNormal, input.sunViews, input.sunWeights);
    const DrawData draw = draws[params.draw];
    // Feuillage mat (rugosité 0,8, comme les arbres de près) et immobile. L'ombre de l'arbre sur lui-même retire le
    // soleil ; son rayon, pour lire l'ombre des voisins plus près du soleil (Lighting.slang).
    return GBufferResult(float3(0.0), float2(0.0), base * draw.tint.rgb, GBufferImpostor, normal, normal,
                         float4(draw.surface.z, input.radius / ImpostorRadiusScale, shade, draw.surface.w));
}

// Ombre d'un arbre au loin (cascade params.cascade, forêts au loin) : son imposteur vu du soleil, profondeur seule. Le
// carré fait face au soleil (vu d'en dessous : la vue de l'horizon), la vue la plus proche de sa direction seulement.
struct ImpostorShadowOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD; // dans la case de la vue, comme ImpostorUv
    nointerpolation uint view : VIEW;
};

[shader("vertex")]
ImpostorShadowOutput vertexImpostorShadow(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID)
{
    const FrameData f = frame[0];
    const float4 placement = treeInstances[instance * 2];
    float4 rotation = treeInstances[instance * 2 + 1];
    rotation.w = sqrt(saturate(1.0 - dot(rotation.xyz, rotation.xyz)));
    const float4 sphere = params.color;
    const float width = TreeWidth(placement); // comme vertexImpostor
    const float3 stretch = float3(width, 1.0, width);
    const float3 center = placement.xyz + TreeRotate(rotation, sphere.xyz * stretch * placement.w);
    const float radius = sphere.w * placement.w;
    const float4 inverse = float4(-rotation.xyz, rotation.w);
    float3 toSun = TreeRotate(inverse, f.toSun.xyz) / stretch;
    toSun = normalize(float3(toSun.x, max(toSun.y, 0.0), toSun.z) + float3(0.0, 1.0e-4, 0.0));
    const uint2 nearest = uint2(round((EncodeHemiOctahedron(toSun) * 0.5 + 0.5) * float(ImpostorGrid - 1)));
    float3 right;
    float3 up;
    ImpostorBasis(toSun, right, up);
    const float2 corner = float2((vertex & 1u) != 0u ? 1.0 : -1.0, (vertex & 2u) != 0u ? -1.0 : 1.0) * 1.15;
    const float3 local = right * corner.x + up * corner.y;
    ImpostorShadowOutput output;
    output.view = nearest.y * ImpostorGrid + nearest.x;
    output.uv = ImpostorUv(output.view, local);
    const uint c = params.cascade;
    float4 m[4] = {f.cascades[c * 4 + 0], f.cascades[c * 4 + 1], f.cascades[c * 4 + 2], f.cascades[c * 4 + 3]};
    output.position = Transform(m, center + TreeRotate(rotation, local * stretch) * radius);
    return output;
}

[shader("fragment")]
void fragmentImpostorShadow(ImpostorShadowOutput input)
{
    const float2 uv = (float2(input.view % ImpostorGrid, input.view / ImpostorGrid) + clamp(input.uv, 0.002, 0.998))
                    / float(ImpostorGrid);
    // Niveau 1 fixe : les mips lointains diluent l'alpha des branches fines et l'ombre des conifères disparaissait.
    if (materialImages[NonUniformResourceIndex(params.material)].SampleLevel(uv, 1.0).a < 0.35) {
        discard;
    }
}
