// Sommets des tuiles de planète en 32 octets (8 mots) au lieu de 60 : moins de mémoire vidéo et de cache par sommet.
// Écrits par PlanetTile.slang (et pour les rubans des rivières par PackTileVertex sur le CPU, PlanetTileCompute.hpp),
// lus par Mesh.slang (vertexPlanet, vertexShadowPlanet, vertexOcean), PlanetMesh.slang et Grass.slang.
// Position et glissement en 16 bits dans la boîte de leur tuile (TileBox) : un pas de 1/65535 de la boîte, moins d'un
// millimètre près du sol, quelques mètres sur les tuiles de milliers de km vues de loin ; les jupes cachent l'écart entre
// deux tuiles voisines. Normales en octaèdre sur 16 bits chacune (mieux qu'un centième de degré).
// Mots : 0 : x | y << 16 ; 1 : z | glissement x << 16 ; 2 : glissement y | z << 16 ; 3 : normale ; 4 : normale de la
// parente ; 5 : zones du relief (PackZones, bits du float) ; 6 : sol (PackGround, bits du float) ; 7 : surface d'un lac
// au-dessus du sommet (float, NoLakeDepth loin des lacs).
#pragma once

static const uint TileVertexWords = 8;

// Doit correspondre à Planetology::TileBox : position = low + q * step (q de 0 à 65535), glissement = s * morphStep (s de
// -32767 à 32767). Rangée en deux float4 : (low, morphStep), (step, -). morphStep négatif : position en float dans les
// mots 0 à 2, sans glissement (rubans des rivières : 16 km de large, 16 bits n'y laisseraient que 25 cm).
struct TileBox
{
    float3 low;
    float3 step;
    float morphStep;
};

// Un sommet décodé, comme ModelVertex et MorphVertex sur le CPU : uv porte les zones (x) et le sol (y).
struct TileVertexData
{
    float3 position;
    float3 normal;
    float2 uv;
    float3 morphOffset;
    float3 morphNormal;
    float lake;
};

TileBox MakeTileBox(float4 first, float4 second)
{
    TileBox box;
    box.low = first.xyz;
    box.morphStep = first.w;
    box.step = second.xyz;
    return box;
}

// Direction unitaire en deux fois 16 bits (octaèdre déplié, comme EncodeOctahedron d'Octahedron.slang).
uint PackTileNormal(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    const float2 side = float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    const float2 e = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * side;
    const uint2 q = uint2(round(saturate(e * 0.5 + 0.5) * 65535.0));
    return q.x | (q.y << 16);
}

float3 UnpackTileNormal(uint packed)
{
    const float2 e = float2(packed & 0xFFFFu, packed >> 16) * (2.0 / 65535.0) - 1.0;
    float3 n = float3(e, 1.0 - abs(e.x) - abs(e.y));
    const float fold = saturate(-n.z);
    n.x += n.x >= 0.0 ? -fold : fold;
    n.y += n.y >= 0.0 ? -fold : fold;
    return normalize(n);
}

bool IsFloatBox(TileBox box) { return box.morphStep < 0.0; }

void PackTileVertex(TileBox box, TileVertexData v, out uint4 a, out uint4 b)
{
    const uint3 p = uint3(clamp(round((v.position - box.low) / max(box.step, 1.0e-30)), 0.0, 65535.0));
    const uint3 m = uint3(clamp(round(v.morphOffset / max(box.morphStep, 1.0e-30)), -32767.0, 32767.0) + 32767.0);
    a = IsFloatBox(box) ? uint4(asuint(v.position), PackTileNormal(v.normal))
                        : uint4(p.x | (p.y << 16), p.z | (m.x << 16), m.y | (m.z << 16), PackTileNormal(v.normal));
    b = uint4(PackTileNormal(v.morphNormal), asuint(v.uv.x), asuint(v.uv.y), asuint(v.lake));
}

float3 TilePosition(TileBox box, uint4 a)
{
    return IsFloatBox(box) ? asfloat(a.xyz) : box.low + float3(a.x & 0xFFFFu, a.x >> 16, a.y & 0xFFFFu) * box.step;
}

float3 TileMorphOffset(TileBox box, uint4 a)
{
    return IsFloatBox(box) ? float3(0.0) : (float3(a.y >> 16, a.z & 0xFFFFu, a.z >> 16) - 32767.0) * box.morphStep;
}

TileVertexData UnpackTileVertex(TileBox box, uint4 a, uint4 b)
{
    TileVertexData v;
    v.position = TilePosition(box, a);
    v.normal = UnpackTileNormal(a.w);
    v.uv = float2(asfloat(b.y), asfloat(b.z));
    v.morphOffset = TileMorphOffset(box, a);
    v.morphNormal = UnpackTileNormal(b.x);
    v.lake = asfloat(b.w);
    return v;
}
