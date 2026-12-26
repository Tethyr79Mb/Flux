// Flamme d'un réacteur (ThrusterComponent) : une torche de gaz lumineux, sans particules, qui brûle dans la tuyère et en
// dépasse à forte poussée. On dessine la boîte de ce qui dépasse, posée contre la sortie ; chaque pixel suit le rayon de
// la caméra dans la boîte et, s'il passe par l'ouverture, continue dans la tuyère jusqu'à sa paroi ou son fond, calculés
// ici (un cylindre). Le gaz est donc vu en profondeur sans jamais traverser la coque. Dehors la lumière s'ajoute à ce
// qui est derrière ; dans l'ouverture elle le cache, sinon le fond du modèle, émissif, garderait sa couleur en warp.
// Repère de la boîte : x et y de -1 à 1 sur sa largeur et sa hauteur, z de 0 (la sortie de la tuyère) à 1.

#include "ToneCurve.slang"

// Doit correspondre à FlameParams dans ThrusterRenderer.cpp : 128 octets, une flamme par appel de dessin.
struct FlameParams
{
    float4 boxToClip[4]; // repère normalisé de la boîte -> clip space, par colonnes (comme Math::Matrix4f)
    float4 camera;       // xyz : caméra dans le repère normalisé ; w : temps (s)
    float4 color;        // rgb : couleur x éclat ; w : poussée (0 à 1)
    float4 size;         // xyz : demi-largeur, demi-hauteur et longueur de la boîte (m) ; w : sortie de la tuyère dans la boîte (< 1)
    float4 options;      // x : graine ; y : numéro de l'image pour le bruit ; z : pré-exposition ; w : profondeur (diamètres)
};
[[vk::push_constant]] ConstantBuffer<FlameParams> flame;

struct VertexOutput
{
    float4 position : SV_Position;
    float3 box      : TEXCOORD; // point de la face dans le repère normalisé
};

// Les 36 sommets des 12 triangles de la boîte, sans buffer : coins de -1 à 1 en x, y et de 0 à 1 en z.
static const uint BoxCorners[36] = {
    0, 2, 1, 1, 2, 3, // -x
    4, 5, 6, 5, 7, 6, // +x
    0, 1, 4, 1, 5, 4, // -y
    2, 6, 3, 3, 6, 7, // +y
    0, 4, 2, 2, 4, 6, // -z
    1, 3, 5, 3, 7, 5, // +z
};

[shader("vertex")]
VertexOutput vertexMain(uint vertexId : SV_VulkanVertexID)
{
    const uint corner = BoxCorners[vertexId];
    const float3 box = float3((corner & 4) != 0 ? 1.0 : -1.0, (corner & 2) != 0 ? 1.0 : -1.0, (corner & 1) != 0 ? 1.0 : 0.0);
    VertexOutput output;
    output.position = flame.boxToClip[0] * box.x + flame.boxToClip[1] * box.y + flame.boxToClip[2] * box.z + flame.boxToClip[3];
    output.box = box;
    return output;
}

// Hasard d'une case du bruit : un seul mélange, assez bon pour un gaz qui défile.
float HashCell(int3 c, uint seed)
{
    uint h = uint(c.x) * 0x8da6b343u ^ uint(c.y) * 0xd8163841u ^ uint(c.z) * 0xcb1ab31fu ^ seed;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    return float(((h ^ (h >> 13)) >> 8) & 0xffffu) * (1.0 / 65535.0);
}

float ValueNoise(float3 p, uint seed)
{
    const float3 cell = floor(p);
    const int3 c = int3(cell);
    const float3 f = p - cell;
    const float3 t = f * f * (3.0 - 2.0 * f);
    const float4 near = float4(HashCell(c, seed), HashCell(c + int3(1, 0, 0), seed), HashCell(c + int3(0, 1, 0), seed),
                               HashCell(c + int3(1, 1, 0), seed));
    const float4 far = float4(HashCell(c + int3(0, 0, 1), seed), HashCell(c + int3(1, 0, 1), seed),
                              HashCell(c + int3(0, 1, 1), seed), HashCell(c + int3(1, 1, 1), seed));
    const float4 slice = lerp(near, far, t.z);
    return lerp(lerp(slice.x, slice.y, t.x), lerp(slice.z, slice.w, t.x), t.y);
}

// Distance à l'axe, 1 sur le bord : cercle (exposant 2) ou rectangle aux coins arrondis (exposant élevé).
float Section(float2 q, float exponent)
{
    const float2 a = max(abs(q), 1.0e-4);
    return pow(pow(a.x, exponent) + pow(a.y, exponent), 1.0 / exponent);
}

// Moins de pas laissent voir le tramage de leur départ en fines hachures, de près et en FSR (essayé : 8 et 14).
static const float StepsPerDiameter = 12.0;
static const int MinSteps = 6;
static const int MaxSteps = 20;

// Lumière émise par diamètre traversé (avant la couleur) : x cœur blanc, y gaz coloré, z franges des langues. q : place
// dans la section, en rayons de la tuyère ; s : distance à la sortie, en diamètres (négative dedans).
float3 Emission(float2 q, float s, float outside, float depth, float throttle, float time, uint seed, float flat)
{
    // Au ralenti, la flamme se retire au fond de la tuyère.
    const float end = lerp(-0.45 * depth, outside, throttle);
    const float t = (s + depth) / (depth + end); // 0 au fond, 1 au bout
    if (t >= 1.0) {
        return float3(0.0);
    }
    // Une tuyère rectangulaire fait une flamme plate, qui s'arrondit à la sortie.
    const float radius = Section(q, lerp(2.0, 3.0, flat * (1.0 - smoothstep(0.0, 0.3, s))));

    // Chaque filet de gaz a sa propre longueur : plus court loin de l'axe, et selon le bruit (plus bas). Une même fin pour
    // tous couperait la flamme net, sur un plan. Toujours éteint à t = 1, le bout de la boîte.
    const float reached = t * (1.0 + 0.6 * radius * radius);
    if (reached >= 1.0) {
        return float3(0.0);
    }

    // Trop loin de l'axe pour qu'aucun bruit y mette du gaz (turbulence nulle : le plus favorable) : rien à calculer.
    const float closest = saturate((reached - 0.35) / 0.65);
    const float edge = lerp(0.62, 0.95, smoothstep(0.0, 0.5, t)) * lerp(1.0, 0.7, closest);
    const float r = radius / edge;
    const float erosion = lerp(1.6, 3.6, t);
    const float solid = 1.0 - r * r;
    if (solid - 0.45 * closest * closest + 0.33 * erosion <= 0.0) {
        return float3(0.0);
    }

    // Trois octaves qui filent vers l'arrière, chacune tordue par la précédente : des langues, pas un nuage.
    const float speed = lerp(2.0, 7.0, throttle) * time;
    const float n0 = ValueNoise(float3(q * 1.7, s * 1.2 - speed * 0.8), seed);
    const float n1 = ValueNoise(float3(q * 3.6 + (n0 - 0.5) * 3.0, s * 1.8 - speed * 1.15), seed + 7);
    const float burnt = min(reached + t * (0.3 * n0 + 0.5 * n1), 1.0); // 0 au fond, 1 au bout de ce filet
    const float tip = saturate((burnt - 0.35) / 0.65);
    const float n2 = ValueNoise(float3(q * 8.0 + (n1 - 0.5) * 2.6, s * 3.0 - speed * 1.5), seed + 19);
    const float turbulence = n0 * 0.3 + n1 * 0.42 + n2 * 0.28;

    // Corps de la flamme, rongé par le bruit de plus en plus vers le bout.
    const float body = solid - 0.45 * tip * tip - (turbulence - 0.33) * erosion;
    const float gas = smoothstep(0.0, 0.45, body);
    const float core = smoothstep(0.45, 1.05, body) * lerp(1.0, 0.35, t);
    const float fringe = gas * (1.0 - smoothstep(0.10, 0.6, body));
    // Plus dense dehors, où le trajet est court : sinon ce qui dépasse disparaît devant un ciel de jour.
    // Éteint aussi avant le bord de la boîte, un quart plus large que la tuyère.
    const float fade = (1.0 - smoothstep(0.5, 1.0, burnt)) * (1.0 - smoothstep(1.0, 1.2, radius)) * lerp(1.0, 1.8, smoothstep(0.0, 0.25, s));
    return float3(core * 4.0, gas * (0.10 + 1.3 * n1 * n1) * 1.7, fringe * t * t * 1.3) * fade;
}

// Le trajet d'un pixel dans la flamme, dans le repère de la tuyère : x et y en rayons, z en diamètres.
struct FlameRay
{
    float3 origin;
    float3 direction;
    float start;
    float end;
    float outside;   // longueur de ce qui dépasse
    float flat;      // 0 : tuyère ronde ; 1 : rectangulaire (au moins deux fois plus large que haute, ou l'inverse)
    float open;      // le rayon passe par l'ouverture : 1, estompé à son bord
    float wallDepth; // où il touche la paroi, de 0 (la sortie) à 1 (le fond)
    float2 wall;
};

FlameRay TraceFlame(VertexOutput input)
{
    // Le pixel est sur la face où le rayon entre dans la boîte (1 : ce point) ; caméra dans la boîte : sur la face de
    // sortie. Les autres faces ne comptent pas, sinon la flamme serait ajoutée deux fois.
    const float3 ray = input.box - flame.camera.xyz;
    const float3 inverse = 1.0 / ray;
    const float3 t0 = (float3(-1.0, -1.0, 0.0) - flame.camera.xyz) * inverse;
    const float3 t1 = (float3(1.0, 1.0, 1.0) - flame.camera.xyz) * inverse;
    const float3 near = min(t0, t1);
    const float3 far = max(t0, t1);
    const float enter = max(max(near.x, near.y), near.z);
    const float leave = min(min(far.x, far.y), far.z);
    if (enter > 0.0 ? abs(enter - 1.0) > 0.01 : abs(leave - 1.0) > 0.01) {
        discard;
    }

    // Diamètre moyen : une tuyère plate en a deux.
    const float diameter = 2.0 * sqrt(flame.size.x * flame.size.y) * flame.size.w;
    const float outside = flame.size.z / diameter;
    const float depth = flame.options.w;
    const float3 scale = float3(float2(1.0 / flame.size.w), outside);
    const float3 origin = flame.camera.xyz * scale;
    const float3 direction = ray * scale;
    const float flat = saturate(max(flame.size.x, flame.size.y) / min(flame.size.x, flame.size.y) - 1.0);

    // Dehors : le cylindre autour de la flamme, sans les coins vides de la boîte (gardés pour une tuyère plate).
    const float bound = lerp(1.2, 1.8, flat);
    const float a = max(dot(direction.xy, direction.xy), 1.0e-12);
    const float b = dot(origin.xy, direction.xy);
    const float distance2 = dot(origin.xy, origin.xy);
    const float outer = b * b - a * (distance2 - bound * bound);
    if (outer <= 0.0) {
        discard;
    }
    const float mouth = -origin.z / direction.z; // où le rayon coupe le plan de la sortie
    const float top = (outside - origin.z) / direction.z;
    const float start = max(max(min(mouth, top), (-b - sqrt(outer)) / a), 0.0);
    float end = min(max(mouth, top), (-b + sqrt(outer)) / a);
    if (end <= start) {
        discard;
    }

    // Par l'ouverture : on continue dans la tuyère, jusqu'à sa paroi ou son fond.
    float open = 0.0;
    float wallDepth = 0.0;
    float2 wall = float2(0.0);
    if (direction.z < 0.0 && mouth >= start && mouth <= end * 1.0001) {
        // Bord estompé pour une tuyère plate : son carénage n'épouse jamais tout à fait le rectangle.
        open = 1.0 - smoothstep(lerp(0.98, 0.72, flat), 1.05, Section(origin.xy + direction.xy * mouth, lerp(2.0, 8.0, flat)));
        if (open > 0.0) {
            const float bottom = (-depth - origin.z) / direction.z;
            float side = (-b + sqrt(max(b * b - a * (distance2 - 1.0), 0.0))) / a;
            if (flat > 0.5) {
                const float2 sides = (sign(direction.xy) - origin.xy) / direction.xy;
                side = min(sides.x, sides.y);
            }
            end = max(min(bottom, side), mouth);
            const float3 hit = origin + direction * end;
            wall = hit.xy;
            wallDepth = saturate(-hit.z / depth);
        }
    }

    FlameRay result;
    result.origin = origin;
    result.direction = direction;
    result.start = start;
    result.end = end;
    result.outside = outside;
    result.flat = flat;
    result.open = open;
    result.wallDepth = wallDepth;
    result.wall = wall;
    return result;
}

// La flamme est réglée pour l'image finale (1 - exp(-x) : de 0 au blanc) ; l'image de la scène est en lumière
// linéaire, avant la courbe de tons (ToneCurve.slang). On écrit la lumière qui, après cette courbe et à l'exposition 1,
// redonne la même couleur sur un fond noir ; sur un fond clair, elle s'y ajoute en lumière, comme le reste. Avec
// l'exposition automatique, elle pâlit en plein jour, comme une vraie lumière ; dans le noir, voir MaxExposure.
// rgb : la lumière ; a : part cachée de ce qui est derrière (dans l'ouverture de la tuyère).
// Le noir de la courbe n'est pas une lumière nulle : sans l'ôter, tout le volume autour de la flamme, même vide, se
// voyait dans un hangar, où l'exposition le multiplie par cent.
static const float BlackLight = 2.185e-04;

float4 FlameLight(VertexOutput input)
{
    const FlameRay ray = TraceFlame(input);
    const float depth = flame.options.w;
    const uint seed = asuint(flame.options.x);
    const float throttle = flame.color.w;
    const float brightest = max(flame.color.r, max(flame.color.g, flame.color.b));
    if (brightest <= 0.0) {
        return float4(float3(0.0), ray.open); // éteint : une tuyère noire, sans parcourir le gaz
    }
    // Pas selon la longueur traversée : une flamme vue de côté en demande moins que vue dans l'axe.
    const float path = length(ray.direction * float3(0.5, 0.5, 1.0)) * (ray.end - ray.start);
    const int steps = clamp(int(ceil(path * StepsPerDiameter)), MinSteps, MaxSteps);
    const float stepLength = (ray.end - ray.start) / steps;
    // Départ décalé d'un pixel à l'autre et d'une image à l'autre : l'anticrénelage temporel fond les pas.
    const float2 pixel = floor(input.position.xy) + 5.588238 * flame.options.y;
    const float jitter = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
    float3 sum = float3(0.0);
    for (int i = 0; i < steps; ++i) {
        const float3 p = ray.origin + ray.direction * (ray.start + (i + jitter) * stepLength);
        sum += Emission(p.xy, p.z, ray.outside, depth, throttle, flame.camera.w, seed, ray.flat);
    }
    sum *= path / steps * lerp(0.6, 1.0, throttle); // au ralenti, une lueur : la poussée doit se voir de derrière

    // Gaz d'une teinte plus franche que la couleur choisie, que la courbe de tons délaverait ; cœur presque blanc ;
    // franges tirant vers le rose (flamme froide) ou l'orange (flamme chaude).
    const float peak = max(brightest, 1.0e-3);
    const float3 chosen = flame.color.rgb / peak;
    const float3 tint = pow(chosen, 1.7);
    const float3 warm = lerp(float3(1.0, 0.22, 0.35), float3(1.0, 0.36, 0.05), smoothstep(-0.2, 0.2, chosen.r - chosen.b));
    float3 light = tint * (1.5 * sum.y + 2.0 * sum.x) + lerp(tint, warm, 0.45) * 0.9 * sum.z
                 + lerp(float3(1.0), chosen, 0.3) * 1.8 * sum.x * sum.x;
    // Tuyère chauffée : sombre à la sortie, claire vers le fond, incandescent en son centre. La lueur s'éteint avant la
    // jonction du fond et de la paroi, sinon le fond se découperait en disque (ou en panneau, tuyère rectangulaire).
    const float glow = 1.0 - smoothstep(0.0, 1.0, Section(ray.wall, 2.0));
    const float heat = ray.wallDepth * ray.wallDepth * lerp(0.35, 1.0, glow);
    light += ray.open * lerp(0.2, 1.0, throttle)
           * (float3(1.0, 0.42, 0.18) * 0.03 * heat + tint * (0.03 + 0.30 * heat)
              + smoothstep(0.93, 1.0, ray.wallDepth) * glow * (tint * 0.6 + lerp(float3(1.0), chosen, 0.25) * 2.2 * glow * glow));
    light *= peak;
    // Ce qui dépasse voile aussi le fond, pour garder sa couleur devant un ciel de jour.
    const float veil = 0.75 * saturate(2.0 * brightest) * (1.0 - exp(-2.0 * (sum.x + sum.y + sum.z)));
    const float3 scene = max(InverseToneMap(min(1.0 - exp(-light * 1.15), 0.999)) - BlackLight, 0.0);
    return float4(scene, max(veil, ray.open * lerp(1.0, lerp(0.96, 0.985, throttle), saturate(2.0 * brightest))));
}

// L'exposition au-delà de laquelle la flamme ne s'éclaircit plus. Un hangar est cent fois moins éclairé que le plein
// soleil : exposée comme lui, la flamme au ralenti y devenait un disque blanc uni.
static const float MaxExposure = 2.0;

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    const float4 light = FlameLight(input);
    return float4(light.rgb * min(flame.options.z, MaxExposure), light.a); // pré-exposition (Radiance dans Mesh.slang)
}

// Masque réactif de FSR (ThrusterRenderer::DrawReactive) : le gaz remue d'une image à l'autre sans que le mouvement de
// la scène le dise ; là où la flamme brille, FSR suit l'image du moment au lieu d'en laisser une traînée. Une place
// approchée suffit : le gaz n'est pas parcouru une deuxième fois (il coûtait autant que la flamme elle-même).
// À moitié seulement : FSR garde assez d'images pour fondre le tramage des pas.
static const float ReactiveStrength = 0.5;

[shader("fragment")]
float4 fragmentReactive(VertexOutput input) : SV_Target
{
    const FlameRay ray = TraceFlame(input);
    const float throttle = flame.color.w;
    // Dehors : le point du trajet le plus proche de l'axe, dans une flamme sans bruit.
    const float a = max(dot(ray.direction.xy, ray.direction.xy), 1.0e-12);
    const float nearest = clamp(-dot(ray.origin.xy, ray.direction.xy) / a, ray.start, ray.end);
    const float3 p = ray.origin + ray.direction * nearest;
    const float tip = lerp(-0.45 * flame.options.w, ray.outside, throttle);
    const float plume = (1.0 - smoothstep(0.6, 1.2, length(p.xy))) * (1.0 - smoothstep(0.6 * tip, max(tip, 0.01), p.z));
    return float4(ReactiveStrength * saturate(max(ray.open, plume)) * saturate(max(flame.color.r, max(flame.color.g, flame.color.b))), 0.0, 0.0, 0.0);
}
