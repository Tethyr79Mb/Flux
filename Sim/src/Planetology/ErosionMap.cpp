#include "Flux/Planetology/ErosionMap.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <fstream>
#include <future>
#include <limits>
#include <mutex>
#include <numbers>
#include <span>
#include <system_error>
#include <thread>
#include <unordered_map>

namespace Flux::Planetology {
    namespace {
        // Change dès que le calcul change : les cartes en cache d'avant sont alors refaites.
        constexpr std::uint32_t MethodVersion = 14;
        constexpr std::uint32_t FileMagic = 0x52455846u; // « FXER »
        constexpr double QuarterPi = std::numbers::pi / 4.0;
        // Arrondi des hauteurs de départ (m) : efface l'écart d'exp, pow ou sin d'une bibliothèque à l'autre.
        constexpr double HeightStep = 1.0 / 16.0;
        // Pente minimale (m par maille) donnée à l'eau d'un lac ou d'un replat, pour qu'elle sache où aller.
        constexpr double FlatStep = 1.0e-3;
        // Creusement par itération d'un cours d'eau : facteur de la racine de son débit (réglage strength = 1).
        constexpr double BaseErosion = 0.005;
        // Dépôts au plus au-dessus du départ (fraction du relief) : un cône de déjection ne monte pas en montagne.
        constexpr double DepositRise = 0.1;
        // Matière qu'un courant emporte (m x mailles drainées, par unité de pente et par passe), réglage deposition = 1.
        constexpr double DepositCapacity = 0.5;
        // Passes de creusement entre deux calculs des chemins de l'eau.
        constexpr std::uint32_t RouteEvery = 8;
        // Points au moins par lot de bassins versants partagé entre les fils.
        constexpr std::uint32_t BasinBatch = 16384;

        constexpr int OffsetI[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
        constexpr int OffsetJ[8] = {-1, -1, -1, 0, 0, 1, 1, 1};

        // tan(x) par séries (|x| < 0,9) : std::tan n'arrondit pas pareil sous MSVC et sous glibc, or la position
        // des mailles décide des pentes, donc du chemin de l'eau.
        double Tangent(double x) {
            const double x2 = x * x;
            double sine = x;
            double cosine = 1.0;
            double sineTerm = x;
            double cosineTerm = 1.0;
            for (int k = 1; k <= 14; ++k) {
                sineTerm *= -x2 / static_cast<double>((2 * k) * (2 * k + 1));
                cosineTerm *= -x2 / static_cast<double>((2 * k - 1) * (2 * k));
                sine += sineTerm;
                cosine += cosineTerm;
            }
            return sine / cosine;
        }

        // Partage [0, count) entre des fils ; chaque élément n'est écrit que par son fil : même résultat quel que
        // soit leur nombre.
        template <typename Work>
        void ParallelRange(std::uint32_t count, unsigned threads, const Work& work) {
            threads = std::max(1u, std::min(threads, count / 4096u + 1u));
            if (threads == 1) {
                work(0u, count);
                return;
            }
            std::vector<std::jthread> pool;
            pool.reserve(threads - 1);
            const std::uint32_t slice = (count + threads - 1) / threads;
            for (unsigned k = 1; k < threads; ++k) {
                const std::uint32_t begin = std::min(count, k * slice);
                const std::uint32_t end = std::min(count, begin + slice);
                pool.emplace_back([&work, begin, end] { work(begin, end); });
            }
            work(0u, std::min(count, slice));
        }

        // Bassins versants (segments [début, fin) de l'ordre aval -> amont, un par sortie) partagés entre des fils,
        // les plus gros d'abord : un bassin ne dépend que de lui-même, le résultat ne dépend pas du partage.
        template <typename Work>
        void ParallelBasins(std::span<const std::pair<std::uint32_t, std::uint32_t>> basins, std::uint32_t size, unsigned threads,
                            const Work& work) {
            threads = std::max(1u, std::min(threads, size / 4096u + 1u));
            if (threads == 1) {
                for (const auto& [begin, end] : basins) {
                    work(begin, end);
                }
                return;
            }
            std::atomic<std::size_t> nextBasin = 0;
            const auto run = [&] {
                for (std::size_t k = nextBasin++; k < basins.size(); k = nextBasin++) {
                    work(basins[k].first, basins[k].second);
                }
            };
            std::vector<std::jthread> pool;
            pool.reserve(threads - 1);
            for (unsigned k = 1; k < threads; ++k) {
                pool.emplace_back(run);
            }
            run();
        }

        // Lits des rivières : pas autour de chaque coin de la maille où sont cherchés les cours d'eau qui la touchent,
        // et ceux couverts par m_nearFlow (un de plus : les quatre coins à partir de l'un d'eux).
        constexpr std::uint32_t RiverSearch = 3;
        constexpr std::uint32_t RiverReach = RiverSearch + 1;
        // Le lit et ses berges restent à RiverCap mailles du tracé, et le tracé à 0,6 longueur de corde au plus de sa
        // corde : un point ne voit que les cours d'eau partis à RiverSearch pas au plus de sa maille.
        constexpr double RiverCap = 0.6;
        constexpr double RiverMaxWidth = 0.35; // largeur la plus grande du lit, en mailles (320 m sur Sol : le Rhône fait 150 à 300 m)
        constexpr double MeanderShare = 0.12;  // écart le plus grand du méandre au milieu d'un pas, en longueur de corde
        constexpr std::uint32_t RiverPieces = ErosionMap::RiverPieces;
        // Surface de l'eau sous le niveau d'un cours d'eau, en profondeur du lit. Le lit a 1,5 m de fond au moins : à 0,5 m,
        // l'eau d'un ruisseau ne se voyait presque pas (Bruno, 2026-12-01).
        constexpr double WaterDrop = 0.2;
        // Profondeur moyenne du lit (m) : à hauteur de taille d'un personnage pour un ruisseau de 20 m (Bruno,
        // 2026-12-01), plus profond pour un fleuve (2 cm par mètre de plus, ErosionMap::MaxRiverDepth au plus) : un
        // fleuve large et plat paraissait une nappe posée sur le sol (Bruno, 2026-12-08). Gués et trous d'eau autour.
        constexpr double RiverDepth = 1.5;
        constexpr double RiverDepthPerWidth = 0.02;
        constexpr double RiverWidthSwing = 0.3; // écart de largeur des gués et trous d'eau (part de la largeur)
        constexpr double RiverDepthSwing = 0.4; // écart de profondeur (part de RiverDepth), à l'opposé de la largeur

        std::uint16_t FlowCode(float flow) { return static_cast<std::uint16_t>(std::bit_cast<std::uint32_t>(flow) >> 16); }

        double SmoothStep(double edge0, double edge1, double x) {
            const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
            return t * t * (3.0 - 2.0 * t);
        }

        // De 0 à 1 (exclu), tiré du numéro d'un point.
        double NodeRandom(std::uint32_t x) {
            x ^= x >> 16;
            x *= 0x7feb352du;
            x ^= x >> 15;
            x *= 0x846ca68bu;
            x ^= x >> 16;
            return static_cast<double>(x >> 8) * (1.0 / 16777216.0);
        }

        struct Hash
        {
            std::uint64_t value = 0xcbf29ce484222325ull;

            void Bytes(const void* data, std::size_t size) {
                const auto* bytes = static_cast<const std::uint8_t*>(data);
                for (std::size_t k = 0; k < size; ++k) {
                    value = (value ^ bytes[k]) * 0x100000001b3ull;
                }
            }
            void Add(double v) { Bytes(&v, sizeof(v)); }
            void Add(std::uint32_t v) { Bytes(&v, sizeof(v)); }
        };
    }

    std::uint32_t ErosionMap::GetLevel(const Terrain& terrain, const ErosionSettings& settings) {
        // Le niveau dont l'écart des sommets est le plus proche de cellSize (à un facteur √2 près).
        const double faceEdge = 0.5 * std::numbers::pi * terrain.GetRadius();
        const double target = std::max(settings.cellSize, 1.0) * std::numbers::sqrt2;
        std::uint32_t level = 0;
        while (level < MaxLevel && faceEdge / static_cast<double>(TileQuads << level) > target) {
            ++level;
        }
        return level;
    }

    std::uint64_t ErosionMap::GetKey(const Terrain& terrain, const ErosionSettings& settings) {
        Hash hash;
        hash.Add(MethodVersion);
        hash.Add(GetLevel(terrain, settings));
        hash.Add(terrain.GetRadius());
        hash.Add(terrain.GetRelief());
        hash.Bytes(terrain.GetPermutation().data(), terrain.GetPermutation().size());
        hash.Add(terrain.GetScale());
        hash.Add(terrain.GetZoneScale());
        hash.Add(terrain.GetContinentScale());
        hash.Add(terrain.GetCraterScale());
        hash.Add(terrain.GetCraterOctaves());
        const Terrain::ShapeConstants& shape = terrain.GetShapeConstants();
        for (const double v : {shape.chainStart, shape.chainEnd, shape.hillStart, shape.hillEnd, shape.detailPlains,
                               shape.detailHills, shape.detailMountains, shape.hillWeight, shape.gullyAmplitude, shape.gullyDetail,
                               shape.erosion, shape.warpLarge, shape.warpSmall, shape.craterChance, shape.craterGain,
                               shape.craterDepth, shape.craterRim, shape.craterWear, shape.craterComplex, shape.undulation,
                               shape.landscapes, shape.mesa, shape.vale, terrain.GetUndulationScale(), terrain.GetLandscapeScale(),
                               terrain.GetMesaScale(), terrain.GetValeScale()}) {
            hash.Add(v);
        }
        hash.Add(shape.peakChance);
        for (const double v : {settings.cellSize, settings.strength, settings.rain, settings.valleyDepth,
                               settings.channelArea, settings.valleySlope, settings.seaHeight, settings.lakeArea, settings.lakeDepth,
                               settings.riverArea, settings.lakeShare, settings.deposition}) {
            hash.Add(v);
        }
        hash.Add(settings.iterations);
        hash.Add(settings.sea ? 1u : 0u);
        return hash.value;
    }

    void ErosionMap::SetLevel(std::uint32_t level) {
        const std::uint32_t n = TileQuads << level;
        const std::uint32_t m = n + 1;
        m_level = level;
        m_resolution = n;
        m_tangents.resize(m);
        for (std::uint32_t i = 0; i < m; ++i) {
            m_tangents[i] = Tangent((-1.0 + 2.0 * static_cast<double>(i) / static_cast<double>(n)) * QuarterPi);
        }
        // Représentant de chaque point du bord : le plus petit index parmi ses copies, cherchées sur les six faces
        // (une arête en a deux, un coin trois). La direction du point tombe exactement sur un point de l'autre face.
        struct Copy
        {
            std::uint32_t face, i, j;
        };
        std::vector<std::array<Copy, 3>> copies(6ull * 4 * m);
        std::vector<std::uint8_t> copyCount(6ull * 4 * m, 0);
        m_borderCanonical.assign(6ull * 4 * m, NoNode);
        m_borderNeighbors.assign(6ull * 4 * m * 8, NoNode);
        const auto forEachBorder = [&](const auto& work) {
            for (std::uint32_t face = 0; face < 6; ++face) {
                for (std::uint32_t k = 0; k < 4 * m; ++k) {
                    const std::uint32_t i = k < m ? k : (k < 2 * m ? k - m : (k < 3 * m ? 0 : n));
                    const std::uint32_t j = k < m ? 0 : (k < 2 * m ? n : k % m);
                    if (BorderSlot(face, i, j) == face * 4 * m + k) { // un coin n'est vu qu'une fois
                        work(face, i, j, face * 4 * m + k);
                    }
                }
            }
        };
        forEachBorder([&](std::uint32_t face, std::uint32_t i, std::uint32_t j, std::uint32_t slot) {
            const Math::Vector3d direction = GetNodeDirection(GetNode(face, i, j));
            std::uint32_t best = GetNode(face, i, j);
            for (std::uint32_t other = 0; other < 6 && copyCount[slot] < 3; ++other) {
                const double along = Math::Dot(direction, GetFaceNormal(other));
                if (along <= 1.0e-9) {
                    continue;
                }
                const double a = Math::Dot(direction, GetFaceAxisS(other)) / along;
                const double b = Math::Dot(direction, GetFaceAxisT(other)) / along;
                if (std::abs(a) > 1.0 + 1.0e-9 || std::abs(b) > 1.0 + 1.0e-9) {
                    continue;
                }
                const double u = (std::atan(a) / QuarterPi + 1.0) * 0.5 * static_cast<double>(n);
                const double v = (std::atan(b) / QuarterPi + 1.0) * 0.5 * static_cast<double>(n);
                const auto ci = static_cast<std::uint32_t>(std::clamp(std::llround(u), 0ll, static_cast<long long>(n)));
                const auto cj = static_cast<std::uint32_t>(std::clamp(std::llround(v), 0ll, static_cast<long long>(n)));
                copies[slot][copyCount[slot]++] = {other, ci, cj};
                best = std::min(best, GetNode(other, ci, cj));
            }
            m_borderCanonical[slot] = best;
        });
        // Voisins d'un représentant : ceux de chacune de ses copies dans leur face, ramenés à leurs représentants.
        // Le voisinage est ainsi symétrique, d'une face à l'autre comme dans une face.
        forEachBorder([&](std::uint32_t face, std::uint32_t i, std::uint32_t j, std::uint32_t slot) {
            const std::uint32_t node = GetNode(face, i, j);
            if (m_borderCanonical[slot] != node) {
                return;
            }
            std::uint32_t* out = &m_borderNeighbors[8ull * slot];
            std::uint32_t found = 0;
            for (std::uint32_t c = 0; c < copyCount[slot]; ++c) {
                const Copy& copy = copies[slot][c];
                for (int d = 0; d < 8; ++d) {
                    const std::int64_t ni = static_cast<std::int64_t>(copy.i) + OffsetI[d];
                    const std::int64_t nj = static_cast<std::int64_t>(copy.j) + OffsetJ[d];
                    if (ni < 0 || nj < 0 || ni > n || nj > n) {
                        continue;
                    }
                    const std::uint32_t other = Canonical(copy.face, static_cast<std::uint32_t>(ni), static_cast<std::uint32_t>(nj));
                    if (other != node && std::find(out, out + found, other) == out + found && found < 8) {
                        out[found++] = other;
                    }
                }
            }
        });
    }

    std::uint32_t ErosionMap::BorderSlot(std::uint32_t face, std::uint32_t i, std::uint32_t j) const {
        const std::uint32_t n = m_resolution;
        const std::uint32_t m = n + 1;
        const std::uint32_t k = j == 0 ? i : (j == n ? m + i : (i == 0 ? 2 * m + j : 3 * m + j));
        return face * 4 * m + k;
    }

    std::uint32_t ErosionMap::GetCanonical(std::uint32_t node) const {
        const std::uint32_t m = GetSide();
        return Canonical(node / (m * m), node % m, (node / m) % m);
    }

    Math::Vector3d ErosionMap::GetNodeDirection(std::uint32_t node) const {
        const std::uint32_t m = GetSide();
        const std::uint32_t face = node / (m * m);
        return Math::Normalize(GetFaceNormal(face) + GetFaceAxisS(face) * m_tangents[node % m]
                               + GetFaceAxisT(face) * m_tangents[(node / m) % m]);
    }

    void ErosionMap::GetNeighbors(std::uint32_t node, std::uint32_t (&neighbors)[8]) const {
        const std::uint32_t n = m_resolution;
        const std::uint32_t m = n + 1;
        const std::uint32_t face = node / (m * m);
        const std::uint32_t i = node % m;
        const std::uint32_t j = (node / m) % m;
        if (IsBorder(i, j)) {
            std::memcpy(neighbors, &m_borderNeighbors[8ull * BorderSlot(face, i, j)], sizeof(neighbors));
            return;
        }
        if (i >= 2 && j >= 2 && i <= n - 2 && j <= n - 2) { // loin du bord : aucun voisin sur une arête
            for (int d = 0; d < 8; ++d) {
                neighbors[d] = static_cast<std::uint32_t>(static_cast<std::int64_t>(node) + OffsetJ[d] * static_cast<std::int64_t>(m) + OffsetI[d]);
            }
            return;
        }
        for (int d = 0; d < 8; ++d) {
            const auto ni = static_cast<std::uint32_t>(static_cast<std::int32_t>(i) + OffsetI[d]);
            const auto nj = static_cast<std::uint32_t>(static_cast<std::int32_t>(j) + OffsetJ[d]);
            neighbors[d] = Canonical(face, ni, nj);
        }
    }

    std::uint32_t ErosionMap::GetReceiver(std::uint32_t node) const {
        node = GetCanonical(node);
        const std::uint8_t direction = m_direction[node];
        if (direction == Outlet) {
            return node;
        }
        std::uint32_t neighbors[8];
        GetNeighbors(node, neighbors);
        return neighbors[direction];
    }

    ErosionMap ErosionMap::Build(const Terrain& terrain, const ErosionSettings& settings, unsigned threads) {
        ErosionMap map;
        map.m_key = GetKey(terrain, settings);
        const std::uint32_t level = GetLevel(terrain, settings);
        map.SetLevel(level);
        const std::uint32_t n = map.m_resolution;
        const std::uint32_t m = n + 1;
        const std::uint32_t count = 6 * map.GetSide() * map.GetSide();
        threads = threads == 0 ? std::max(1u, std::thread::hardware_concurrency()) : threads;
        // Les copies d'un point d'arête ne comptent pas : seul son représentant est calculé, puis recopié.
        // 2 : loin des bords de la face, ses voisins sont node + Offset (sans division pour retrouver i et j).
        std::vector<std::uint8_t> active(count);
        for (std::uint32_t node = 0; node < count; ++node) {
            const std::uint32_t i = node % m;
            const std::uint32_t j = (node / m) % m;
            active[node] = map.GetCanonical(node) != node ? 0 : (i >= 2 && j >= 2 && i <= n - 2 && j <= n - 2 ? 2 : 1);
        }
        const auto neighborsOf = [&](std::uint32_t node, std::uint32_t (&neighbors)[8]) {
            if (active[node] == 2) {
                for (int d = 0; d < 8; ++d) {
                    neighbors[d] = node + static_cast<std::uint32_t>(OffsetJ[d] * static_cast<std::int32_t>(m) + OffsetI[d]);
                }
            } else {
                map.GetNeighbors(node, neighbors);
            }
        };

        // Hauteurs de départ : la formule sans les octaves plus fines que deux mailles (Terrain::GetOctaves du niveau
        // de tuile dont les sommets sont les points), arrondies.
        const std::uint32_t octaves = terrain.GetOctaves(level);
        // En float : un multiple de 1/16 m y est exact jusqu'à 1 000 km.
        std::vector<float> start(count);
        ParallelRange(count, threads, [&](std::uint32_t begin, std::uint32_t end) {
            for (std::uint32_t node = begin; node < end; ++node) {
                if (!active[node]) {
                    continue;
                }
                start[node] = static_cast<float>(std::nearbyint(terrain.GetReliefHeight(map.GetNodeDirection(node), octaves) / HeightStep) * HeightStep);
            }
        });
        for (std::uint32_t node = 0; node < count; ++node) {
            start[node] = start[map.GetCanonical(node)];
        }

        const double sea = settings.sea ? settings.seaHeight : -std::numeric_limits<double>::infinity();
        std::vector<std::uint8_t> fixed(count, 0);
        std::uint32_t lowest = 0;
        bool anySea = false;
        for (std::uint32_t node = 0; node < count; ++node) {
            if (!active[node]) {
                continue;
            }
            fixed[node] = start[node] < sea ? 1 : 0;
            anySea = anySea || fixed[node] != 0;
            lowest = start[node] < start[lowest] ? node : lowest;
        }
        if (!anySea) {
            fixed[lowest] = 1; // planète sans mer : toute l'eau finit au point le plus bas (les creux font des lacs)
        }
        // Le creusement s'arrête à valleyDepth sous le départ, et jamais sous la mer (pas de mer nouvelle).
        const double deepest = std::max(settings.valleyDepth, 0.0) * terrain.GetRelief();
        const double erosion = BaseErosion * std::max(settings.strength, 0.0);
        const double channel = std::sqrt(std::max(settings.channelArea, 0.0));
        const double rain = std::max(settings.rain, 1.0e-3);
        const double slope = Tangent(std::clamp(settings.valleySlope, 5.0, 50.0) * (std::numbers::pi / 180.0));
        const double cellSize = 0.5 * std::numbers::pi * terrain.GetRadius() / static_cast<double>(n);
        map.m_depth = deepest;
        const double deposition = std::max(settings.deposition, 0.0);
        const double rise = deposition > 0.0 ? DepositRise * terrain.GetRelief() : 0.0;

        std::vector<double> height(start.begin(), start.end());
        // Dépôts : hauteurs au début de la passe (ce qu'elle arrache), matière venue de l'amont (m x mailles) et
        // épaisseur des dépôts de chaque maille (ce que l'eau y arrache ensuite part d'abord d'eux).
        std::vector<double> before(deposition > 0.0 ? count : 0);
        std::vector<double> sediment(before.size());
        std::vector<double> fill(count, 0.0);
        std::vector<double> filled(count); // surface de l'eau, puis hauteurs éboulées (étape 6) : plus lue d'ici là
        std::vector<std::uint32_t> receiver(count);
        std::vector<float> distance(count);
        std::vector<float> flow(count);
        std::vector<std::uint32_t> donorStart(count + 1);
        std::vector<std::uint32_t> donors(count);
        std::vector<std::uint32_t> stack(count);
        std::vector<std::uint8_t> visited(count);
        std::vector<std::vector<std::uint32_t>> buckets;
        std::vector<std::uint32_t> pit;
        std::uint32_t size = 0; // points rangés dans stack (les représentants)
        std::vector<std::pair<std::uint32_t, std::uint32_t>> basins; // dans stack

        // Remplissage des creux (Barnes, Lehman et Mulla 2014) depuis la mer, dans filled : la surface de l'eau, qui
        // descend toujours vers une sortie, de step au moins par maille (0 : lacs plats). Avec route, la maille qui en
        // découvre une autre en est le premier receveur possible. File par paniers de HeightStep (de la plus basse à
        // la plus haute, dans l'ordre d'arrivée dans un panier) : sans tri, la surface d'un lac est juste à HeightStep
        // près.
        const auto flood = [&](double step, bool route) {
            double low = height[0];
            double high = height[0];
            for (const double h : height) {
                low = std::min(low, h);
                high = std::max(high, h);
            }
            // Un panier est un tableau lu dans l'ordre (pas une liste chaînée : chaque maille sortie y attendait
            // la mémoire de la précédente).
            const std::size_t bucketCount = static_cast<std::size_t>((high - low) / HeightStep) + 2;
            if (buckets.size() < bucketCount) {
                buckets.resize(bucketCount);
            }
            const auto bucketOf = [&](double h) { return static_cast<std::size_t>((h - low) / HeightStep); };
            for (std::uint32_t node = 0; node < count; ++node) {
                visited[node] = active[node] ? 0 : 1;
            }
            pit.clear();
            for (std::uint32_t node = 0; node < count; ++node) {
                if (fixed[node]) {
                    visited[node] = 1;
                    filled[node] = height[node];
                    if (route) {
                        receiver[node] = node;
                    }
                    buckets[bucketOf(height[node])].push_back(node);
                }
            }
            std::size_t bucket = 0;
            std::size_t bucketRead = 0;
            std::size_t pitHead = 0;
            while (true) {
                std::uint32_t node;
                if (pitHead < pit.size()) {
                    node = pit[pitHead++];
                } else {
                    pit.clear();
                    pitHead = 0;
                    while (bucket < bucketCount && bucketRead == buckets[bucket].size()) {
                        buckets[bucket].clear();
                        ++bucket;
                        bucketRead = 0;
                    }
                    if (bucket == bucketCount) {
                        break;
                    }
                    node = buckets[bucket][bucketRead++];
                }
                std::uint32_t neighbors[8];
                neighborsOf(node, neighbors);
                for (const std::uint32_t other : neighbors) {
                    if (other == NoNode || visited[other]) {
                        continue;
                    }
                    visited[other] = 1;
                    if (route) {
                        receiver[other] = node;
                    }
                    const double spill = filled[node] + step;
                    if (height[other] <= spill) {
                        filled[other] = spill;
                        pit.push_back(other);
                    } else {
                        filled[other] = height[other];
                        buckets[std::max(bucketOf(height[other]), bucket)].push_back(other);
                    }
                }
            }
        };

        // Les chemins de l'eau sur le relief du moment (étapes 1 à 4) : surface, receveurs, ordre, débit.
        const auto route = [&]() {
            // 1. Surface de l'eau ; un lac en garde une pente infime (FlatStep).
            flood(FlatStep, true);

            // 2. Receveur : le voisin à la plus forte pente vers le bas de la surface de l'eau (8 directions, écart
            // nominal des mailles), puis la vraie distance jusqu'à lui.
            ParallelRange(count, threads, [&](std::uint32_t begin, std::uint32_t end) {
                for (std::uint32_t node = begin; node < end; ++node) {
                    if (fixed[node] || !active[node]) {
                        receiver[node] = active[node] ? receiver[node] : node;
                        distance[node] = 1.0f;
                        continue;
                    }
                    std::uint32_t neighbors[8];
                    neighborsOf(node, neighbors);
                    std::uint32_t best = receiver[node];
                    double bestSlope = -1.0;
                    for (int d = 0; d < 8; ++d) {
                        const std::uint32_t other = neighbors[d];
                        if (other == NoNode || !(filled[other] < filled[node])) {
                            continue;
                        }
                        const double drop = (filled[node] - filled[other]) * (d == 1 || d == 3 || d == 4 || d == 6 ? 1.0 : std::numbers::sqrt2 * 0.5);
                        if (drop > bestSlope || (drop == bestSlope && other < best)) {
                            bestSlope = drop;
                            best = other;
                        }
                    }
                    receiver[node] = best;
                    distance[node] = static_cast<float>(terrain.GetRadius() * Math::Length(map.GetNodeDirection(node) - map.GetNodeDirection(best)));
                }
            });

            // 3. Ordre de l'aval vers l'amont (Braun et Willett 2013) : chaque maille après son receveur.
            std::fill(donorStart.begin(), donorStart.end(), 0u);
            for (std::uint32_t node = 0; node < count; ++node) {
                if (receiver[node] != node) {
                    ++donorStart[receiver[node] + 1];
                }
            }
            for (std::uint32_t node = 0; node < count; ++node) {
                donorStart[node + 1] += donorStart[node];
            }
            {
                std::vector<std::uint32_t>& cursor = stack; // emprunté le temps de ranger les donneurs
                std::copy(donorStart.begin(), donorStart.end() - 1, cursor.begin());
                for (std::uint32_t node = 0; node < count; ++node) {
                    if (receiver[node] != node) {
                        donors[cursor[receiver[node]]++] = node;
                    }
                }
            }
            // Un bassin après l'autre (d'une sortie vers tout son amont), chacun d'un seul tenant dans stack. Les
            // petits (une maille de mer) sont groupés en lots de BasinBatch points au moins : moins de partage.
            size = 0;
            basins.clear();
            std::uint32_t batch = 0;
            for (std::uint32_t outlet = 0; outlet < count; ++outlet) {
                if (!active[outlet] || receiver[outlet] != outlet) {
                    continue;
                }
                const std::uint32_t begin = size;
                stack[size++] = outlet;
                for (std::uint32_t k = begin; k < size; ++k) {
                    const std::uint32_t node = stack[k];
                    for (std::uint32_t d = donorStart[node]; d < donorStart[node + 1]; ++d) {
                        stack[size++] = donors[d];
                    }
                }
                if (size - batch >= BasinBatch) {
                    basins.emplace_back(batch, size);
                    batch = size;
                }
            }
            if (batch < size) {
                basins.emplace_back(batch, size);
            }
            std::ranges::stable_sort(basins, std::greater{}, [](const auto& basin) { return basin.second - basin.first; });

            // 4. Débit : chaque maille reçoit la pluie de tout son amont.
            std::fill(flow.begin(), flow.end(), static_cast<float>(rain));
            ParallelBasins(basins, size, threads, [&](std::uint32_t begin, std::uint32_t end) {
                for (std::uint32_t k = end; k-- > begin;) {
                    const std::uint32_t node = stack[k];
                    if (receiver[node] != node) {
                        flow[receiver[node]] += flow[node];
                    }
                }
            });
        };

        const std::uint32_t passes = std::max(settings.iterations, 1u);
        for (std::uint32_t pass = 0; pass < passes; ++pass) {
            if (deposition > 0.0) {
                std::copy(height.begin(), height.end(), before.begin());
            }
            // Les chemins de l'eau (étapes 1 à 4, l'essentiel du coût) ne sont refaits que toutes les RouteEvery
            // passes : entre deux, le creusement suit l'arbre précédent, toujours valable (sans boucle).
            if (pass % RouteEvery == 0) {
                route();
            }

            // 5. Creusement implicite (loi de puissance du courant, m = 1/2, n = 1), de l'aval vers l'amont : la maille
            // rejoint son receveur d'autant plus vite que son débit est fort. Sous channelArea mailles drainées, rien
            // (les crêtes et les sommets restent tels que la formule les fait). Dans un lac (plus bas que la sortie),
            // rien non plus.
            ParallelBasins(basins, size, threads, [&](std::uint32_t begin, std::uint32_t end) {
                for (std::uint32_t k = begin; k < end; ++k) {
                    const std::uint32_t node = stack[k];
                    const std::uint32_t down = receiver[node];
                    if (down == node || height[node] <= height[down]) {
                        continue;
                    }
                    const double power = std::max(std::sqrt(static_cast<double>(flow[node])) - channel, 0.0);
                    const double f = erosion * power * cellSize / static_cast<double>(distance[node]);
                    const double carved = (height[node] + f * height[down]) / (1.0 + f);
                    const double first = start[node];
                    height[node] = std::max({carved, first - deepest, std::min(first, sea)});
                }
            });

            // 6. Versants : un lit creusé tout seul serait une tranchée d'une maille. Une maille plus raide que
            // valleySlope au-dessus d'un voisin s'éboule jusqu'à cette pente, seulement si c'est le creusement qui l'a
            // rendue raide (pente de départ plus douce) : la vallée s'évase en V, les montagnes gardent leurs pentes.
            ParallelRange(count, threads, [&](std::uint32_t begin, std::uint32_t end) {
                for (std::uint32_t node = begin; node < end; ++node) {
                    double h = height[node];
                    if (fixed[node] || !active[node]) {
                        filled[node] = h;
                        continue;
                    }
                    std::uint32_t neighbors[8];
                    neighborsOf(node, neighbors);
                    for (int d = 0; d < 8; ++d) {
                        const std::uint32_t other = neighbors[d];
                        if (other == NoNode) {
                            continue;
                        }
                        const double rise = slope * cellSize * (d == 1 || d == 3 || d == 4 || d == 6 ? 1.0 : std::numbers::sqrt2);
                        if (static_cast<double>(start[node]) - static_cast<double>(start[other]) < rise) {
                            h = std::min(h, height[other] + rise);
                        }
                    }
                    const double first = start[node];
                    filled[node] = std::max({h, first - deepest, std::min(first, sea)});
                }
            });
            height.swap(filled);

            // 6 ter. Dépôts : de l'amont vers l'aval, chaque maille reçoit la matière arrachée en amont pendant la passe
            // (creusement et éboulement) et pose ce que le courant ne peut plus emporter : sa capacité suit sa surface
            // drainée fois sa pente (DepositCapacity / deposition). Sur un torrent raide, rien ne se pose ; là où la pente
            // faiblit (pied des montagnes, fond des vallées, plaines), la matière s'entasse : cônes de déjection, fonds
            // plats. Jamais plus haut qu'une maille d'où vient l'eau (pas de barrage, l'eau garde sa pente), ni que
            // DepositRise au-dessus du départ ; la mer garde ce qui l'atteint.
            if (deposition > 0.0) {
                std::fill(sediment.begin(), sediment.end(), 0.0);
                ParallelBasins(basins, size, threads, [&](std::uint32_t begin, std::uint32_t end) {
                    for (std::uint32_t k = end; k-- > begin;) {
                        const std::uint32_t node = stack[k];
                        const double eroded = std::max(before[node] - height[node], 0.0);
                        fill[node] = std::max(fill[node] - eroded, 0.0);
                        const std::uint32_t down = receiver[node];
                        if (down == node) {
                            continue; // mer, ou point le plus bas : la matière s'y perd
                        }
                        double carried = sediment[node];
                        if (!fixed[node] && carried > 0.0) {
                            double room = static_cast<double>(start[node]) + rise - height[node];
                            for (std::uint32_t d = donorStart[node]; d < donorStart[node + 1]; ++d) {
                                room = std::min(room, height[donors[d]] - FlatStep - height[node]);
                            }
                            // Ce que le courant emporte au plus (m x mailles) : sa surface drainée fois sa pente.
                            const double cells = static_cast<double>(flow[node]) / rain;
                            const double drop = std::max(height[node] - height[down], 0.0) / static_cast<double>(distance[node]);
                            const double capacity = DepositCapacity / deposition * cells * drop;
                            const double kept = std::clamp(carried - capacity, 0.0, std::max(room, 0.0));
                            height[node] += kept;
                            fill[node] += kept;
                            carried -= kept;
                        }
                        sediment[down] += carried + eroded;
                    }
                });
            }
        }

        // 6 bis. Percement des creux (Lindsay 2016, « hybride ») : le bruit du relief fait des cuvettes partout, que des
        // millions d'années d'érosion auraient vidées ; remplies, elles noyaient 12 % des terres de Sol, montagnes
        // comprises. Le cours d'eau qui sort d'un creux use son seuil : chaque creux est percé jusqu'à BreachDepth sous
        // son seuil, le long du chemin de l'eau, de l'amont vers l'aval (aucun point plus haut que celui d'où vient
        // l'eau). Un creux moins profond se vide : le cours d'eau le traverse au fond de sa cuvette. Une rivière
        // (débit de riverArea) use tout : un creux qu'elle traverse se vide toujours, par une gorge (pas de lac posé sur
        // son trajet, où il semblait déborder d'elle). Au-delà, les plus grands restent des lacs (jusqu'à lakeShare %
        // des terres, surface abaissée de BreachDepth) ; les autres sont comblés jusqu'à leur seuil percé (là où
        // l'érosion les a creusés : jamais au-dessus du départ).
        std::vector<std::uint8_t> keep(count, 0);
        if (settings.lakeShare < 100.0) {
            constexpr double BreachDepth = 150.0;
            route(); // chemins du relief final : ceux de la dernière passe ne sortent pas forcément par le seuil d'aujourd'hui
            flood(0.0, false);
            const double minCells = std::max(settings.lakeArea, 0.0) * 1.0e6 / (cellSize * cellSize);
            std::uint32_t land = 0;
            for (std::uint32_t node = 0; node < count; ++node) {
                land += active[node] && !fixed[node] ? 1u : 0u;
            }
            // Les creux (points sous l'eau voisins de même niveau), du plus grand au plus petit.
            struct Hollow
            {
                std::uint32_t begin = 0, end = 0;
                double deepest = 0.0;
                std::uint32_t wet = 0; // points encore sous l'eau, seuil percé
                float inflow = 0.0f;   // débit qui le traverse
            };
            const double riverCells = settings.riverArea > 0.0 ? settings.riverArea * 1.0e6 / (cellSize * cellSize)
                                                               : std::numeric_limits<double>::infinity();
            std::vector<Hollow> hollows;
            std::vector<std::uint32_t> members;
            std::fill(visited.begin(), visited.end(), std::uint8_t{0});
            const auto under = [&](std::uint32_t node) {
                return active[node] && !fixed[node] && filled[node] - height[node] >= MinLakeDepth;
            };
            for (std::uint32_t seed = 0; seed < count; ++seed) {
                if (visited[seed] || !under(seed)) {
                    continue;
                }
                Hollow hollow{.begin = static_cast<std::uint32_t>(members.size())};
                members.push_back(seed);
                visited[seed] = 1;
                for (std::size_t k = hollow.begin; k < members.size(); ++k) {
                    hollow.deepest = std::max(hollow.deepest, filled[members[k]] - height[members[k]]);
                    hollow.wet += filled[members[k]] - height[members[k]] >= BreachDepth + MinLakeDepth ? 1u : 0u;
                    hollow.inflow = std::max(hollow.inflow, flow[members[k]]);
                    std::uint32_t neighbors[8];
                    neighborsOf(members[k], neighbors);
                    for (const std::uint32_t other : neighbors) {
                        if (other != NoNode && !visited[other] && filled[other] == filled[seed] && under(other)) {
                            visited[other] = 1;
                            members.push_back(other);
                        }
                    }
                }
                hollow.end = static_cast<std::uint32_t>(members.size());
                hollows.push_back(hollow);
            }
            std::ranges::stable_sort(hollows, std::greater{}, [](const Hollow& hollow) { return hollow.end - hollow.begin; });
            double budget = std::max(settings.lakeShare, 0.0) * 0.01 * static_cast<double>(land);
            for (const Hollow& hollow : hollows) {
                const auto cells = static_cast<double>(hollow.wet);
                const bool river = hollow.inflow >= riverCells;
                const bool lake = !river && cells >= minCells && hollow.deepest - BreachDepth >= settings.lakeDepth && cells <= budget;
                budget -= lake ? cells : 0.0;
                for (std::uint32_t k = hollow.begin; k < hollow.end; ++k) {
                    const std::uint32_t node = members[k];
                    if (lake) {
                        keep[node] = 1;
                    } else if (!river) {
                        height[node] = std::max(height[node], std::min(static_cast<double>(start[node]), filled[node] - BreachDepth));
                    }
                }
            }
            // Entaille, de l'amont vers l'aval (stack et receiver : les chemins de la dernière passe, qui traversent
            // les creux par leur seuil).
            for (std::uint32_t k = size; k-- > 0;) {
                const std::uint32_t node = stack[k];
                const std::uint32_t down = receiver[node];
                if (down == node || keep[down] || fixed[down]) {
                    continue;
                }
                const double from = keep[node] ? filled[node] - BreachDepth : height[node];
                height[down] = std::max(std::min(height[down], from), static_cast<double>(start[down]) - deepest);
            }
            // Les chemins refaits sur les creux vidés : ils traversaient la surface plate de l'eau (des tracés droits),
            // ils suivent maintenant le fond de la cuvette et la gorge percée.
            route();
        }

        // 7. Lacs : les creux que l'eau remplit jusqu'à leur seuil sur le relief final, à surface plate (les chemins
        // ci-dessus datent de la dernière passe qui les a refaits), d'au moins lakeArea km². Leurs voisins prennent leur
        // niveau : la rive reste plate jusqu'au premier point hors de l'eau (SampleLake).
        flood(0.0, false);
        std::vector<double> lake(count, -std::numeric_limits<double>::infinity());
        {
            // Un lac : les points sous l'eau voisins de même niveau, cherchés de proche en proche (peu de points).
            const double minCells = std::max(settings.lakeArea, 0.0) * 1.0e6 / (cellSize * cellSize);
            std::fill(visited.begin(), visited.end(), std::uint8_t{0});
            std::vector<std::uint32_t> members;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> found; // dans members
            const auto under = [&](std::uint32_t node) {
                return active[node] && !fixed[node] && filled[node] - height[node] >= MinLakeDepth;
            };
            for (std::uint32_t seed = 0; seed < count; ++seed) {
                if (visited[seed] || !under(seed)) {
                    continue;
                }
                const auto begin = static_cast<std::uint32_t>(members.size());
                members.push_back(seed);
                visited[seed] = 1;
                double lakeDeepest = 0.0;
                bool kept = settings.lakeShare >= 100.0;
                for (std::size_t k = begin; k < members.size(); ++k) {
                    lakeDeepest = std::max(lakeDeepest, filled[members[k]] - height[members[k]]);
                    kept = kept || keep[members[k]];
                    std::uint32_t neighbors[8];
                    neighborsOf(members[k], neighbors);
                    for (const std::uint32_t other : neighbors) {
                        if (other != NoNode && !visited[other] && filled[other] == filled[seed] && under(other)) {
                            visited[other] = 1;
                            members.push_back(other);
                        }
                    }
                }
                // Un creux resté au fond d'une cuvette percée (derrière une bosse de son fond) n'est pas un lac gardé.
                if (kept && static_cast<double>(members.size() - begin) >= minCells && lakeDeepest >= settings.lakeDepth) {
                    found.emplace_back(begin, static_cast<std::uint32_t>(members.size()));
                } else {
                    members.resize(begin);
                }
            }
            // Jamais plus de lakeShare % des terres : un lac percé peut s'étendre au-delà de sa part du fond.
            std::ranges::stable_sort(found, std::greater{}, [](const auto& range) { return range.second - range.first; });
            double budget = std::numeric_limits<double>::infinity();
            if (settings.lakeShare < 100.0) {
                std::uint32_t land = 0;
                for (std::uint32_t node = 0; node < count; ++node) {
                    land += active[node] && !fixed[node] && map.GetCanonical(node) == node ? 1u : 0u;
                }
                budget = std::max(settings.lakeShare, 0.0) * 0.01 * static_cast<double>(land);
            }
            for (const auto& [begin, end] : found) {
                double cells = 0.0; // sans les copies des points d'arête
                for (std::uint32_t k = begin; k < end; ++k) {
                    cells += map.GetCanonical(members[k]) == members[k] ? 1.0 : 0.0;
                }
                if (cells > budget) {
                    continue;
                }
                budget -= cells;
                for (std::uint32_t k = begin; k < end; ++k) {
                    lake[members[k]] = filled[members[k]];
                }
            }
        }
        std::vector<double> shore(lake);
        ParallelRange(count, threads, [&](std::uint32_t begin, std::uint32_t end) {
            for (std::uint32_t node = begin; node < end; ++node) {
                if (!active[node] || lake[node] != -std::numeric_limits<double>::infinity()) {
                    continue;
                }
                std::uint32_t neighbors[8];
                neighborsOf(node, neighbors);
                for (const std::uint32_t other : neighbors) {
                    if (other != NoNode) {
                        shore[node] = std::max(shore[node], lake[other]);
                    }
                }
            }
        });
        // Sur 16 bits, de la plus basse à la plus haute surface (0 : pas de lac).
        double lowLake = std::numeric_limits<double>::infinity();
        double highLake = -std::numeric_limits<double>::infinity();
        for (std::uint32_t node = 0; node < count; ++node) {
            if (active[node] && shore[node] != -std::numeric_limits<double>::infinity()) {
                lowLake = std::min(lowLake, shore[node]);
                highLake = std::max(highLake, shore[node]);
            }
        }
        map.m_lake.assign(count, 0);
        if (lowLake <= highLake) {
            map.m_lakeStep = std::max((highLake - lowLake) / 65534.0, 1.0e-3);
            map.m_lakeBase = lowLake - map.m_lakeStep;
            for (std::uint32_t node = 0; node < count; ++node) {
                if (active[node] && shore[node] != -std::numeric_limits<double>::infinity()) {
                    map.m_lake[node] = static_cast<std::uint16_t>(std::clamp(std::nearbyint((shore[node] - map.m_lakeBase) / map.m_lakeStep), 1.0, 65535.0));
                }
            }
        }

        // Forme du sol autour des lacs (SampleLakePoint) : la part du lac, et le sol de la carte sur 16 bits.
        map.m_lakeWeight.assign(count, 0);
        for (std::uint32_t node = 0; node < count; ++node) {
            if (active[node]) {
                map.m_lakeWeight[node] = lake[node] != -std::numeric_limits<double>::infinity()
                                             ? 2
                                             : (shore[node] != -std::numeric_limits<double>::infinity() ? 1 : 0);
            }
        }
        {
            double lowGround = std::numeric_limits<double>::infinity();
            double highGround = -std::numeric_limits<double>::infinity();
            for (std::uint32_t node = 0; node < count; ++node) {
                if (active[node]) {
                    lowGround = std::min(lowGround, height[node]);
                    highGround = std::max(highGround, height[node]);
                }
            }
            map.m_groundStep = std::max((highGround - lowGround) / 65535.0, 1.0e-3);
            map.m_groundBase = lowGround;
            map.m_ground.assign(count, 0);
            for (std::uint32_t node = 0; node < count; ++node) {
                if (active[node]) {
                    map.m_ground[node] = static_cast<std::uint16_t>(
                        std::clamp(std::nearbyint((height[node] - lowGround) / map.m_groundStep), 0.0, 65535.0));
                }
            }
        }

        // 8. Niveau de l'eau des cours d'eau : la surface des lacs, sinon le sol, jamais plus haut que l'amont (de
        // l'amont vers l'aval, à rebours des chemins) : le cours d'eau entaille le seuil d'un petit creux plutôt que de le
        // remplir (un creux de plus de lakeArea est un lac). Sur 16 bits.
        {
            std::vector<double> water(count);
            for (std::uint32_t node = 0; node < count; ++node) {
                water[node] = lake[node] != -std::numeric_limits<double>::infinity() ? lake[node] : height[node];
            }
            for (std::uint32_t k = size; k-- > 0;) {
                const std::uint32_t node = stack[k];
                const std::uint32_t down = receiver[node];
                if (down != node && lake[down] == -std::numeric_limits<double>::infinity()) {
                    water[down] = std::min(water[down], water[node]);
                }
            }
            double lowWater = std::numeric_limits<double>::infinity();
            double highWater = -std::numeric_limits<double>::infinity();
            for (std::uint32_t node = 0; node < count; ++node) {
                if (active[node]) {
                    lowWater = std::min(lowWater, water[node]);
                    highWater = std::max(highWater, water[node]);
                }
            }
            map.m_waterStep = std::max((highWater - lowWater) / 65535.0, 1.0e-3);
            map.m_waterBase = lowWater;
            map.m_water.assign(count, 0);
            for (std::uint32_t node = 0; node < count; ++node) {
                if (active[node]) {
                    map.m_water[node] = static_cast<std::uint16_t>(std::clamp(std::nearbyint((water[node] - lowWater) / map.m_waterStep), 0.0, 65535.0));
                }
            }
        }

        map.m_carve.resize(count);
        map.m_fill.assign(count, 0.0f);
        map.m_flow = std::move(flow);
        map.m_direction.resize(count);
        for (std::uint32_t node = 0; node < count; ++node) {
            if (!active[node]) {
                continue;
            }
            map.m_carve[node] = static_cast<float>(height[node] - static_cast<double>(start[node]));
            map.m_fill[node] = static_cast<float>(fill[node]);
            map.m_rise = std::max(map.m_rise, static_cast<double>(map.m_carve[node]));
            std::uint8_t direction = Outlet;
            if (receiver[node] != node) {
                std::uint32_t neighbors[8];
                neighborsOf(node, neighbors);
                direction = static_cast<std::uint8_t>(std::find(neighbors, neighbors + 8, receiver[node]) - neighbors);
            }
            map.m_direction[node] = direction;
        }
        for (std::uint32_t node = 0; node < count; ++node) {
            const std::uint32_t canonical = map.GetCanonical(node);
            map.m_carve[node] = map.m_carve[canonical];
            map.m_fill[node] = map.m_fill[canonical];
            map.m_flow[node] = map.m_flow[canonical];
            map.m_direction[node] = map.m_direction[canonical];
            map.m_lake[node] = map.m_lake[canonical];
            map.m_water[node] = map.m_water[canonical];
            map.m_ground[node] = map.m_ground[canonical];
            map.m_lakeWeight[node] = map.m_lakeWeight[canonical];
        }
        map.m_hasFill = std::ranges::any_of(map.m_fill, [](float f) { return f > 0.0f; });
        map.BuildRiverProfile(terrain, settings, threads);
        map.BuildNearFlow(threads);
        return map;
    }

    void ErosionMap::BuildRiverProfile(const Terrain& terrain, const ErosionSettings& settings, unsigned threads) {
        m_profileNodes.clear();
        m_profile.clear();
        if (!(settings.riverArea > 0.0)) {
            return;
        }
        threads = threads == 0 ? std::max(1u, std::thread::hardware_concurrency()) : threads;
        constexpr std::uint32_t Samples = RiverPieces + 1;
        // Même seuil que Terrain::SetErosion (RiverSettings::minFlow), au float près comme GetRiverGrid.
        const double cell = terrain.GetRadius() * (std::numbers::pi / 2.0) / static_cast<double>(m_resolution);
        const auto minFlow = static_cast<float>(std::max(settings.riverArea, 1.0e-3) / (cell * cell * 1.0e-6));
        const std::uint32_t count = GetNodeCount();
        std::vector<std::uint32_t> indexOf(count, NoNode);
        for (std::uint32_t node = 0; node < count; ++node) {
            if (GetCanonical(node) == node && m_flow[node] >= minFlow && m_direction[node] != Outlet) {
                indexOf[node] = static_cast<std::uint32_t>(m_profileNodes.size());
                m_profileNodes.push_back(node);
            }
        }
        const auto rivers = static_cast<std::uint32_t>(m_profileNodes.size());
        if (rivers == 0) {
            return;
        }
        std::vector<std::uint32_t> down(rivers);
        for (std::uint32_t r = 0; r < rivers; ++r) {
            const std::uint32_t receiver = GetCanonical(GetReceiver(m_profileNodes[r]));
            down[r] = indexOf[receiver];
        }

        // Sol lissé le long du tracé : le relief aux octaves de la carte plus son creusement, celui que la plaine du
        // cours d'eau garde (Terrain::GetShapedHeight). Entre deux points de la carte, il passait jusqu'à des dizaines de
        // mètres au-dessus ou au-dessous d'un niveau tiré droit de l'un à l'autre. Un lac, la mer : leur surface,
        // tenue (wet).
        const std::uint32_t octaves = terrain.GetOctaves(m_level);
        const double sea = settings.sea ? settings.seaHeight : -std::numeric_limits<double>::infinity();
        std::vector<double> ground(static_cast<std::size_t>(rivers) * Samples);
        std::vector<std::uint8_t> wet(ground.size());
        const auto sample = [&](const Math::Vector3d& direction, double carve, std::size_t slot) {
            const double h = terrain.GetReliefHeight(direction, octaves) + carve;
            const LakePoint lake = GetLakePoint(direction);
            const double water = std::max(HasLakeWater(lake) ? lake.level : -std::numeric_limits<double>::infinity(), sea);
            wet[slot] = water >= h ? 1 : 0;
            ground[slot] = std::max(h, water);
        };
        ParallelRange(rivers, threads, [&](std::uint32_t begin, std::uint32_t end) {
            std::array<Math::Vector3d, Samples> points;
            for (std::uint32_t r = begin; r < end; ++r) {
                const std::uint32_t node = m_profileNodes[r];
                GetRiverPoints(node, points.data());
                const std::size_t base = static_cast<std::size_t>(r) * Samples;
                sample(GetNodeDirection(node), m_carve[node], base);
                for (std::uint32_t k = 1; k < RiverPieces; ++k) {
                    const Math::Vector3d direction = Math::Normalize(points[k]);
                    sample(direction, GetCarve(direction), base + k);
                }
                const std::uint32_t receiver = GetCanonical(GetReceiver(node));
                sample(GetNodeDirection(receiver), m_carve[receiver], base + RiverPieces);
            }
        });

        // Ordre de l'amont vers l'aval (un point après tous ses affluents), le même quel que soit le nombre de fils.
        std::vector<std::uint32_t> waiting(rivers, 0);
        for (std::uint32_t r = 0; r < rivers; ++r) {
            if (down[r] != NoNode) {
                ++waiting[down[r]];
            }
        }
        std::vector<std::uint32_t> order;
        order.reserve(rivers);
        for (std::uint32_t r = 0; r < rivers; ++r) {
            if (waiting[r] == 0) {
                order.push_back(r);
            }
        }
        for (std::size_t k = 0; k < order.size(); ++k) {
            const std::uint32_t next = down[order[k]];
            if (next != NoNode && --waiting[next] == 0) {
                order.push_back(next);
            }
        }

        // low : le plus haut niveau qui ne remonte jamais vers l'aval et ne dépasse nulle part le sol (les bosses
        // entaillées), de l'amont vers l'aval ; high : le plus bas qui ne passe nulle part sous le sol (les creux
        // remplis), de l'aval vers l'amont. Le niveau est entre les deux (choix de Bruno, 2026-11-30 : creuser et
        // remonter à moitié), remonté de RiverMaxFill au plus : au-delà, le cours d'eau creuse.
        constexpr double RiverMaxFill = 10.0;
        const double inf = std::numeric_limits<double>::infinity();
        std::vector<double> low(ground.size());
        std::vector<double> high(ground.size());
        std::vector<double> incoming(rivers, inf);
        for (const std::uint32_t r : order) {
            const std::size_t base = static_cast<std::size_t>(r) * Samples;
            double level = incoming[r];
            for (std::uint32_t k = 0; k < Samples; ++k) {
                level = wet[base + k] ? ground[base + k] : std::min(ground[base + k], level);
                low[base + k] = level;
            }
            if (down[r] != NoNode) {
                incoming[down[r]] = std::min(incoming[down[r]], low[base + RiverPieces - 1]);
            }
        }
        for (std::size_t o = order.size(); o-- > 0;) {
            const std::uint32_t r = order[o];
            const std::size_t base = static_cast<std::size_t>(r) * Samples;
            double level = down[r] != NoNode ? high[static_cast<std::size_t>(down[r]) * Samples] : -inf;
            for (std::uint32_t k = Samples; k-- > 0;) {
                level = wet[base + k] ? ground[base + k] : std::max(ground[base + k], level);
                high[base + k] = level;
            }
        }
        // Le niveau final ne remonte jamais vers l'aval, d'un affluent à l'autre compris : là où le cours d'eau longe un lac
        // plus haut que lui, le lac l'emporte (GetTileLakes).
        std::vector<double> level(ground.size());
        std::fill(incoming.begin(), incoming.end(), inf);
        for (const std::uint32_t r : order) {
            const std::size_t base = static_cast<std::size_t>(r) * Samples;
            double previous = incoming[r];
            for (std::uint32_t k = 0; k < Samples; ++k) {
                const std::size_t slot = base + k;
                const double middle = low[slot] + std::min(0.5 * (high[slot] - low[slot]), RiverMaxFill);
                previous = std::min(middle, previous);
                level[slot] = previous;
            }
            if (down[r] != NoNode) {
                incoming[down[r]] = std::min(incoming[down[r]], level[base + RiverPieces - 1]);
            }
        }

        // Rangement sur 16 bits, avec les niveaux des autres points : le pas peut changer.
        std::vector<double> water(count);
        for (std::uint32_t node = 0; node < count; ++node) {
            water[node] = GetWaterLevel(node);
        }
        double lowWater = inf;
        double highWater = -inf;
        for (std::uint32_t node = 0; node < count; ++node) {
            if (GetCanonical(node) == node) {
                if (indexOf[node] != NoNode) {
                    water[node] = level[static_cast<std::size_t>(indexOf[node]) * Samples];
                }
                lowWater = std::min(lowWater, water[node]);
                highWater = std::max(highWater, water[node]);
            }
        }
        // Les autres points jamais plus bas que leur receveur : le niveau des cours d'eau a pu monter (creux remplis).
        {
            std::vector<std::uint8_t> done(count, 0);
            std::vector<std::uint32_t> path;
            for (std::uint32_t node = 0; node < count; ++node) {
                std::uint32_t at = node;
                path.clear();
                while (GetCanonical(at) == at && !done[at] && indexOf[at] == NoNode && m_direction[at] != Outlet) {
                    path.push_back(at);
                    done[at] = 1;
                    at = GetCanonical(GetReceiver(at));
                }
                for (std::size_t k = path.size(); k-- > 0;) {
                    const std::uint32_t receiver = GetCanonical(GetReceiver(path[k]));
                    if (GetLakeLevel(receiver) == NoLake) {
                        water[path[k]] = std::max(water[path[k]], water[receiver]);
                    }
                }
            }
        }
        for (const double value : level) {
            lowWater = std::min(lowWater, value);
            highWater = std::max(highWater, value);
        }
        m_waterStep = std::max((highWater - lowWater) / 65535.0, 1.0e-3);
        m_waterBase = lowWater;
        const auto code = [&](double value) {
            return static_cast<std::uint16_t>(std::clamp(std::nearbyint((value - lowWater) / m_waterStep), 0.0, 65535.0));
        };
        for (std::uint32_t node = 0; node < count; ++node) {
            if (GetCanonical(node) == node) {
                m_water[node] = code(water[node]);
            }
        }
        for (std::uint32_t node = 0; node < count; ++node) {
            m_water[node] = m_water[GetCanonical(node)];
        }
        // La carte elle-même creusée jusqu'au niveau (plus le haut des berges) aux points du tracé : les seuils que le
        // cours d'eau entaille (creux de moins de lakeArea, jusqu'à 50 m sur Sol) deviennent des gorges de la carte,
        // vues par toutes les tuiles, et non une tranchée des seules tuiles fines.
        for (std::uint32_t r = 0; r < rivers; ++r) {
            const std::uint32_t node = m_profileNodes[r];
            const std::size_t slot = static_cast<std::size_t>(r) * Samples;
            const double excess = ground[slot] - (level[slot] + RiverBankRise);
            if (!wet[slot] && excess > 0.0) {
                m_carve[node] = static_cast<float>(std::max(static_cast<double>(m_carve[node]) - excess, -m_depth));
            }
        }
        for (std::uint32_t node = 0; node < count; ++node) {
            m_carve[node] = m_carve[GetCanonical(node)];
        }
        // Le sol entre deux points après ces gorges : creusées dans la carte (bilinéaire, sur une maille autour d'elles),
        // elles abaissent aussi le tracé des affluents voisins, échantillonné avant. Leur niveau descend alors avec ce
        // sol (RiverBankRise au-dessus au plus), sans passer sous le niveau du receveur ni remonter vers l'aval : sur
        // Sol, un affluent restait tenu 130 m au-dessus de la gorge où il se jette, son eau suspendue au-dessus de la
        // pente. Les points de la carte gardent leur niveau (déjà creusés jusqu'à lui).
        ParallelRange(rivers, threads, [&](std::uint32_t begin, std::uint32_t end) {
            std::array<Math::Vector3d, Samples> points;
            for (std::uint32_t r = begin; r < end; ++r) {
                const std::size_t base = static_cast<std::size_t>(r) * Samples;
                const double floor = down[r] != NoNode ? level[static_cast<std::size_t>(down[r]) * Samples] : level[base + RiverPieces];
                GetRiverPoints(m_profileNodes[r], points.data());
                double previous = level[base];
                for (std::uint32_t k = 1; k < RiverPieces; ++k) {
                    const Math::Vector3d direction = Math::Normalize(points[k]);
                    const std::size_t slot = base + k;
                    if (!wet[slot]) {
                        const double lowered = terrain.GetReliefHeight(direction, octaves) + GetCarve(direction) + RiverBankRise;
                        level[slot] = std::max(std::min(level[slot], lowered), std::min(floor, level[slot]));
                    }
                    previous = std::min(previous, level[slot]);
                    level[slot] = previous;
                }
            }
        });
        m_profile.resize(static_cast<std::size_t>(rivers) * (RiverPieces - 1));
        for (std::uint32_t r = 0; r < rivers; ++r) {
            for (std::uint32_t k = 1; k < RiverPieces; ++k) {
                m_profile[static_cast<std::size_t>(r) * (RiverPieces - 1) + k - 1] = code(level[static_cast<std::size_t>(r) * Samples + k]);
            }
        }
    }

    void ErosionMap::BuildNearFlow(unsigned threads) {
        if (threads == 0) {
            threads = std::max(1u, std::thread::hardware_concurrency());
        }
        const std::uint32_t count = GetNodeCount();
        std::vector<std::uint16_t> current(count);
        std::vector<std::uint16_t> next(count);
        for (std::uint32_t node = 0; node < count; ++node) {
            current[node] = FlowCode(m_flow[node]);
        }
        // Un pas de plus à chaque passe ; seuls les représentants comptent (les voisins en sont tous).
        for (std::uint32_t pass = 0; pass < RiverReach; ++pass) {
            ParallelRange(count, threads, [&](std::uint32_t begin, std::uint32_t end) {
                for (std::uint32_t node = begin; node < end; ++node) {
                    std::uint16_t code = current[node];
                    if (GetCanonical(node) == node) {
                        std::uint32_t neighbors[8];
                        GetNeighbors(node, neighbors);
                        for (const std::uint32_t other : neighbors) {
                            code = other != NoNode ? std::max(code, current[other]) : code;
                        }
                    }
                    next[node] = code;
                }
            });
            current.swap(next);
        }
        m_nearFlow = std::move(current);
    }

    namespace {
        // Profil d'un lit de cette largeur et de cette profondeur (m) : creusement, lit, berges à la distance s (m) du
        // tracé. extent : où il s'arrête (au plus cap, croît avec la largeur). Talus doux (6 fois la profondeur, 8 m au
        // moins) : on descend à pied dans l'eau.
        struct RiverProfile
        {
            double half = 0.0, depth = 0.0, slope = 0.0, banks = 0.0, reach = 0.0, plain = 0.0;

            RiverProfile(double width, double bedDepth, double cap)
                : half(0.5 * width), depth(std::clamp(bedDepth, 0.5, ErosionMap::MaxRiverDepth)),
                  slope(std::min(std::max({6.0 * depth, 0.5 * width, 8.0}), cap - half)),
                  banks(std::min(3.0 * width + 20.0, cap - half)), reach(std::max(cap, half + slope + 1.0)),
                  plain(std::min(reach, half + slope + 6.0 * half + 60.0)) {}
            // Jusqu'où le cours d'eau touche le sol : RiverCap mailles. La plaine (RiverPoint::smooth) et les flancs de
            // la vallée (RiverPoint::ceiling) s'arrêtent avant (plain) : sur toute cette largeur, le relief lissé faisait
            // une bande plate de sable de plage le long des rivières près de la mer.
            double Extent() const { return reach; }
            // Fond arrondi jusqu'au bord du lit (0,65 de la profondeur), puis le talus jusqu'au sol ; le sable et le
            // gravier jusqu'au haut du talus, les berges humides plus loin. level : niveau du cours d'eau en ce point ;
            // nearest : la distance du plus proche déjà vu (lui seul donne flat, floor et water).
            double Carve(double s) const {
                if (s < half) {
                    return depth * (1.0 - 0.35 * (s / half) * (s / half));
                }
                return s < half + slope ? 0.65 * depth * (1.0 - SmoothStep(0.0, slope, s - half)) : 0.0;
            }
            void Apply(double s, double level, RiverPoint& point, double& nearest) const {
                const double carve = Carve(s);
                point.depth = std::max(point.depth, carve);
                // Sable plein jusqu'au bord de l'eau (half + 0,63 slope, où Carve passe sous WaterDrop de la profondeur),
                // puis des galets qui s'effacent jusqu'au haut du talus. Le talus s'élargit avec le lit (0,5 largeur) :
                // sur un fleuve large, le sable s'arrêtait des dizaines de mètres avant l'eau, l'herbe se voyait dessous.
                point.bed = std::max(point.bed, 1.0 - SmoothStep(half + 0.65 * slope, half + slope + 2.0, s));
                point.bank = std::max(point.bank, 1.0 - SmoothStep(half, half + banks, s));
                const double smooth = std::nearbyint((1.0 - SmoothStep(half + slope, plain, s)) * 255.0) / 255.0;
                point.smooth = std::max(point.smooth, smooth);
                const double wall = std::max(s - half - slope, 0.0);
                const double end = std::max(s - 0.6 * plain, 0.0) / (0.4 * plain);
                point.ceiling = std::min(point.ceiling, level + RiverBankRise + RiverValleyGrade * wall + 5000.0 * end * end);
                // Dans la plaine seulement : les tuiles sans plaine n'envoient rien au GPU (GetTileRivers).
                if (smooth > 0.0) {
                    point.bound = std::max(point.bound, level + RiverBankRise - RiverBankFall * wall);
                }
                if (s < nearest) {
                    nearest = s;
                    // Fond lisse dans le lit, mêlé au sol sur le talus ; l'eau 0,3 de la profondeur sous le niveau, dans le
                    // lit et sur le talus seulement : à côté d'un cours d'eau qui descend vite, le sol des berges passe
                    // sous ce niveau (de l'eau y apparaissait hors du lit).
                    point.flat = std::nearbyint((1.0 - SmoothStep(half, half + slope, s)) * 255.0) / 255.0;
                    point.floor = level - carve;
                    point.level = level;
                    point.water = point.flat > 0.0 ? level - WaterDrop * depth : ErosionMap::NoLake;
                }
            }
        };

        // Tracé d'un pas d'un cours d'eau (BuildRiverCurves) : ses morceaux, sa corde et l'écart du tracé à elle, pour
        // écarter vite les points qu'il ne touche pas (unités du rayon).
        struct RiverCurve
        {
            std::array<Math::Vector3d, RiverPieces + 1> points;
            std::array<Math::Vector3d, RiverPieces> pieces;
            std::array<double, RiverPieces> inverse; // 1 / |morceau|²
            Math::Vector3d chord;
            double chordInverse = 0.0;
            double reach = 0.0; // écart du tracé à la corde, plus ce que touche le lit
            std::array<double, RiverPieces + 1> widths{}; // largeur du lit à chaque point (m)
            std::array<double, RiverPieces + 1> depths{}; // profondeur du lit à chaque point (m)
            std::array<double, RiverPieces + 1> levels{}; // niveau de l'eau à chaque point (m)
            double extent = 0.0; // m

            // Distance (unités du rayon) de q à la corde.
            double ChordDistance(const Math::Vector3d& q) const {
                const Math::Vector3d from = q - points[0];
                const double f = std::clamp(Math::Dot(from, chord) * chordInverse, 0.0, 1.0);
                return Math::Length(from - chord * f);
            }
        };
        // Tracés qui peuvent toucher une maille, gardés pour les suivantes : les points voisins (une tuile, la collision
        // autour du joueur) tombent presque tous dans les mêmes mailles.
        struct RiverCell
        {
            const ErosionMap* map = nullptr;
            std::uint64_t key = 0;
            RiverSettings settings;
            std::uint32_t face = 0, i = 0, j = 0;
            std::vector<RiverCurve> curves;
            std::vector<const RiverCurve*> near; // ceux qui approchent les points de l'appel `nearCall`
            std::uint64_t nearCall = 0;
        };
        // Mailles gardées par fil d'un appel à l'autre : toutes celles d'une tuile (une tuile de plusieurs kilomètres en
        // traverse des dizaines, rangée après rangée), et celles des tuiles voisines qui suivent. Au-delà, vidées au
        // début d'un appel. Quatre seulement faisaient refaire les tracés d'une maille à chaque rangée de la tuile :
        // jusqu'à 40 ms pour les tuiles d'une image en vol rapide.
        constexpr std::size_t MaxRiverCells = 256;
    }

    RiverPoint ErosionMap::GetRiver(const Math::Vector3d& direction, const RiverSettings& settings) const {
        RiverPoint point;
        GetRivers(std::span(&direction, 1), settings, std::span(&point, 1));
        return point;
    }

    void ErosionMap::GetRivers(std::span<const Math::Vector3d> directions, const RiverSettings& settings, std::span<RiverPoint> out) const {
        GetRiverGrid(0, {}, {}, directions, settings, out);
    }

    void ErosionMap::GetRiverGrid(std::uint32_t gridFace, std::span<const double> gridU, std::span<const double> gridV,
                                  std::span<const Math::Vector3d> directions, const RiverSettings& settings, std::span<RiverPoint> out) const {
        std::fill(out.begin(), out.end(), RiverPoint{});
        if (IsEmpty() || m_nearFlow.empty() || !(settings.width > 0.0) || !(settings.radius > 0.0) || directions.empty()) {
            return;
        }
        const std::uint32_t n = m_resolution;
        const double size = static_cast<double>(n);
        const auto minFlow = static_cast<float>(settings.minFlow);
        const double radius = settings.radius;
        const double cellMeters = radius * (std::numbers::pi / 2.0) / size; // m entre deux points (projection équi-angle)
        const double cap = RiverCap * cellMeters;
        // Sphère des points demandés : seuls les tracés qui l'approchent sont lus pour chacun (rien n'est perdu).
        Math::Vector3d center{};
        for (const Math::Vector3d& d : directions) {
            center += d;
        }
        center = center / static_cast<double>(directions.size());
        double bound = 0.0;
        for (const Math::Vector3d& d : directions) {
            bound = std::max(bound, Math::Length(d - center));
        }
        thread_local std::vector<RiverCell> cells; // les cellCount premières servent (les autres gardent leur mémoire)
        thread_local std::size_t cellCount = 0;
        thread_local std::uint64_t call = 0;
        ++call;
        if (cellCount > MaxRiverCells) {
            cellCount = 0;
        }
        std::size_t last = 0; // maille du point précédent : presque toujours celle du suivant
        for (std::size_t k = 0; k < directions.size(); ++k) {
            const Math::Vector3d& q = directions[k];
            std::uint32_t face = gridFace;
            double u = gridU.empty() ? -1.0 : gridU[k % gridU.size()];
            double v = gridV.empty() ? -1.0 : gridV[k / std::max<std::size_t>(gridU.size(), 1)];
            if (u < 0.0 || u > size || v < 0.0 || v > size) {
                Locate(q, face, u, v);
            }
            const auto i0 = static_cast<std::uint32_t>(std::min(std::floor(u), size - 1.0));
            const auto j0 = static_cast<std::uint32_t>(std::min(std::floor(v), size - 1.0));
            if (m_nearFlow[Canonical(face, i0, j0)] < FlowCode(minFlow)) {
                continue; // aucun cours d'eau assez gros à RiverReach pas
            }
            const auto matches = [&](const RiverCell& cell) {
                return cell.map == this && cell.key == m_key && cell.face == face && cell.i == i0 && cell.j == j0
                    && cell.settings == settings;
            };
            std::size_t slot = last;
            if (slot >= cellCount || !matches(cells[slot])) {
                slot = 0;
                while (slot < cellCount && !matches(cells[slot])) {
                    ++slot;
                }
            }
            if (slot == cellCount) {
                if (cellCount == cells.size()) {
                    cells.emplace_back();
                }
                ++cellCount;
                RiverCell& cell = cells[slot];
                cell.map = this;
                cell.key = m_key;
                cell.settings = settings;
                cell.face = face;
                cell.i = i0;
                cell.j = j0;
                cell.curves.clear();
                BuildRiverCurves(face, i0, j0, settings, [&](const Math::Vector3d* points, const double* widths, const double* depths,
                                                             const double* levels) {
                    RiverCurve curve;
                    std::copy(points, points + RiverPieces + 1, curve.points.begin());
                    for (std::uint32_t p = 0; p < RiverPieces; ++p) {
                        curve.pieces[p] = points[p + 1] - points[p];
                        const double piece2 = Math::Dot(curve.pieces[p], curve.pieces[p]);
                        curve.inverse[p] = piece2 > 0.0 ? 1.0 / piece2 : 0.0;
                    }
                    curve.chord = points[RiverPieces] - points[0];
                    const double chord2 = Math::Dot(curve.chord, curve.chord);
                    curve.chordInverse = chord2 > 0.0 ? 1.0 / chord2 : 0.0;
                    std::copy(widths, widths + RiverPieces + 1, curve.widths.begin());
                    std::copy(depths, depths + RiverPieces + 1, curve.depths.begin());
                    std::copy(levels, levels + RiverPieces + 1, curve.levels.begin());
                    curve.extent = RiverProfile(*std::max_element(widths, widths + RiverPieces + 1), *std::max_element(depths, depths + RiverPieces + 1), cap).Extent();
                    // La distance à la corde est convexe : un morceau s'en écarte au plus à l'un de ses bouts.
                    for (const Math::Vector3d& p : curve.points) {
                        curve.reach = std::max(curve.reach, curve.ChordDistance(p));
                    }
                    curve.reach += curve.extent / radius;
                    cell.curves.push_back(curve);
                });
                cell.nearCall = 0;
            }
            last = slot;
            RiverCell& cell = cells[slot];
            if (cell.nearCall != call) {
                cell.near.clear();
                for (const RiverCurve& curve : cell.curves) {
                    if (curve.ChordDistance(center) < curve.reach + bound) {
                        cell.near.push_back(&curve);
                    }
                }
                cell.nearCall = call;
            }
            RiverPoint& point = out[k];
            double nearest = std::numeric_limits<double>::max();
            for (const RiverCurve* curve : cell.near) {
                if (curve->ChordDistance(q) >= curve->reach) {
                    continue;
                }
                double nearest2 = std::numeric_limits<double>::max();
                double nearestWidth = 0.0;
                double nearestDepth = 0.0;
                double nearestLevel = 0.0;
                for (std::uint32_t p = 0; p < RiverPieces; ++p) {
                    const Math::Vector3d from = q - curve->points[p];
                    const double f = std::clamp(Math::Dot(from, curve->pieces[p]) * curve->inverse[p], 0.0, 1.0);
                    const Math::Vector3d gap = from - curve->pieces[p] * f;
                    const double distance2 = Math::Dot(gap, gap);
                    if (distance2 < nearest2) {
                        nearest2 = distance2;
                        nearestWidth = curve->widths[p] + (curve->widths[p + 1] - curve->widths[p]) * f;
                        nearestDepth = curve->depths[p] + (curve->depths[p + 1] - curve->depths[p]) * f;
                        nearestLevel = curve->levels[p] + (curve->levels[p + 1] - curve->levels[p]) * f;
                    }
                }
                const double s = std::sqrt(nearest2) * radius;
                if (s < curve->extent) {
                    RiverProfile(nearestWidth, nearestDepth, cap).Apply(s, nearestLevel, point, nearest);
                }
            }
            // Les flancs d'une vallée plus basse (ceiling) ne coupent pas les berges d'une rivière plus haute (bound).
            point.ceiling = std::max(point.ceiling, point.bound);
        }
    }

    void ErosionMap::BuildRiverRibbon(const Math::Vector3d& direction, double range, const RiverSettings& settings,
                                      const Math::Vector3d& origin, RiverRibbon& out) const {
        out.Clear();
        if (IsEmpty() || !(settings.width > 0.0) || !(settings.radius > 0.0)) {
            return;
        }
        const double size = static_cast<double>(m_resolution);
        const double radius = settings.radius;
        const double cellMeters = radius * (std::numbers::pi / 2.0) / size;
        const double cap = RiverCap * cellMeters;
        const auto minFlow = static_cast<float>(settings.minFlow);
        // Points à portée, de voisin en voisin (coutures comprises) : un tracé part de chacun vers son receveur.
        std::uint32_t face = 0;
        double u = 0.0;
        double v = 0.0;
        Locate(direction, face, u, v);
        const auto start = Canonical(face, static_cast<std::uint32_t>(std::nearbyint(std::clamp(u, 0.0, size))),
                                     static_cast<std::uint32_t>(std::nearbyint(std::clamp(v, 0.0, size))));
        const auto steps = static_cast<std::uint32_t>(std::min(std::ceil(range / cellMeters) + 2.0, 256.0));
        std::vector<std::uint32_t> seen{start};
        std::unordered_map<std::uint32_t, bool> visited{{start, true}};
        std::size_t begin = 0;
        for (std::uint32_t step = 0; step < steps; ++step) {
            const std::size_t end = seen.size();
            for (std::size_t k = begin; k < end; ++k) {
                std::uint32_t neighbors[8];
                GetNeighbors(seen[k], neighbors);
                for (const std::uint32_t other : neighbors) {
                    if (other != NoNode && visited.emplace(other, true).second) {
                        seen.push_back(other);
                    }
                }
            }
            begin = end;
        }
        // Colonnes du ruban en travers (fractions de half, puis de slope au-delà) : le fond arrondi, le talus, le bord
        // où l'eau s'arrête (RiverProfile::Apply : de l'eau là où le lit creuse plus que WaterDrop de sa profondeur).
        constexpr std::array<double, 5> Bed{0.0, 0.5, 1.0, 1.0, 1.0};
        constexpr std::array<double, 5> Bank{0.0, 0.0, 0.0, 0.5, 1.0};
        constexpr auto Columns = static_cast<std::uint32_t>(2 * Bed.size() - 1);
        const double range2 = (range / radius) * (range / radius);
        for (const std::uint32_t node : seen) {
            if (m_flow[node] < minFlow || m_direction[node] == Outlet) {
                continue;
            }
            AddRiverCurve(node, settings, [&](const Math::Vector3d* points, const double* widths, const double* depths, const double* levels) {
                bool near = false;
                for (std::uint32_t k = 0; k <= RiverPieces && !near; ++k) {
                    const Math::Vector3d gap = points[k] - direction;
                    near = Math::Dot(gap, gap) <= range2;
                }
                if (!near) {
                    return;
                }
                const auto first = static_cast<std::uint32_t>(out.positions.size());
                for (std::uint32_t k = 0; k <= RiverPieces; ++k) {
                    const RiverProfile profile(widths[k], depths[k], cap);
                    const Math::Vector3d along = points[std::min(k + 1, RiverPieces)] - points[k > 0 ? k - 1 : 0];
                    const Math::Vector3d up = Math::Normalize(points[k]);
                    const Math::Vector3d side = Math::Normalize(Math::Cross(along, up));
                    const double water = levels[k] - WaterDrop * profile.depth;
                    for (std::uint32_t c = 0; c < Columns; ++c) {
                        const std::uint32_t index = c < Bed.size() ? static_cast<std::uint32_t>(Bed.size()) - 1 - c : c - static_cast<std::uint32_t>(Bed.size()) + 1;
                        const double s = Bed[index] * profile.half + Bank[index] * profile.slope;
                        const double across = c < Bed.size() - 1 ? -s : s;
                        const Math::Vector3d d = Math::Normalize(points[k] + side * (across / radius));
                        const double floor = levels[k] - profile.Carve(s);
                        const Math::Vector3d p = d * (radius + floor) - origin;
                        out.positions.emplace_back(static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z));
                        out.ups.emplace_back(static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z));
                        out.depths.push_back(static_cast<float>(water - floor));
                    }
                }
                for (std::uint32_t k = 0; k < RiverPieces; ++k) {
                    for (std::uint32_t c = 0; c + 1 < Columns; ++c) {
                        const std::uint32_t a = first + k * Columns + c;
                        const std::uint32_t b = a + Columns;
                        out.indices.insert(out.indices.end(), {a, a + 1, b, a + 1, b + 1, b});
                    }
                }
            });
        }
    }

    void ErosionMap::BuildRiverCurves(std::uint32_t face, std::uint32_t i0, std::uint32_t j0, const RiverSettings& settings,
                                      const std::function<void(const Math::Vector3d*, const double*, const double*, const double*)>& add) const {
        // Points d'où part un cours d'eau à RiverSearch pas au plus d'un coin de la maille : la grille de la face loin
        // de son bord, sinon de voisin en voisin (coutures comprises).
        const std::uint32_t n = m_resolution;
        const auto minFlow = static_cast<float>(settings.minFlow);
        thread_local std::vector<std::uint32_t> nodes;
        nodes.clear();
        const auto keep = [&](std::uint32_t node) { return m_flow[node] >= minFlow && m_direction[node] != Outlet; };
        if (i0 > RiverSearch && j0 > RiverSearch && i0 + RiverSearch + 2 <= n && j0 + RiverSearch + 2 <= n) {
            for (std::uint32_t j = j0 - RiverSearch; j <= j0 + RiverSearch + 1; ++j) {
                for (std::uint32_t i = i0 - RiverSearch; i <= i0 + RiverSearch + 1; ++i) {
                    const std::uint32_t node = GetNode(face, i, j);
                    if (keep(node)) {
                        nodes.push_back(node);
                    }
                }
            }
        } else {
            thread_local std::vector<std::uint32_t> seen;
            seen.clear();
            const auto visit = [&](std::uint32_t node) {
                if (node != NoNode && std::find(seen.begin(), seen.end(), node) == seen.end()) {
                    seen.push_back(node);
                }
            };
            for (std::uint32_t k = 0; k < 4; ++k) {
                visit(Canonical(face, i0 + (k & 1), j0 + (k >> 1)));
            }
            std::size_t begin = 0;
            for (std::uint32_t step = 0; step < RiverSearch; ++step) {
                const std::size_t end = seen.size();
                for (std::size_t k = begin; k < end; ++k) {
                    std::uint32_t neighbors[8];
                    GetNeighbors(seen[k], neighbors);
                    for (const std::uint32_t other : neighbors) {
                        visit(other);
                    }
                }
                begin = end;
            }
            for (const std::uint32_t node : seen) {
                if (keep(node)) {
                    nodes.push_back(node);
                }
            }
        }

        for (const std::uint32_t node : nodes) {
            AddRiverCurve(node, settings, add);
        }
    }

    void ErosionMap::AddRiverCurve(std::uint32_t node, const RiverSettings& settings,
                                   const std::function<void(const Math::Vector3d*, const double*, const double*, const double*)>& add) const {
        // Largeur selon la racine du débit, de minWidth (les ruisseaux) à width (les fleuves), au plus RiverMaxWidth
        // maille : le lit et ses berges restent à RiverCap mailles du tracé.
        const double cellMeters = settings.radius * (std::numbers::pi / 2.0) / static_cast<double>(m_resolution);
        const double maxWidth = std::max(MinRiverWidth, std::min(settings.width, RiverMaxWidth * cellMeters));
        const double minWidth = std::clamp(settings.minWidth, MinRiverWidth, maxWidth);
        const auto widthOf = [&](double flow) {
            const double share = settings.fullFlow > 0.0 ? std::min(flow / settings.fullFlow, 1.0) : 1.0;
            return std::clamp(settings.width * std::sqrt(share), minWidth, maxWidth);
        };
        const std::uint32_t down = GetReceiver(node);
        std::array<Math::Vector3d, RiverPieces + 1> points;
        GetRiverPoints(node, points.data());
        // Le niveau relevé le long du tracé (BuildRiverProfile), sinon droit d'un point à l'autre.
        std::array<double, RiverPieces + 1> levels;
        levels[0] = GetWaterLevel(node);
        levels[RiverPieces] = GetWaterLevel(down);
        const auto found = std::lower_bound(m_profileNodes.begin(), m_profileNodes.end(), node);
        for (std::uint32_t k = 1; k < RiverPieces; ++k) {
            levels[k] = found != m_profileNodes.end() && *found == node
                            ? m_waterBase + m_waterStep * static_cast<double>(m_profile[static_cast<std::size_t>(found - m_profileNodes.begin()) * (RiverPieces - 1) + k - 1])
                            : levels[0] + (levels[RiverPieces] - levels[0]) * (static_cast<double>(k) / RiverPieces);
        }
        // Largeur : celle du point, qui rejoint celle de l'aval sur le cours principal (un affluent garde la
        // sienne jusqu'au confluent). Gués et trous d'eau : un tirage par point de la carte et un au milieu du pas,
        // lissés entre eux (de 230 m en 230 m environ sur Sol) ; plus large, moins profond. Les deux bouts sont
        // tirés du numéro de leur point : le pas suivant repart du même gué.
        const double startWidth = widthOf(m_flow[node]);
        const double endWidth = MainDonor(down) == node ? widthOf(m_flow[down]) : startWidth;
        const std::array<double, 3> swings{2.0 * NodeRandom(node ^ 0x5bd1e995u) - 1.0, 2.0 * NodeRandom(node * 9u + 0x27d4eb2du) - 1.0,
                                           2.0 * NodeRandom(down ^ 0x5bd1e995u) - 1.0};
        std::array<double, RiverPieces + 1> widths;
        std::array<double, RiverPieces + 1> depths;
        for (std::uint32_t k = 0; k <= RiverPieces; ++k) {
            const double t = static_cast<double>(k) / RiverPieces;
            const std::uint32_t half = k * 2 < RiverPieces ? 0 : 1;
            const double swing = swings[half] + (swings[half + 1] - swings[half]) * SmoothStep(0.0, 1.0, 2.0 * t - static_cast<double>(half));
            widths[k] = std::clamp((startWidth + (endWidth - startWidth) * t) * (1.0 + RiverWidthSwing * swing), MinRiverWidth, maxWidth);
            const double mean = RiverDepth + RiverDepthPerWidth * std::max(widths[k] - 20.0, 0.0);
            depths[k] = mean * (1.0 - RiverDepthSwing * swing);
        }
        add(points.data(), widths.data(), depths.data(), levels.data());
    }

    std::uint32_t ErosionMap::MainDonor(std::uint32_t node) const {
        std::uint32_t neighbors[8];
        GetNeighbors(node, neighbors);
        std::uint32_t best = NoNode;
        for (const std::uint32_t other : neighbors) {
            if (other == NoNode || m_direction[other] == Outlet || GetReceiver(other) != node) {
                continue;
            }
            if (best == NoNode || m_flow[other] > m_flow[best] || (m_flow[other] == m_flow[best] && other < best)) {
                best = other;
            }
        }
        return best;
    }

    void ErosionMap::GetRiverPoints(std::uint32_t node, Math::Vector3d* points) const {
        const std::uint32_t down = GetReceiver(node);
        const Math::Vector3d a = GetNodeDirection(node);
        const Math::Vector3d b = GetNodeDirection(down);
        const Math::Vector3d chord = b - a;
        const double length = Math::Length(chord);
        // Catmull-Rom de l'amont (affluent principal) à l'aval du suivant, plus un méandre nul et plat aux deux
        // bouts (16.t²(1 - t)²) : le tracé reste lisse d'un pas à l'autre.
        const std::uint32_t donor = MainDonor(node);
        const Math::Vector3d p0 = donor != NoNode ? GetNodeDirection(donor) : a * 2.0 - b;
        const std::uint32_t after = GetReceiver(down);
        const Math::Vector3d p3 = after != down ? GetNodeDirection(after) : b * 2.0 - a;
        const Math::Vector3d side = Math::Normalize(Math::Cross(chord, a + b));
        const double meander = (NodeRandom(node) - 0.5) * 2.0 * MeanderShare * length;
        for (std::uint32_t k = 0; k <= RiverPieces; ++k) {
            const double t = static_cast<double>(k) / RiverPieces;
            const double t2 = t * t;
            const double t3 = t2 * t;
            const double bump = 16.0 * t2 * (1.0 - t) * (1.0 - t);
            points[k] = (a * 2.0 + (b - p0) * t + (p0 * 2.0 - a * 5.0 + b * 4.0 - p3) * t2 + (a * 3.0 - p0 - b * 3.0 + p3) * t3) * 0.5
                      + side * (meander * bump);
        }
    }

    double ErosionMap::SampleFace(std::uint32_t face, double u, double v) const {
        const std::uint32_t n = m_resolution;
        const std::uint32_t m = n + 1;
        const float* data = &m_carve[static_cast<std::size_t>(face) * m * m];
        const double size = static_cast<double>(n);
        u = std::clamp(u, 0.0, size);
        v = std::clamp(v, 0.0, size);
        const auto i0 = static_cast<std::uint32_t>(std::min(std::floor(u), size - 1.0));
        const auto j0 = static_cast<std::uint32_t>(std::min(std::floor(v), size - 1.0));
        const double fu = u - static_cast<double>(i0);
        const double fv = v - static_cast<double>(j0);
        const auto at = [&](std::uint32_t i, std::uint32_t j) { return static_cast<double>(data[j * m + i]); };
        const double bilinear = (at(i0, j0) * (1.0 - fu) + at(i0 + 1, j0) * fu) * (1.0 - fv)
                              + (at(i0, j0 + 1) * (1.0 - fu) + at(i0 + 1, j0 + 1) * fu) * fv;
        // Distance au bord de la face (en mailles) : bilinéaire sur la première maille, Catmull-Rom à partir de la
        // deuxième (ses 4 x 4 points restent alors dans la face).
        const double edge = std::min({u, size - u, v, size - v});
        const double x = std::clamp(edge - 1.0, 0.0, 1.0);
        const double blend = x * x * (3.0 - 2.0 * x);
        double carve = bilinear;
        if (blend > 0.0) {
            const auto weights = [](double t, double (&w)[4]) {
                const double t2 = t * t;
                const double t3 = t2 * t;
                w[0] = 0.5 * (-t3 + 2.0 * t2 - t);
                w[1] = 0.5 * (3.0 * t3 - 5.0 * t2 + 2.0);
                w[2] = 0.5 * (-3.0 * t3 + 4.0 * t2 + t);
                w[3] = 0.5 * (t3 - t2);
            };
            double wu[4];
            double wv[4];
            weights(fu, wu);
            weights(fv, wv);
            double cubic = 0.0;
            for (std::uint32_t b = 0; b < 4; ++b) {
                double row = 0.0;
                for (std::uint32_t a = 0; a < 4; ++a) {
                    row += wu[a] * at(i0 + a - 1, j0 + b - 1);
                }
                cubic += wv[b] * row;
            }
            carve = bilinear + (cubic - bilinear) * blend;
        }
        return std::clamp(carve, -m_depth, m_rise);
    }

    void ErosionMap::SampleGrid(std::uint32_t face, std::span<const double> u, std::span<const double> v, float* out) const {
        // Comme SampleFace en chaque point, mais Catmull-Rom séparable loin des bords (deux mailles et plus) : les
        // quatre rangées de points d'une ligne sont combinées une fois pour toutes ses colonnes.
        const std::uint32_t n = m_resolution;
        const std::uint32_t m = n + 1;
        const double size = static_cast<double>(n);
        const float* data = &m_carve[static_cast<std::size_t>(face) * m * m];
        const auto weights = [](double t, std::array<double, 4>& w) {
            const double t2 = t * t;
            const double t3 = t2 * t;
            w = {0.5 * (-t3 + 2.0 * t2 - t), 0.5 * (3.0 * t3 - 5.0 * t2 + 2.0), 0.5 * (-3.0 * t3 + 4.0 * t2 + t), 0.5 * (t3 - t2)};
        };
        thread_local std::vector<std::uint32_t> columns;
        thread_local std::vector<std::array<double, 4>> columnWeights;
        thread_local std::vector<double> rows;
        columns.resize(u.size());
        columnWeights.resize(u.size());
        std::uint32_t first = m;
        std::uint32_t last = 0;
        for (std::size_t i = 0; i < u.size(); ++i) {
            const double x = std::clamp(u[i], 0.0, size);
            columns[i] = static_cast<std::uint32_t>(std::min(std::floor(x), size - 1.0));
            weights(x - static_cast<double>(columns[i]), columnWeights[i]);
            if (u[i] >= 2.0 && u[i] <= size - 2.0) {
                first = std::min(first, columns[i] - 1);
                last = std::max(last, columns[i] + 2);
            }
        }
        rows.resize(first <= last ? last - first + 1 : 0);
        for (std::size_t j = 0; j < v.size(); ++j) {
            if (v[j] < 0.0 || v[j] > size) {
                continue;
            }
            const auto j0 = static_cast<std::uint32_t>(std::min(std::floor(v[j]), size - 1.0));
            std::array<double, 4> wv;
            weights(v[j] - static_cast<double>(j0), wv);
            const bool inner = v[j] >= 2.0 && v[j] <= size - 2.0;
            if (inner) {
                for (std::uint32_t x = first; x <= last && first <= last; ++x) {
                    double sum = 0.0;
                    for (std::uint32_t b = 0; b < 4; ++b) {
                        sum += wv[b] * static_cast<double>(data[(j0 + b - 1) * m + x]);
                    }
                    rows[x - first] = sum;
                }
            }
            for (std::size_t i = 0; i < u.size(); ++i) {
                if (u[i] < 0.0 || u[i] > size) {
                    continue;
                }
                if (!inner || u[i] < 2.0 || u[i] > size - 2.0) {
                    out[j * u.size() + i] = static_cast<float>(SampleFace(face, u[i], v[j]));
                    continue;
                }
                const double* row = &rows[columns[i] - 1 - first];
                const std::array<double, 4>& wu = columnWeights[i];
                const double carve = wu[0] * row[0] + wu[1] * row[1] + wu[2] * row[2] + wu[3] * row[3];
                out[j * u.size() + i] = static_cast<float>(std::clamp(carve, -m_depth, m_rise));
            }
        }
    }

    void ErosionMap::Locate(const Math::Vector3d& direction, std::uint32_t& face, double& u, double& v) const {
        double s = 0.0;
        double t = 0.0;
        FaceFromDirection(direction, face, s, t);
        const double size = static_cast<double>(m_resolution);
        u = std::clamp((s + 1.0) * 0.5 * size, 0.0, size);
        v = std::clamp((t + 1.0) * 0.5 * size, 0.0, size);
    }

    double ErosionMap::GetCarve(const Math::Vector3d& direction) const {
        if (IsEmpty()) {
            return 0.0;
        }
        std::uint32_t face = 0;
        double u = 0.0;
        double v = 0.0;
        Locate(direction, face, u, v);
        return SampleFace(face, u, v);
    }

    double ErosionMap::SampleLake(std::uint32_t face, double u, double v) const {
        // Les points dont le poids bilinéaire n'est pas nul : un seul sur un point, deux sur une arête de maille.
        const double size = static_cast<double>(m_resolution);
        u = std::clamp(u, 0.0, size);
        v = std::clamp(v, 0.0, size);
        const auto i0 = static_cast<std::uint32_t>(std::floor(u));
        const auto j0 = static_cast<std::uint32_t>(std::floor(v));
        const std::uint32_t i1 = static_cast<double>(i0) < u ? i0 + 1 : i0;
        const std::uint32_t j1 = static_cast<double>(j0) < v ? j0 + 1 : j0;
        const std::uint16_t code = std::max(std::max(m_lake[GetNode(face, i0, j0)], m_lake[GetNode(face, i1, j0)]),
                                            std::max(m_lake[GetNode(face, i0, j1)], m_lake[GetNode(face, i1, j1)]));
        return code == 0 ? NoLake : m_lakeBase + m_lakeStep * static_cast<double>(code);
    }

    LakePoint ErosionMap::SampleLakePoint(std::uint32_t face, double u, double v) const {
        LakePoint point;
        point.level = SampleLake(face, u, v);
        if (point.level == NoLake) {
            return point;
        }
        const double size = static_cast<double>(m_resolution);
        u = std::clamp(u, 0.0, size);
        v = std::clamp(v, 0.0, size);
        const auto i0 = static_cast<std::uint32_t>(std::min(std::floor(u), size - 1.0));
        const auto j0 = static_cast<std::uint32_t>(std::min(std::floor(v), size - 1.0));
        const double fu = u - static_cast<double>(i0);
        const double fv = v - static_cast<double>(j0);
        const std::uint32_t corners[4] = {GetNode(face, i0, j0), GetNode(face, i0 + 1, j0), GetNode(face, i0, j0 + 1),
                                          GetNode(face, i0 + 1, j0 + 1)};
        const double weights[4] = {(1.0 - fu) * (1.0 - fv), fu * (1.0 - fv), (1.0 - fu) * fv, fu * fv};
        double ground = 0.0;
        double weight = 0.0;
        for (std::uint32_t k = 0; k < 4; ++k) {
            ground += weights[k] * static_cast<double>(m_ground[corners[k]]);
            weight += weights[k] * static_cast<double>(m_lakeWeight[corners[k]]);
        }
        point.ground = m_groundBase + m_groundStep * ground;
        point.weight = 0.5 * weight;
        return point;
    }

    double ErosionMap::SampleDeposit(std::uint32_t face, double u, double v) const {
        if (!m_hasFill) {
            return 0.0;
        }
        const double size = static_cast<double>(m_resolution);
        u = std::clamp(u, 0.0, size);
        v = std::clamp(v, 0.0, size);
        const auto i0 = static_cast<std::uint32_t>(std::min(std::floor(u), size - 1.0));
        const auto j0 = static_cast<std::uint32_t>(std::min(std::floor(v), size - 1.0));
        const double fu = u - static_cast<double>(i0);
        const double fv = v - static_cast<double>(j0);
        const double a = DepositWeight(m_fill[GetNode(face, i0, j0)]);
        const double b = DepositWeight(m_fill[GetNode(face, i0 + 1, j0)]);
        const double c = DepositWeight(m_fill[GetNode(face, i0, j0 + 1)]);
        const double d = DepositWeight(m_fill[GetNode(face, i0 + 1, j0 + 1)]);
        return (a + (b - a) * fu) * (1.0 - fv) + (c + (d - c) * fu) * fv;
    }

    double ErosionMap::GetDeposit(const Math::Vector3d& direction) const {
        if (!m_hasFill) {
            return 0.0;
        }
        std::uint32_t face = 0;
        double u = 0.0;
        double v = 0.0;
        Locate(direction, face, u, v);
        return SampleDeposit(face, u, v);
    }

    LakePoint ErosionMap::GetLakePoint(const Math::Vector3d& direction) const {
        if (IsEmpty()) {
            return {};
        }
        std::uint32_t face = 0;
        double u = 0.0;
        double v = 0.0;
        Locate(direction, face, u, v);
        return SampleLakePoint(face, u, v);
    }

    double ErosionMap::GetLakeLevel(const Math::Vector3d& direction) const {
        if (IsEmpty()) {
            return NoLake;
        }
        std::uint32_t face = 0;
        double u = 0.0;
        double v = 0.0;
        Locate(direction, face, u, v);
        return SampleLake(face, u, v);
    }

    ErosionMap::Sample ErosionMap::Get(const Math::Vector3d& direction) const {
        if (IsEmpty()) {
            return {};
        }
        std::uint32_t face = 0;
        double u = 0.0;
        double v = 0.0;
        Locate(direction, face, u, v);
        Sample sample;
        sample.carve = SampleFace(face, u, v);
        const double size = static_cast<double>(m_resolution);
        const auto i0 = static_cast<std::uint32_t>(std::min(std::floor(u), size - 1.0));
        const auto j0 = static_cast<std::uint32_t>(std::min(std::floor(v), size - 1.0));
        const double fu = u - static_cast<double>(i0);
        const double fv = v - static_cast<double>(j0);
        for (std::uint32_t k = 0; k < 4; ++k) {
            const double w = ((k & 1) ? fu : 1.0 - fu) * ((k >> 1) ? fv : 1.0 - fv);
            sample.flow += w * m_flow[GetNode(face, i0 + (k & 1), j0 + (k >> 1))];
        }
        return sample;
    }

    bool ErosionMap::Save(const std::filesystem::path& file) const {
        std::filesystem::path temporary = file;
        temporary += ".tmp";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out) {
                return false;
            }
            const std::uint32_t header[2] = {FileMagic, MethodVersion};
            out.write(reinterpret_cast<const char*>(header), sizeof(header));
            out.write(reinterpret_cast<const char*>(&m_key), sizeof(m_key));
            out.write(reinterpret_cast<const char*>(&m_level), sizeof(m_level));
            out.write(reinterpret_cast<const char*>(&m_depth), sizeof(m_depth));
            out.write(reinterpret_cast<const char*>(&m_rise), sizeof(m_rise));
            out.write(reinterpret_cast<const char*>(&m_lakeBase), sizeof(m_lakeBase));
            out.write(reinterpret_cast<const char*>(&m_lakeStep), sizeof(m_lakeStep));
            out.write(reinterpret_cast<const char*>(&m_waterBase), sizeof(m_waterBase));
            out.write(reinterpret_cast<const char*>(&m_waterStep), sizeof(m_waterStep));
            out.write(reinterpret_cast<const char*>(&m_groundBase), sizeof(m_groundBase));
            out.write(reinterpret_cast<const char*>(&m_groundStep), sizeof(m_groundStep));
            out.write(reinterpret_cast<const char*>(m_carve.data()), static_cast<std::streamsize>(m_carve.size() * sizeof(float)));
            out.write(reinterpret_cast<const char*>(m_fill.data()), static_cast<std::streamsize>(m_fill.size() * sizeof(float)));
            out.write(reinterpret_cast<const char*>(m_flow.data()), static_cast<std::streamsize>(m_flow.size() * sizeof(float)));
            out.write(reinterpret_cast<const char*>(m_direction.data()), static_cast<std::streamsize>(m_direction.size()));
            out.write(reinterpret_cast<const char*>(m_lake.data()), static_cast<std::streamsize>(m_lake.size() * sizeof(std::uint16_t)));
            out.write(reinterpret_cast<const char*>(m_water.data()), static_cast<std::streamsize>(m_water.size() * sizeof(std::uint16_t)));
            out.write(reinterpret_cast<const char*>(m_ground.data()), static_cast<std::streamsize>(m_ground.size() * sizeof(std::uint16_t)));
            out.write(reinterpret_cast<const char*>(m_lakeWeight.data()), static_cast<std::streamsize>(m_lakeWeight.size()));
            const auto rivers = static_cast<std::uint32_t>(m_profileNodes.size());
            out.write(reinterpret_cast<const char*>(&rivers), sizeof(rivers));
            out.write(reinterpret_cast<const char*>(m_profileNodes.data()), static_cast<std::streamsize>(rivers * sizeof(std::uint32_t)));
            out.write(reinterpret_cast<const char*>(m_profile.data()), static_cast<std::streamsize>(m_profile.size() * sizeof(std::uint16_t)));
            if (!out) {
                return false;
            }
        }
        std::error_code error;
        std::filesystem::rename(temporary, file, error);
        return !error;
    }

    bool ErosionMap::Load(const std::filesystem::path& file, std::uint64_t key) {
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            return false;
        }
        std::uint32_t header[2] = {};
        std::uint64_t storedKey = 0;
        std::uint32_t level = 0;
        double depth = 0.0;
        in.read(reinterpret_cast<char*>(header), sizeof(header));
        in.read(reinterpret_cast<char*>(&storedKey), sizeof(storedKey));
        in.read(reinterpret_cast<char*>(&level), sizeof(level));
        in.read(reinterpret_cast<char*>(&depth), sizeof(depth));
        double rise = 0.0;
        in.read(reinterpret_cast<char*>(&rise), sizeof(rise));
        double lakeBase = 0.0;
        double lakeStep = 0.0;
        in.read(reinterpret_cast<char*>(&lakeBase), sizeof(lakeBase));
        in.read(reinterpret_cast<char*>(&lakeStep), sizeof(lakeStep));
        double waterBase = 0.0;
        double waterStep = 0.0;
        in.read(reinterpret_cast<char*>(&waterBase), sizeof(waterBase));
        in.read(reinterpret_cast<char*>(&waterStep), sizeof(waterStep));
        double groundBase = 0.0;
        double groundStep = 0.0;
        in.read(reinterpret_cast<char*>(&groundBase), sizeof(groundBase));
        in.read(reinterpret_cast<char*>(&groundStep), sizeof(groundStep));
        if (!in || header[0] != FileMagic || header[1] != MethodVersion || storedKey != key || level > MaxLevel || !(depth >= 0.0) || !(rise >= 0.0)
            || !std::isfinite(lakeBase) || !(lakeStep > 0.0) || !std::isfinite(waterBase) || !(waterStep > 0.0)
            || !std::isfinite(groundBase) || !(groundStep > 0.0)) {
            return false;
        }
        const std::size_t side = (TileQuads << level) + 1;
        const std::size_t count = 6 * side * side;
        std::vector<float> carve(count);
        std::vector<float> fill(count);
        std::vector<float> flow(count);
        std::vector<std::uint8_t> direction(count);
        std::vector<std::uint16_t> lake(count);
        std::vector<std::uint16_t> water(count);
        std::vector<std::uint16_t> ground(count);
        std::vector<std::uint8_t> lakeWeight(count);
        in.read(reinterpret_cast<char*>(carve.data()), static_cast<std::streamsize>(count * sizeof(float)));
        in.read(reinterpret_cast<char*>(fill.data()), static_cast<std::streamsize>(count * sizeof(float)));
        in.read(reinterpret_cast<char*>(flow.data()), static_cast<std::streamsize>(count * sizeof(float)));
        in.read(reinterpret_cast<char*>(direction.data()), static_cast<std::streamsize>(count));
        in.read(reinterpret_cast<char*>(lake.data()), static_cast<std::streamsize>(count * sizeof(std::uint16_t)));
        in.read(reinterpret_cast<char*>(water.data()), static_cast<std::streamsize>(count * sizeof(std::uint16_t)));
        in.read(reinterpret_cast<char*>(ground.data()), static_cast<std::streamsize>(count * sizeof(std::uint16_t)));
        in.read(reinterpret_cast<char*>(lakeWeight.data()), static_cast<std::streamsize>(count));
        std::uint32_t rivers = 0;
        in.read(reinterpret_cast<char*>(&rivers), sizeof(rivers));
        if (!in || rivers > count) {
            return false;
        }
        std::vector<std::uint32_t> profileNodes(rivers);
        std::vector<std::uint16_t> profile(static_cast<std::size_t>(rivers) * (RiverPieces - 1));
        in.read(reinterpret_cast<char*>(profileNodes.data()), static_cast<std::streamsize>(rivers * sizeof(std::uint32_t)));
        in.read(reinterpret_cast<char*>(profile.data()), static_cast<std::streamsize>(profile.size() * sizeof(std::uint16_t)));
        if (!in || in.peek() != std::ifstream::traits_type::eof()
            || std::adjacent_find(profileNodes.begin(), profileNodes.end(), std::greater_equal<>()) != profileNodes.end()
            || (rivers > 0 && profileNodes.back() >= count)) {
            return false;
        }
        SetLevel(level);
        m_key = key;
        m_depth = depth;
        m_rise = rise;
        m_carve = std::move(carve);
        m_fill = std::move(fill);
        m_hasFill = std::ranges::any_of(m_fill, [](float f) { return f > 0.0f; });
        m_flow = std::move(flow);
        m_direction = std::move(direction);
        m_lake = std::move(lake);
        m_lakeBase = lakeBase;
        m_lakeStep = lakeStep;
        m_water = std::move(water);
        m_waterBase = waterBase;
        m_waterStep = waterStep;
        m_ground = std::move(ground);
        m_groundBase = groundBase;
        m_groundStep = groundStep;
        m_lakeWeight = std::move(lakeWeight);
        m_profileNodes = std::move(profileNodes);
        m_profile = std::move(profile);
        BuildNearFlow(0);
        return true;
    }

    ErosionMap ErosionMap::LoadOrBuild(const Terrain& terrain, const ErosionSettings& settings,
                                       const std::filesystem::path& cacheDirectory, unsigned threads) {
        const std::uint64_t key = GetKey(terrain, settings);
        const std::filesystem::path file = cacheDirectory / std::format("erosion-{:016x}.bin", key);
        ErosionMap map;
        std::error_code error;
        if (std::filesystem::exists(file, error)) {
            if (map.Load(file, key)) {
                return map;
            }
            Log::Warning("Érosion : cache {} illisible, carte recalculée", file.string());
        }
        map = Build(terrain, settings, threads);
        std::filesystem::create_directories(cacheDirectory, error);
        if (!map.Save(file)) {
            Log::Warning("Érosion : impossible d'enregistrer la carte dans {}", file.string());
        }
        return map;
    }

    namespace {
        // Cartes demandées par Request, partagées par la simulation et le rendu (comme un cache d'assets) : la même
        // planète n'est calculée qu'une fois.
        struct Requests
        {
            struct Entry
            {
                std::shared_future<std::shared_ptr<const ErosionMap>> map;
                std::uint64_t last = 0;
            };
            std::mutex mutex;
            std::unordered_map<std::uint64_t, Entry> entries;
            std::uint64_t clock = 0;
        };
        Requests& GetRequests() {
            static Requests requests;
            return requests;
        }
        constexpr std::size_t KeptMaps = 4;
    }

    std::shared_ptr<const ErosionMap> ErosionMap::Request(const Terrain& terrain, const ErosionSettings& settings, bool wait) {
        const std::uint64_t key = GetKey(terrain, settings);
        Requests& requests = GetRequests();
        std::shared_future<std::shared_ptr<const ErosionMap>> map;
        {
            std::lock_guard lock(requests.mutex);
            auto [entry, added] = requests.entries.try_emplace(key);
            if (added) {
                entry->second.map = std::async(std::launch::async, [terrain, settings] {
                    return std::make_shared<const ErosionMap>(
                        LoadOrBuild(terrain, settings, Platform::GetExecutableDirectory() / "Cache"));
                }).share();
            }
            entry->second.last = ++requests.clock;
            map = entry->second.map;
            // Au-delà de KeptMaps, la plus ancienne prête est oubliée (ceux qui l'utilisent la gardent).
            while (requests.entries.size() > KeptMaps) {
                auto oldest = requests.entries.end();
                for (auto it = requests.entries.begin(); it != requests.entries.end(); ++it) {
                    const bool ready = it->second.map.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                    if (it->first != key && ready && (oldest == requests.entries.end() || it->second.last < oldest->second.last)) {
                        oldest = it;
                    }
                }
                if (oldest == requests.entries.end()) {
                    break;
                }
                requests.entries.erase(oldest);
            }
        }
        if (wait || map.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            return map.get();
        }
        return nullptr;
    }
}
