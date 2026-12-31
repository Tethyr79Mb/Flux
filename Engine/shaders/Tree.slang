// Arbres des planètes vus de près (vrais modèles) : sommets, pré-passe du feuillage, G-buffer et ombre ; au loin,
// TreeImpostor.slang. Morceau de Mesh.slang, inclus par lui seul.

// Sommet d'un arbre des planètes (VegetationRenderer) : tourné et agrandi selon son arbre, et balancé par le vent
// d'autant plus qu'il est haut (rien au pied du tronc). Les arbres sont immobiles : leur mouvement propre est nul.
float3 TreeRotate(float4 q, float3 v)
{
    return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

// Normale du sol sous l'arbre dans son repère (x et z ; y vers le haut), rangée par computeCull (PackTree,
// Vegetation.slang) dans le w de sa rotation.
float2 TreeGround(float packed)
{
    const uint bits = asuint(packed);
    return (float2(float((bits >> 7) & 127u), float(bits & 127u)) / 127.0 - 0.5) * 1.5;
}

// Hauteur (m, à la taille du modèle) sous laquelle le modèle suit la pente du sol : pied du tronc.
static const float TreeGroundBlend = 1.5;

// Largeur de l'arbre (x celle du modèle) et écart de couleur, rangés dans les derniers bits de sa taille (PackScale,
// Vegetation.slang).
float TreeWidth(float4 placement)
{
    return 0.5 + float((asuint(placement.w) >> 5) & 127u) / 128.0;
}

float TreeHue(float4 placement)
{
    return float(asuint(placement.w) & 31u) / 31.0 - 0.5;
}

float3 TreePosition(float4 placement, float3 position, out float4 rotation, uint instance)
{
    // Rotation rangée sans w (positif, voir computeScatter) : w porte la teinte et la pente du sol (PackTree).
    rotation = treeInstances[instance * 2 + 1];
    position.xz *= TreeWidth(placement);
    // Le tronc ne suit pas la pente ; le bas du modèle descend ou monte jusqu'au plan du sol (sans quoi, sur une pente,
    // le pied du tronc flotte côté aval). Le décalage s'efface en montant le tronc.
    const float2 ground = TreeGround(rotation.w);
    const float groundY = sqrt(max(1.0 - dot(ground, ground), 0.25));
    position.y -= dot(ground, position.xz) / groundY * (1.0 - smoothstep(0.0, TreeGroundBlend, position.y));
    rotation.w = sqrt(saturate(1.0 - dot(rotation.xyz, rotation.xyz)));
    // Phase propre à chaque arbre (sa taille est tirée au hasard) : la forêt ne bat pas en mesure.
    const float phase = frac(placement.w * 97.31) * 6.2831853;
    const float time = frame[0].cameraForward.w;
    const float bend = max(position.y, 0.0) * 0.08;
    const float2 sway = float2(sin(time * 1.1 + phase), sin(time * 0.9 + phase * 1.7)) * 0.12
                      + float2(sin(time * 2.7 + phase * 2.3), sin(time * 3.1 + phase)) * 0.03;
    position.xz += sway * (bend * bend);
    return placement.xyz + TreeRotate(rotation, position * placement.w);
}

// Arbres : écrits dans le G-buffer ; l'air et l'ombre des nuages viennent de la passe d'éclairage, une fois par pixel
// visible (le feuillage à seuil d'alpha se recouvre beaucoup : au pixel de l'arbre, ils coûtaient plus que lui).
struct TreeVertexOutput
{
    VertexOutput base;
    nointerpolation float3 tint : TINT; // de l'arbre (TreeTint)
};

// Teinte d'un arbre : écart de -0,5 à 0,5 tiré par computeCull (TreeSpecies::tint) ; plus clair et plus jaune d'un
// côté, plus sombre et plus bleu de l'autre. Un second écart, à clarté presque égale, va du vert froid au vert roux.
float3 TreeTint(uint instance)
{
    const float v = float((asuint(treeInstances[instance * 2 + 1].w) >> 14) & 31u) / 31.0 - 0.5;
    const float h = TreeHue(treeInstances[instance * 2]);
    return float3(1.0 + 0.9 * v, 1.0 + 0.6 * v, 1.0 - 0.1 * v) * float3(1.0 + 0.6 * h, 1.0 - 0.1 * h, 1.0 - 0.6 * h);
}

// Position à l'écran d'un sommet d'arbre : la même suite de calculs pour la pré-passe de profondeur (vertexTreeDepth)
// et l'éclairage (vertexTree), qui ne garde que les pixels de même profondeur.
float4 TreeClipPosition(float3 position, uint instance, out float3 worldPosition, out float4 rotation)
{
    worldPosition = TreePosition(treeInstances[instance * 2], position, rotation, instance);
    return Transform(frame[0].viewProjection, worldPosition);
}

[shader("vertex")]
TreeVertexOutput vertexTree(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    float4 rotation;
    TreeVertexOutput tree;
    VertexOutput output;
    output.draw = params.draw;
    output.material = params.material;
    output.position = TreeClipPosition(input.position, instance, output.worldPosition, rotation);
    const float width = TreeWidth(treeInstances[instance * 2]);
    output.normal = TreeRotate(rotation, normalize(input.normal / float3(width, 1.0, width)));
    output.uv = input.uv;
    const FrameData f = frame[0];
    output.previousClip = Transform(f.previousViewProjection, output.worldPosition + f.cameraDelta.xyz);
    output.staticClip = output.previousClip;
    tree.base = output;
    tree.tint = TreeTint(instance);
    return tree;
}

// Pré-passe du feuillage : profondeur seule, pixels sous le seuil d'alpha jetés (fragmentShadow). Le feuillage se
// recouvre beaucoup, et avec son seuil d'alpha le GPU ne peut pas écarter d'avance les pixels cachés : chaque couche
// était éclairée en entier. Après elle, fragmentTree n'éclaire que la feuille visible (même profondeur), une fois.
[shader("vertex")]
ShadowOutput vertexTreeDepth(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    float3 worldPosition;
    float4 rotation;
    ShadowOutput output;
    output.position = TreeClipPosition(input.position, instance, worldPosition, rotation);
    output.uv = input.uv;
    output.material = params.material;
    return output;
}

[shader("vertex")]
ShadowOutput vertexTreeShadow(VertexInput input, uint instance : SV_VulkanInstanceID)
{
    const FrameData f = frame[0];
    const uint c = params.cascade;
    float4 m[4] = {f.cascades[c * 4 + 0], f.cascades[c * 4 + 1], f.cascades[c * 4 + 2], f.cascades[c * 4 + 3]};
    float4 rotation;
    ShadowOutput output;
    output.position = Transform(m, TreePosition(treeInstances[instance * 2], input.position, rotation, instance));
    output.uv = input.uv;
    output.material = params.material;
    return output;
}

// Pré-passe du feuillage (vertexTreeDepth) : la même couverture tramée que fragmentTree, un peu plus stricte (margin)
// pour que tout pixel gardé ici le soit aussi là-bas, sans quoi la feuille de devant, trouvée par la pré-passe mais
// jetée à l'éclairage, laisserait un trou. L'inverse ne coûte qu'un pixel éclairé en trop, ou rien devant le ciel : sans
// profondeur, computeLighting le saute. Les cartes d'ombres gardent le seuil net (fragmentShadow) : une ombre tramée
// grésillerait sous le filtrage.
[shader("fragment")]
void fragmentTreeDepth(ShadowOutput input)
{
    const MaterialData material = materials[input.material];
    const float alpha = SampleMaterialView(material.baseColorImage, input.uv).a * material.color.a;
    if (CoverageHidden(AlphaCoverage(alpha, material.alphaCutoff), input.position.xy, 1.0 / 64.0)) {
        discard;
    }
}

// Feuillage des arbres (vertexTree) : ses normales pointent vers l'extérieur de la couronne des deux côtés d'une carte
// (éclairage doux, en volume) ; les retourner sur la face arrière assombrirait une moitié de l'arbre. Après la
// pré-passe (vertexTreeDepth), les feuilles cachées sont écartées avant ce programme (profondeur testée sans être
// écrite : le seuil d'alpha ne l'empêche pas). Le seuil reste nécessaire : là où la carte est transparente, la
// profondeur est celle de ce qui est derrière, plus loin, et la carte entière serait dessinée.
// Dans le G-buffer, comme les modèles (GBufferFoliage).
[shader("fragment")]
GBufferOutput fragmentTree(TreeVertexOutput input)
{
    return MeshGBuffer(input.base, true, true, input.tint, true);
}

// Écorce des arbres : opaque, sans seuil.
[shader("fragment")]
GBufferOutput fragmentTreeOpaque(TreeVertexOutput input, bool frontFacing : SV_IsFrontFace)
{
    return MeshGBuffer(input.base, frontFacing, false, input.tint);
}
