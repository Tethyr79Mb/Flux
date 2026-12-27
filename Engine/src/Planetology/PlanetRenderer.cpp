#include "Planetology/PlanetRenderer.hpp"

#include "Flux/Core/Log.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Flux::Planetology {
    namespace {
        // Nœuds gardés par planète au plus, au détail Bas : au-delà, les moins récemment utilisés sont oubliés
        // (environ 70 Ko de sommets par tuile, soit environ 70 Mo de mémoire vidéo). Autant de fois plus que de
        // tuiles en plus aux détails plus fins (carré du facteur de coupe).
        // Les tuiles gardées pour l'ombre du relief (tout autour de la caméra) comptent aussi : à 1024 (4096 en Ultra),
        // leurs nœuds étaient oubliés à chaque image et leurs tuiles recalculées sans fin. Un nœud tient quelques
        // dizaines d'octets.
        constexpr std::size_t MaxNodes = 4096;
        // Les tuiles sont demandées en avance pour là où la caméra sera dans ce temps-là (s) : à pied, quelques mètres,
        // rien ne change ; en vaisseau, des kilomètres, les tuiles sont prêtes quand il arrive. Elles ne sont dessinées
        // qu'à leur distance : le détail à l'écran ne dépend pas de la vitesse (sinon il retombe à l'arrêt).
        constexpr double LookAhead = 2.0;
        // Nœuds en plus de MaxNodes pour ce qui est gardé tout autour de la caméra, en vue ou non : plaines d'arbres
        // jusqu'à leur portée (plus de 1 000 en Ultra) et leurs parentes, sol fin derrière la caméra (GroundAroundRange).
        constexpr std::size_t MaxAroundNodes = 4096;
        // Sol calculé à la finesse de l'écran à moins de cette distance (m) de la caméra, même hors du champ, sans être
        // dessiné (PrefetchAround).
        constexpr double GroundAroundRange = 500.0;
        // Au-delà (m/s), la caméra a sauté (téléportation, autre scène) : pas de vitesse.
        constexpr double MaxCameraSpeed = 100000.0;
        // Découpe selon le relief : une tuile se coupe à GetSplitDistance x (son écart à la parente / ReliefError x son
        // bord), borné à [MinReliefFactor, MaxReliefFactor]. Écart moyen mesuré sur une planète comme Sol (600 km,
        // 3 500 m de relief, montagnes de 60 km) : de 0,1 % du bord sur les plaines à 4 % sur les crêtes ; à 0,69 %, la
        // moyenne du carré du facteur (le nombre de tuiles) reste celle de la découpe par la distance seule. Les
        // montagnes prennent jusqu'à 4 fois plus de tuiles, les plaines un tiers.
        constexpr double ReliefError = 0.0069;
        constexpr double MinReliefFactor = 0.6;
        constexpr double MaxReliefFactor = 2.0;
        // Une enfant se coupe au plus à MorphStart x 2 fois la distance de coupe de sa parente (MorphStart = 0,7) :
        // elle n'a pas commencé à glisser vers la parente quand ses propres enfants la remplacent (pas de saut).
        constexpr double MaxChildFactor = 2.0 * MorphStart;

        // Distance de `point` au trajet de la caméra, de `from` à `to`.
        double DistanceToPath(const Math::Vector3d& from, const Math::Vector3d& to, const Math::Vector3d& point) {
            const Math::Vector3d path = to - from;
            const double length2 = Math::Dot(path, path);
            const double t = length2 > 0.0 ? std::clamp(Math::Dot(point - from, path) / length2, 0.0, 1.0) : 0.0;
            return Math::Length(from + path * t - point);
        }
    }

    bool PlanetRenderer::IsBehindHorizon(const Math::Vector3d& camera, const Math::Vector3d& center, double radius,
                                         double occluder, double top) {
        const double distance = Math::Length(camera);
        const double centerLength = Math::Length(center);
        if (distance <= occluder || centerLength <= 0.0) {
            return false;
        }
        // La caméra voit la sphère `occluder` jusqu'à l'angle acos(occluder / d) depuis le point sous elle ; un point
        // au rayon `top` dépasse de acos(occluder / top) au-delà.
        const double horizon = std::acos(occluder / distance) + (top > occluder ? std::acos(occluder / top) : 0.0);
        const double cosine = Math::Dot(camera, center) / (distance * centerLength);
        const double angle = std::acos(std::clamp(cosine, -1.0, 1.0));
        const double angularRadius = std::asin(std::min(radius / centerLength, 1.0));
        return angle - angularRadius > horizon;
    }

    std::expected<std::unique_ptr<PlanetRenderer>, std::string> PlanetRenderer::Create(RHI::Device& device) {
        auto compute = PlanetTileCompute::Create(device);
        if (!compute) {
            return std::unexpected(compute.error());
        }
        return std::unique_ptr<PlanetRenderer>(new PlanetRenderer(device, std::move(*compute)));
    }

    void PlanetRenderer::BeginFrame(std::uint32_t frameIndex, std::chrono::steady_clock::time_point now) {
        ++m_frame;
        m_now = now;
        // Mesures des tuiles calculées avec cette image (le GPU l'a finie) : leurs hauteurs extrêmes donnent leur
        // sphère englobante (jupes comprises), à la place des estimations prudentes.
        const auto stats = m_compute->GetStats(frameIndex);
        const std::vector<Computed>& computed = m_computed[frameIndex];
        for (std::size_t i = 0; i < std::min(stats.size(), computed.size()); ++i) {
            if (PlanetState* state = FindOwner(computed[i].owner)) {
                if (const auto node = state->nodes.find(computed[i].key); node != state->nodes.end() && node->second.tile != NoTile) {
                    const TileKey key = TileKey::Unpack(computed[i].key);
                    node->second.lowest = stats[i].lowest;
                    node->second.highest = stats[i].highest;
                    node->second.lake = stats[i].lake;
                    node->second.error = stats[i].error;
                    // Un mètre de marge : les mesures sont en float, la sphère passe par quelques points seulement.
                    node->second.bounds = GetTileBounds(*state->terrain, key, node->second.lowest - 1.0, node->second.highest + 1.0);
                    node->second.tight = true;
                    node->second.measured = true;
                }
            }
        }
        m_computed[frameIndex].clear();
        if (!m_indices) {
            // Pleine finesse, puis un sommet sur 2, 4, 8 et 16 (cartes d'ombre du relief : GetFirstIndex).
            std::vector<std::uint32_t> indices;
            for (const std::uint32_t step : TileIndexSteps) {
                const std::vector<std::uint32_t> part = BuildTileIndices(step);
                indices.insert(indices.end(), part.begin(), part.end());
            }
            // Avec le ray tracing, lus aussi par la construction des structures du sol proche (RayGround).
            const RHI::BufferUsage usage = m_device.HasRayTracing() ? RHI::BufferUsage::Index | RHI::BufferUsage::AccelerationInput
                                                                    : RHI::BufferUsage::Index;
            auto buffer = m_device.CreateBuffer({indices.size() * sizeof(std::uint32_t), usage}, indices.data());
            if (!buffer) {
                Log::Error("Planète : {}", buffer.error());
                return;
            }
            m_indices = std::move(*buffer);
        }
    }

    PlanetRenderer::Node& PlanetRenderer::GetNode(PlanetState& state, TileKey key, const Node* parent) {
        auto [it, created] = state.nodes.try_emplace(key.Pack());
        Node& node = it->second;
        if (parent) {
            node.parentFactor = static_cast<float>(ReliefFactor(key.level - 1u, *parent));
            if (!node.measured) {
                node.lake = parent->lake; // écartée, elle ne serait jamais mesurée (IsWaterInView)
            }
        }
        if (!created && (node.tight || !parent || !parent->measured)) {
            return node;
        }
        if (parent && parent->measured) {
            // Entre les hauteurs de la parente, plus ce que les octaves de l'enfant peuvent ajouter, plus une marge
            // pour le relief qui passe entre les sommets mesurés de la parente.
            const Terrain& terrain = *state.terrain;
            const double margin = terrain.GetOmittedRelief(terrain.GetOctaves(key.level - 1u)) + 0.1 * (parent->highest - parent->lowest) + 1.0;
            node.bounds = GetTileBounds(terrain, key, parent->lowest - margin, parent->highest + margin);
            node.tight = true;
        } else {
            node.bounds = GetTileBounds(*state.terrain, key);
        }
        return node;
    }

    bool PlanetRenderer::IsTileReady(Entity entity, TileKey key) const {
        const auto state = m_planets.find(entity);
        if (state == m_planets.end()) {
            return false;
        }
        const auto node = state->second.nodes.find(key.Pack());
        return node != state->second.nodes.end() && node->second.tile != NoTile;
    }

    void PlanetRenderer::Collect(Entity entity, const PlanetComponent& planet, const CraterComponent* craters, const ErosionComponent* erosion,
                                 const Math::Vector3d& position,
                                 const Math::Quaternionf& rotation, const ViewTest& inView, std::vector<Tile>& tiles,
                                 std::vector<Plain>* plains, std::uint32_t plainLevel, double plainRange,
                                 const ViewTest* castsShadow, const ShadowSpacing* shadowSpacing, double waveMargin) {
        if (!m_indices) {
            return;
        }
        PlanetState& state = m_planets[entity];
        const ReliefShape shape = GetReliefShape(planet, craters, erosion);
        const bool changed = !state.terrain || planet.radius != state.radius || planet.relief != state.relief
                          || planet.seed != state.seed || shape != state.shape;
        if (changed || state.pending) {
            // Autre forme : toutes les tuiles sont à refaire. Sa carte d'érosion pas encore prête (calcul sur un fil à
            // part) : la planète est affichée sans ses vallées en attendant, puis refaite avec.
            bool pending = false;
            std::shared_ptr<const Terrain> terrain = MakeTerrain(planet, craters, erosion, false, &pending);
            if (changed || !pending) {
                for (auto& [key, node] : state.nodes) {
                    Retire(node);
                }
                state.nodes.clear();
                state.terrain = std::move(terrain);
                state.owner = m_nextOwner++; // les tuiles de l'ancienne forme encore en cours seront ignorées
                state.radius = planet.radius;
                state.relief = planet.relief;
                state.seed = planet.seed;
                state.shape = shape;
                state.pending = pending;
            }
        }
        state.lastUsed = m_frame;
        state.requests.clear();

        const Terrain& terrain = *state.terrain;
        const Math::Vector3d camera = rotation.Conjugate().Rotate(-position);
        const double maxRadius = terrain.GetRadius() + terrain.GetRelief() + terrain.GetCraterRise() + terrain.GetErosionRise();
        // Rien n'est plus bas que le sol le plus bas possible ; avec un océan, caméra au-dessus de lui, rien n'est plus
        // bas que sa surface non plus : ce qui passe sous son horizon (eau, fond, îles basses) est caché. Le fond vu
        // au travers de l'eau ne l'est qu'en rasant la surface, où elle reflète tout (fresnel de fragmentOcean).
        double minRadius = std::max(terrain.GetRadius() - terrain.GetRelief() - terrain.GetCraterDepth() - terrain.GetErosionDepth(), 1.0);
        // Pas à la hauteur des vagues : sous une crête, la caméra voit le fond, et cet horizon serait à quelques pas.
        if (const double sea = GetSeaRadius(planet); planet.ocean && sea > minRadius && Math::Length(camera) > sea + waveMargin) {
            minRadius = sea;
        }
        // Vitesse de la caméra, lissée sur un quart de seconde (une image lente ne la fait pas sauter).
        const double elapsed = std::chrono::duration<double>(m_now - state.time).count();
        if (state.time != std::chrono::steady_clock::time_point{} && elapsed > 0.0 && elapsed < 0.5) {
            const Math::Vector3d velocity = (camera - state.camera) / elapsed;
            state.velocity = Math::Length(velocity) > MaxCameraSpeed
                               ? Math::Vector3d{}
                               : state.velocity + (velocity - state.velocity) * std::min(elapsed / 0.25, 1.0);
        } else {
            state.velocity = {};
        }
        state.camera = camera;
        state.time = m_now;
        Visit visit{state, camera, position, rotation, camera + state.velocity * LookAhead, minRadius, maxRadius, inView, tiles,
                    plains, plainLevel, plainRange, castsShadow, shadowSpacing, planet.ocean ? GetSeaRadius(planet) : 0.0, waveMargin};
        // Les racines d'abord : la planète apparaît d'un coup, quand ses six racines sont calculées (la même image).
        bool rootsReady = true;
        for (std::uint8_t face = 0; face < 6; ++face) {
            Node& node = GetNode(state, {face, 0, 0, 0});
            node.lastUsed = m_frame;
            if (node.tile == NoTile) {
                rootsReady = false;
                state.requests.push_back({{face, 0, 0, 0}, 0.0});
            }
        }
        if (!rootsReady) {
            return;
        }
        for (std::uint8_t face = 0; face < 6; ++face) {
            const TileKey key{face, 0, 0, 0};
            VisitNode(visit, key, GetNode(state, key));
        }
        // Plus haut que la portée des arbres au-dessus du plus haut sommet : aucune plaine n'en aurait. Toutes celles à
        // portée, en vue ou non : un regard qui tourne ne voit plus les arbres pousser (VegetationRenderer).
        if (plains && Math::Length(camera) - maxRadius < plainRange) {
            for (std::uint8_t face = 0; face < 6; ++face) {
                const TileKey key{face, 0, 0, 0};
                AddPlainsAround(visit, key, GetNode(state, key), plainRange);
            }
        }
    }

    bool PlanetRenderer::IsCulled(const Visit& visit, const Node& node) const {
        // Derrière l'horizon, l'eau l'est aussi : IsWaterInView ne regarde que le champ.
        return IsCulled(visit, node.bounds) && (IsBehindHorizon(visit, node.bounds) || !IsWaterInView(visit, node));
    }

    bool PlanetRenderer::IsCulled(const Visit& visit, const TileBounds& bounds) const {
        // Derrière l'horizon du sol le plus bas, pour le plus haut point de cette tuile (et non de toute la planète) :
        // près du sol, une tuile basse au loin est cachée bien avant une montagne.
        if (IsBehindHorizon(visit, bounds)) {
            return true;
        }
        if (InView(visit, bounds)) {
            return false;
        }
        const Math::Vector3d relative = visit.position + visit.rotation.Rotate(bounds.center);
        return !visit.castsShadow || !(*visit.castsShadow)(Math::Vector3f(relative), static_cast<float>(bounds.radius));
    }

    bool PlanetRenderer::IsBehindHorizon(const Visit& visit, const TileBounds& bounds) const {
        const double top = std::min(Math::Length(bounds.center) + bounds.radius, visit.maxRadius);
        return IsBehindHorizon(visit.camera, bounds.center, bounds.radius, visit.minRadius, top);
    }

    bool PlanetRenderer::InView(const Visit& visit, const TileBounds& bounds) const {
        const Math::Vector3d relative = visit.position + visit.rotation.Rotate(bounds.center);
        return visit.inView(Math::Vector3f(relative), static_cast<float>(bounds.radius));
    }

    bool PlanetRenderer::IsWaterInView(const Visit& visit, const Node& node) const {
        // Un lac n'a que quelques dizaines de mètres de fond : la sphère du sol, agrandie d'autant, suffit.
        if (node.lake > 0.0f) {
            const Math::Vector3d relative = visit.position + visit.rotation.Rotate(node.bounds.center);
            if (visit.inView(Math::Vector3f(relative), static_cast<float>(node.bounds.radius) + node.lake)) {
                return true;
            }
        }
        if (node.lowest >= visit.seaRadius) {
            return false;
        }
        const double length = Math::Length(node.bounds.center);
        if (length <= node.bounds.radius) {
            return true;
        }
        // Mer : la part de la surface au-dessus de la tuile : sur les mêmes verticales, donc dans le même cône depuis le
        // centre de la planète. Grandir la sphère du sol de toute la profondeur garderait, sur une mer profonde, des
        // tuiles à des kilomètres autour de la caméra.
        const double spread = std::asin(node.bounds.radius / length);
        const double radius = 2.0 * visit.seaRadius * std::sin(0.5 * spread) + visit.waveMargin;
        const Math::Vector3d surface = node.bounds.center * (visit.seaRadius / length);
        return visit.inView(Math::Vector3f(visit.position + visit.rotation.Rotate(surface)), static_cast<float>(radius));
    }

    double PlanetRenderer::ReliefFactor(std::uint32_t level, const Node& node) {
        // Pas encore mesurée (ou racine, sans parente) : celui de la parente, le relief change peu d'une tuile à
        // l'enfant qui la couvre.
        double factor = node.parentFactor;
        if (node.measured && level > 0 && node.bounds.edge > 0.0) {
            factor = std::clamp(node.error / (ReliefError * node.bounds.edge), MinReliefFactor, MaxReliefFactor);
        }
        return std::min(factor, MaxChildFactor * node.parentFactor);
    }

    double PlanetRenderer::GetNodeSplit(const Terrain& terrain, TileKey key, const Node& node) const {
        return GetSplitDistance(terrain, key.level, m_splitFactor) * ReliefFactor(key.level, node);
    }

    void PlanetRenderer::VisitNode(Visit& visit, TileKey key, Node& node) {
        node.lastUsed = m_frame;
        if (IsCulled(visit, node)) {
            return;
        }
        const double distance = Math::Length(visit.camera - node.bounds.center) - node.bounds.radius;
        const Terrain& terrain = *visit.state.terrain;
        const bool inView = !visit.castsShadow || InView(visit, node.bounds);
        if (visit.plains && inView && key.level == visit.plainLevel && distance < visit.plainRange) {
            visit.plains->push_back({key, visit.position + visit.rotation.Rotate(node.bounds.origin), std::max(distance, 0.0)});
        }
        // Hors du champ, seulement pour son ombre : pas plus fin que ce que la carte d'ombre distingue (sans quoi tout
        // le sol autour de la caméra, derrière elle comprise, était calculé à la finesse de l'écran).
        const bool seen = inView || IsWaterInView(visit, node);
        const bool fineEnough = !seen && visit.shadowSpacing
                             && node.bounds.edge / static_cast<double>(TileQuads) <= (*visit.shadowSpacing)(std::max(distance, 0.0));
        if (key.level < terrain.GetMaxLevel() && distance < GetNodeSplit(terrain, key, node) && !fineEnough) {
            // Les enfants visibles et prêts sont dessinés ; à la place de ceux qui ne le sont pas encore (demandés), le
            // quart de cette tuile qu'ils couvrent. Toute la tuile à leur place : quand la caméra tournait, un enfant
            // qui entrait dans le champ remettait pour une image tout le sol grossier, jusque sous la caméra.
            std::array<Node*, 4> children{};
            std::array<bool, 4> culled{};
            std::uint32_t ready = 0;
            std::uint32_t visible = 0;
            for (std::uint32_t c = 0; c < 4; ++c) {
                const TileKey childKey = key.Child(c);
                children[c] = &GetNode(visit.state, childKey, &node);
                children[c]->lastUsed = m_frame;
                culled[c] = IsCulled(visit, *children[c]);
                if (culled[c]) {
                    PrefetchAround(visit, childKey, *children[c]);
                    continue;
                }
                ++visible;
                if (children[c]->tile != NoTile) {
                    ++ready;
                } else {
                    const double childDistance = Math::Length(visit.camera - children[c]->bounds.center) - children[c]->bounds.radius;
                    visit.state.requests.push_back({childKey, std::max(childDistance, 0.0)});
                }
            }
            if (ready > 0) {
                for (std::uint32_t c = 0; c < 4; ++c) {
                    if (culled[c]) {
                        continue;
                    }
                    if (children[c]->tile != NoTile) {
                        VisitNode(visit, key.Child(c), *children[c]);
                    } else if (node.tile != NoTile) {
                        AddTile(visit, key, node, children[c]->bounds, c);
                    }
                }
                return;
            }
            if (visible == 0) {
                return;
            }
        } else if (seen) {
            Prefetch(visit, key, node, false);
        } else {
            Prefetch(visit, key, node, true);
        }
        if (node.tile != NoTile) {
            AddTile(visit, key, node, node.bounds, 4);
        }
    }

    // Tuile dessinée entière : ses descendants que demande le trajet de la caméra (LookAhead) sont calculés en avance,
    // sans être dessinés. Avec `around`, tuile hors du champ : ses descendants à moins de GroundAroundRange de la
    // caméra, dans toutes les directions (PrefetchAround).
    void PlanetRenderer::Prefetch(Visit& visit, TileKey key, Node& node, bool around) {
        const Terrain& terrain = *visit.state.terrain;
        const double distance = DistanceToPath(visit.camera, visit.ahead, node.bounds.center) - node.bounds.radius;
        if (key.level >= terrain.GetMaxLevel() || distance >= GetNodeSplit(terrain, key, node)
            || (around && distance >= GroundAroundRange)) {
            return;
        }
        for (std::uint32_t c = 0; c < 4; ++c) {
            const TileKey childKey = key.Child(c);
            Node& child = GetNode(visit.state, childKey, &node);
            child.lastUsed = m_frame;
            if (around) {
                PrefetchAround(visit, childKey, child);
                continue;
            }
            if (IsCulled(visit, child) || (visit.castsShadow && !InView(visit, child.bounds) && !IsWaterInView(visit, child))) {
                continue;
            }
            if (child.tile == NoTile) {
                const double childDistance = DistanceToPath(visit.camera, visit.ahead, child.bounds.center) - child.bounds.radius;
                visit.state.requests.push_back({childKey, std::max(childDistance, 0.0), true});
            } else {
                Prefetch(visit, childKey, child, false);
            }
        }
    }

    // Tuile hors du champ (ou seulement pour son ombre) à moins de GroundAroundRange de la caméra : calculée, puis ses
    // descendantes jusqu'à la finesse qu'elle aurait en vue, sans être dessinées. En tournant, le sol et l'herbe proches
    // sont déjà fins (sinon, à la finesse de la carte d'ombre, ils s'affinaient sous les yeux). Ces tuiles passent après
    // celles du champ à moins de GroundAroundRange.
    void PlanetRenderer::PrefetchAround(Visit& visit, TileKey key, Node& node) {
        node.lastUsed = m_frame;
        const double distance = DistanceToPath(visit.camera, visit.ahead, node.bounds.center) - node.bounds.radius;
        if (distance >= GroundAroundRange || IsBehindHorizon(visit, node.bounds)) {
            return;
        }
        if (node.tile == NoTile) {
            visit.state.requests.push_back({key, std::max(distance, 0.0) + GroundAroundRange, true});
        } else {
            Prefetch(visit, key, node, true);
        }
    }

    // La tuile `key` à dessiner, entière (quarter 4) ou le quart de l'enfant `quarter` (sa sphère : `bounds`), et les
    // plaines qu'elle couvre plus finement qu'elle.
    void PlanetRenderer::AddTile(Visit& visit, TileKey key, const Node& node, const TileBounds& bounds, std::uint32_t quarter) {
        const Terrain& terrain = *visit.state.terrain;
        const bool whole = quarter >= 4;
        const TileKey covered = whole ? key : key.Child(quarter);
        const double distance = Math::Length(visit.camera - bounds.center) - bounds.radius;
        const bool shadowOnly = visit.castsShadow && !InView(visit, bounds);
        // Au plus 3 niveaux plus grossière (64 plaines) : plus haut, c'est une tuile dont les enfants ne sont pas
        // encore prêts, pas le sol au loin.
        if (visit.plains && !shadowOnly && key.level < visit.plainLevel && key.level + 3u >= visit.plainLevel && distance < visit.plainRange) {
            if (whole) {
                AddPlains(visit, key);
            } else if (covered.level == visit.plainLevel) {
                visit.plains->push_back({covered, visit.position + visit.rotation.Rotate(bounds.origin), std::max(distance, 0.0)});
            } else {
                AddPlains(visit, covered);
            }
        }
        // Glisse vers la forme parente jusqu'à la distance où la parente reprend la place (la sienne, selon son relief) :
        // là, son bord est celui de la parente. Deux voisines de parentes différentes glissent à des distances un peu
        // différentes, et une voisine peut avoir deux niveaux de moins : les jupes couvrent ces fentes.
        float morphStart = 1.0e30f;
        float morphScale = 0.0f;
        if (key.level > 0) {
            const double end = GetSplitDistance(terrain, key.level - 1u, m_splitFactor) * node.parentFactor;
            morphStart = static_cast<float>(MorphStart * end);
            morphScale = static_cast<float>(1.0 / ((1.0 - MorphStart) * end));
        }
        visit.tiles.push_back({node.tile, visit.position + visit.rotation.Rotate(node.bounds.origin), node.bounds.origin,
                               visit.position + visit.rotation.Rotate(bounds.center), static_cast<float>(bounds.radius),
                               static_cast<float>(node.bounds.edge), morphStart, morphScale, node.lowest, node.lake, whole ? 0u : quarter * TileQuarterIndices,
                               whole ? 4u * TileQuarterIndices : TileQuarterIndices, covered, shadowOnly,
                               static_cast<float>(node.bounds.skirt)});
    }

    // Plaines sous une tuile dessinée plus grossière qu'elles (loin, ou vue de haut) : les arbres ne s'arrêtent pas
    // là où le sol devient moins fin. Leurs bornes sont celles de tout le relief (pas de nœud, donc pas de mesure) :
    // un peu plus de plaines retenues que nécessaire, que le tri des arbres écarte.
    void PlanetRenderer::AddPlains(Visit& visit, TileKey key) {
        const Terrain& terrain = *visit.state.terrain;
        for (std::uint32_t c = 0; c < 4; ++c) {
            const TileKey child = key.Child(c);
            const TileBounds bounds = GetTileBounds(terrain, child);
            if (IsCulled(visit, bounds) || (visit.castsShadow && !InView(visit, bounds))) {
                continue;
            }
            const double distance = Math::Length(visit.camera - bounds.center) - bounds.radius;
            if (distance >= visit.plainRange) {
                continue;
            }
            if (child.level == visit.plainLevel) {
                visit.plains->push_back({child, visit.position + visit.rotation.Rotate(bounds.origin), std::max(distance, 0.0)});
            } else {
                AddPlains(visit, child);
            }
        }
    }

    // Plaines à moins de `around` mètres du trajet de la caméra (de là où elle est à là où elle sera dans LookAhead
    // secondes), derrière elle comprises. Écart mesuré sur la sphère du rayon de la planète : une tuile jamais calculée
    // a des bornes de tout le relief, des kilomètres de haut, qui retiendraient bien trop de plaines. Le bord entier
    // de la tuile en marge couvre sa diagonale, même déformée par la projection du cube.
    void PlanetRenderer::AddPlainsAround(Visit& visit, TileKey key, Node& node, double around) {
        node.lastUsed = m_frame;
        const double radius = visit.state.terrain->GetRadius();
        const auto onSphere = [radius](const Math::Vector3d& p) { return Math::Normalize(p) * radius; };
        if (DistanceToPath(onSphere(visit.camera), onSphere(visit.ahead), onSphere(node.bounds.center)) - node.bounds.edge >= around) {
            return;
        }
        if (key.level >= visit.plainLevel) {
            const double distance = Math::Length(visit.camera - node.bounds.center) - node.bounds.radius;
            visit.plains->push_back({key, visit.position + visit.rotation.Rotate(node.bounds.origin), std::max(distance, 0.0), true});
            return;
        }
        for (std::uint32_t c = 0; c < 4; ++c) {
            const TileKey child = key.Child(c);
            AddPlainsAround(visit, child, GetNode(visit.state, child, &node), around);
        }
    }

    PlanetRenderer::PlanetState* PlanetRenderer::FindOwner(std::uint64_t owner) {
        for (auto& [entity, state] : m_planets) {
            if (state.owner == owner) {
                return &state;
            }
        }
        return nullptr;
    }

    // Tuile confiée au GPU, calculée au début de l'image suivante (PlanetRenderer::Compute) : sa case est prête pour
    // tout dessin qui suit. false si l'image est pleine.
    bool PlanetRenderer::Schedule(PlanetState& state, TileKey key, Node& node, std::uint32_t frameIndex) {
        // Image pleine : rien à prendre. Sans ce test, la 65e tuile demandée prenait une case avant d'être refusée ;
        // MakeRoom n'en libère que pour MaxTilesPerFrame, si bien que, les cases toutes prises (après quelques sauts de
        // la caméra), elle en réclamait une de trop : « trop de tuiles de planète ».
        if (m_compute->IsFrameFull(frameIndex)) {
            return false;
        }
        // Une case libérée que le GPU ne lit plus, sinon une nouvelle.
        std::uint32_t tile = NoTile;
        const auto free = std::ranges::find_if(m_freeTiles, [this](const FreeTile& f) { return f.frame + RHI::FramesInFlight < m_frame; });
        if (free != m_freeTiles.end()) {
            tile = free->tile;
            m_freeTiles.erase(free);
        } else {
            auto created = m_compute->CreateTile();
            if (!created) {
                // Cases rendues mais encore lues par le GPU (forme de la planète changée, carte d'érosion arrivée,
                // planète retirée, toutes les cases prises) : libres dans quelques images, les tuiles attendent jusque-là.
                // Ce n'était pas un manque, mais le message s'affichait : seul un vrai manque est signalé.
                if (!m_freeTiles.empty()) {
                    return false;
                }
                m_poolExhausted = true;
                if (!std::exchange(m_poolFullLogged, true))
                    Log::Error("Planète : {}", created.error());
                return false;
            }
            tile = *created;
        }
        if (!m_compute->Add(frameIndex, *state.terrain, key, tile)) {
            m_freeTiles.push_back({tile, 0});
            return false;
        }
        m_computed[frameIndex].push_back({state.owner, key.Pack()});
        node.tile = tile;
        // Point le plus bas prudent jusqu'au retour des mesures du GPU.
        node.lowest = state.terrain->GetRadius() - 1.5 * state.terrain->GetRelief() - state.terrain->GetCraterDepth()
                    - state.terrain->GetErosionDepth() - node.bounds.edge;
        node.measured = false;
        node.lastUsed = m_frame;
        return true;
    }

    void PlanetRenderer::MakeRoom(std::size_t requested) {
        // Les nœuds sont oubliés au-delà d'un nombre qui grandit avec le détail du sol : en Ultra, il dépasse le nombre
        // de cases, qui se remplissent sans que rien ne soit libéré, et les tuiles demandées n'arrivent jamais. Les
        // cases manquantes sont donc reprises aux tuiles vues il y a le plus longtemps (ni racines, ni lues par le GPU).
        const std::size_t wanted = std::min<std::size_t>(requested, PlanetTileCompute::MaxTilesPerFrame);
        const std::size_t capacity = static_cast<std::size_t>(PlanetTileCompute::MaxPages) * PlanetTileCompute::TilesPerPage;
        const std::size_t ready = static_cast<std::size_t>(std::ranges::count_if(
            m_freeTiles, [this](const FreeTile& f) { return f.frame + RHI::FramesInFlight < m_frame; }));
        const std::size_t available = ready + (capacity - std::min<std::size_t>(m_compute->GetTileCount(), capacity));
        if (available >= wanted) {
            return;
        }
        m_oldTiles.clear();
        for (auto& [entity, state] : m_planets) {
            for (auto& [key, node] : state.nodes) {
                if (node.tile != NoTile && node.lastUsed + RHI::FramesInFlight < m_frame && (key >> 59) != 0) {
                    m_oldTiles.push_back({node.lastUsed, &node});
                }
            }
        }
        const std::size_t count = std::min(wanted - available, m_oldTiles.size());
        std::ranges::nth_element(m_oldTiles, m_oldTiles.begin() + static_cast<std::ptrdiff_t>(count),
                                 [](const OldTile& a, const OldTile& b) { return a.lastUsed < b.lastUsed; });
        for (std::size_t i = 0; i < count; ++i) {
            Retire(*m_oldTiles[i].node);
        }
    }

    void PlanetRenderer::Retire(Node& node) {
        if (node.tile != NoTile) {
            m_freeTiles.push_back({node.tile, node.lastUsed});
            node.tile = NoTile;
        }
    }

    void PlanetRenderer::EndFrame(std::uint32_t frameIndex, JobSystem* jobs) {
        // Tuiles demandées : les plus grossières d'abord (elles débloquent les suivantes), puis les plus proches, autant
        // que le GPU en calcule par image.
        struct Pending
        {
            PlanetState* state;
            Request request;
        };
        std::vector<Pending> pending;
        for (auto& [entity, state] : m_planets) {
            for (const Request& request : state.requests) {
                pending.push_back({&state, request});
            }
        }
        // Celles demandées en avance ne retiennent pas l'écran de chargement. Elles ne passent pas après celles à
        // dessiner : en vol rapide au ras du sol, les tuiles fines à dessiner prennent presque tout le budget de
        // l'image, et les grossières du trajet n'arriveraient jamais ; une tuile fine qui manque laisse voir le quart
        // de sa parente, sans trou.
        m_pendingTiles = static_cast<std::uint32_t>(std::ranges::count_if(pending, [](const Pending& p) { return !p.request.ahead; }));
        std::ranges::sort(pending, [](const Pending& a, const Pending& b) {
            return a.request.key.level != b.request.key.level ? a.request.key.level < b.request.key.level
                                                              : a.request.distance < b.request.distance;
        });
        MakeRoom(pending.size());
        m_scheduledTiles = 0;
        for (const Pending& item : pending) {
            Node& node = GetNode(*item.state, item.request.key);
            if (node.tile == NoTile) {
                if (!Schedule(*item.state, item.request.key, node, frameIndex)) {
                    break;
                }
                ++m_scheduledTiles;
            }
        }
        // Avant d'oublier les planètes disparues : leurs tuiles déjà choisies lisent encore leur forme.
        const auto writeStart = std::chrono::steady_clock::now();
        m_compute->WriteInputs(frameIndex, jobs);
        m_writeMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - writeStart).count();

        // Planètes disparues de la scène (ou plus dessinées) : leurs tuiles sont libérées.
        for (auto it = m_planets.begin(); it != m_planets.end();) {
            if (it->second.lastUsed != m_frame) {
                for (auto& [key, node] : it->second.nodes) {
                    Retire(node);
                }
                it = m_planets.erase(it);
            } else {
                ++it;
            }
        }
        // Trop de nœuds : les moins récemment visités (jamais ceux de cette image, ni les racines) sont oubliés.
        const double normalFactor = GetSplitFactor(GroundDetail::Low);
        const auto maxNodes = static_cast<std::size_t>(static_cast<double>(MaxNodes) * (m_splitFactor * m_splitFactor) / (normalFactor * normalFactor)) + MaxAroundNodes;
        for (auto& [entity, state] : m_planets) {
            if (state.nodes.size() <= maxNodes) {
                continue;
            }
            std::vector<std::pair<std::uint64_t, std::uint64_t>> old; // dernière visite, clé
            for (const auto& [key, node] : state.nodes) {
                if (node.lastUsed != m_frame && (key >> 59) != 0) {
                    old.emplace_back(node.lastUsed, key);
                }
            }
            const std::size_t excess = std::min(state.nodes.size() - maxNodes, old.size());
            std::ranges::nth_element(old, old.begin() + static_cast<std::ptrdiff_t>(excess));
            for (std::size_t i = 0; i < excess; ++i) {
                auto node = state.nodes.find(old[i].second);
                Retire(node->second);
                state.nodes.erase(node);
            }
        }
    }
}
