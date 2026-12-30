// Touffes peintes sur le sol d'une pelouse instanciée, là où il ne reste presque plus de brins (vue de haut) : partagées
// par la pelouse à plat (LawnTest.slang) et le sol des planètes (PlanetGround.slang). Inclus après GroundCover.slang.

uint LawnHash(int2 cell, uint salt)
{
    return GroundHash(uint(cell.x) * 0x8DA6B343u ^ GroundHash(uint(cell.y) * 0xD8163841u + salt));
}

// Bruit de valeur lissé, de 0 à 1.
float LawnNoise(float2 p, uint salt)
{
    const float2 base = floor(p);
    const float2 f = p - base;
    const float2 w = f * f * (3.0 - 2.0 * f);
    const int2 c = int2(base);
    return lerp(lerp(GroundRandom(LawnHash(c, salt)).x, GroundRandom(LawnHash(c + int2(1, 0), salt)).x, w.x),
                lerp(GroundRandom(LawnHash(c + int2(0, 1), salt)).x, GroundRandom(LawnHash(c + int2(1, 1), salt)).x, w.x), w.y);
}

static const float LawnTuftCell = 0.16; // m : une touffe, à la densité par défaut (40 par m²)

// Touffes peintes sur le sol, 2^level fois plus grandes que nature : x, hauteur (0 entre elles, 1 au milieu) ; y et z, le
// hasard de la touffe (sécheresse, clarté).
float3 LawnPaintedTuft(float2 place, uint level)
{
    // Grille tournée d'un angle à chaque taille : alignée, ses rangées se verraient de loin.
    float2 turn;
    sincos(0.6 + 1.1 * float(level), turn.x, turn.y);
    float2 p = float2(turn.y * place.x - turn.x * place.y, turn.x * place.x + turn.y * place.y) / (LawnTuftCell * float(1u << level));
    // Bords déchiquetés : des ronds nets feraient des pastilles.
    p += 0.8 * (float2(LawnNoise(p * 2.7, 81u), LawnNoise(p * 2.7, 82u)) - 0.5);
    const int2 first = int2(floor(p - 0.5));
    float3 best = float3(0.0, 0.5, 0.5);
    for (int k = 0; k < 4; ++k) {
        const int2 cell = first + int2(k & 1, k >> 1);
        const uint seed = LawnHash(cell, 71u + level);
        const float2 a = GroundRandom(seed);
        const float2 b = GroundRandom(seed + 1u);
        const float2 d = p - (float2(cell) + 0.2 + 0.6 * a);
        const float height = saturate(1.0 - dot(d, d) / lerp(0.3, 0.75, b.x)) * lerp(0.6, 1.0, b.x);
        if (height > best.x) {
            best = float3(height, frac(b.y * 7.0 + a.x), b.y);
        }
    }
    return best;
}

static const float LawnThatchShade = 0.35; // clarté du sol entre les touffes, de près, par rapport au pré

// Ce que la pelouse instanciée d'une planète change au sol sous elle (multiplie la couleur du pré) : de près, l'ombre
// entre les touffes ; au-delà de `full`, où ses brins se raréfient (LawnFar), leur dessin, effacé quand les touffes peintes
// deviennent plus grandes que celles d'un vrai pré : la couleur moyenne, qui se prolonge au-delà de la portée.
float3 LawnGroundTint(float full, float3 ground, float3 up, float distance)
{
    // À plat sur la face la plus proche : étirées de moins de deux fois, sans fondu de projections.
    const float3 facing = abs(up);
    const float2 place = facing.y >= max(facing.x, facing.z) ? ground.xz : facing.x >= facing.z ? ground.yz : ground.xy;
    const float3 dx = ddx(ground);
    const float3 dy = ddy(ground);
    const float far = smoothstep(full, 6.0 * full, distance);
    // Trois pixels par touffe au moins.
    const float pixel = sqrt(max(length(dx), 1.0e-5) * max(length(dy), 1.0e-5));
    const float level = clamp(log2(3.0 * pixel / LawnTuftCell), 0.0, 6.0);
    const float strength = far * (1.0 - smoothstep(3.0, 5.0, level));
    float3 painted = float3(1.0);
    if (strength > 0.0) {
        const float3 tuft = lerp(LawnPaintedTuft(place, uint(level)), LawnPaintedTuft(place, uint(level) + 1u),
                                 smoothstep(0.1, 0.9, frac(level)));
        const float3 dry = lerp(float3(1.0), float3(1.6, 1.25, 0.7), 0.7 * smoothstep(0.75, 0.95, tuft.y));
        painted = dry * (lerp(0.15, 1.8, tuft.x) * lerp(0.75, 1.25, tuft.z)); // 1 en moyenne
    }
    return lerp(float3(lerp(LawnThatchShade, 1.0, far)), painted, strength);
}
