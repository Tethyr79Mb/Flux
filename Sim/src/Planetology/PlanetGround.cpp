#include "Planetology/PlanetGround.hpp"

#include "Flux/Scene/Scene.hpp"

#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <numbers>
#include <stop_token>
#include <thread>
#include <unordered_set>

namespace Flux::Planetology {
    namespace {
        // Tuile plus demandée depuis tant de mises à jour (deux secondes à 60 images/s) : retirée.
        constexpr std::uint64_t KeepUpdates = 120;
        // La gravité d'une planète s'arrête à tant de fois son rayon (de son centre). Entre GravityBlend et
        // GravityReach rayons, elle se fond dans celle du monde : pas de bascule d'un coup (un sol plat de la scène
        // posé à la limite garderait sinon un bas penché vers la planète).
        constexpr double GravityReach = 2.0;
        constexpr double GravityBlend = 1.5;
        // Plaines d'arbres gardées après leur dernière demande (les plus récentes) : un aller-retour ne les refait pas.
        // Quelques centaines de Ko chacune.
        constexpr std::size_t KeptPlains = 32;
        // Rayon au plus du disque de tuiles autour d'une sonde, en mètres.
        constexpr double MaxProbeDisc = 200.0;

        JPH::RVec3 ToJolt(const Math::Vector3d& v) {
            return {v.x, v.y, v.z};
        }

        // Maillage Jolt d'une tuile, sommets relatifs à `center` (repère de la planète). nullptr si Jolt le refuse.
        JPH::RefConst<JPH::Shape> BuildShape(const Terrain& terrain, TileKey key, Math::Vector3d& center) {
            thread_local std::vector<Math::Vector3f> positions;
            BuildTileSurface(terrain, key, center, positions);
            JPH::VertexList vertices;
            vertices.reserve(positions.size());
            for (const Math::Vector3f& p : positions) {
                vertices.push_back(JPH::Float3(p.x, p.y, p.z));
            }
            // Comme BuildTileIndices (sans les jupes) : sens trigonométrique vu de dehors, la face que Jolt fait toucher.
            JPH::IndexedTriangleList triangles;
            triangles.reserve(2 * TileQuads * TileQuads);
            for (std::uint32_t j = 0; j < TileQuads; ++j) {
                for (std::uint32_t i = 0; i < TileQuads; ++i) {
                    const std::uint32_t a = j * TileSide + i;
                    const std::uint32_t b = a + 1;
                    const std::uint32_t c = a + TileSide + 1;
                    const std::uint32_t d = a + TileSide;
                    triangles.push_back(JPH::IndexedTriangle(a, b, c));
                    triangles.push_back(JPH::IndexedTriangle(a, c, d));
                }
            }
            const JPH::ShapeSettings::ShapeResult result = JPH::MeshShapeSettings(std::move(vertices), std::move(triangles)).Create();
            return result.IsValid() ? result.Get() : nullptr;
        }

        // v (repère d'un arbre) dans celui de la planète : la rotation qui amène +y sur up, comme Align
        // (shaders/Vegetation.slang).
        Math::Vector3d AlignToUp(const Math::Vector3d& up, const Math::Vector3d& v) {
            // Align : le quaternion qui amène +y sur up ; xyz, w.
            double qx = up.z, qy = 0.0, qz = -up.x, qw = 1.0 + up.y;
            if (up.y < -0.9999) {
                qx = 1.0, qz = 0.0, qw = 0.0;
            }
            const double length = std::sqrt(qx * qx + qz * qz + qw * qw);
            qx /= length, qz /= length, qw /= length;
            // v' = v + 2w (q x v) + 2 q x (q x v).
            const Math::Vector3d q{qx, qy, qz};
            const Math::Vector3d t = Math::Cross(q, v) * 2.0;
            return Math::Normalize(v + t * qw + Math::Cross(q, t));
        }

        // Axe x du modèle d'un arbre dont le haut est up (repère de la planète), tourné de angle autour de lui, comme
        // computeCull (shaders/Vegetation.slang).
        Math::Vector3d LyingAxis(const Math::Vector3d& up, float angle) {
            return AlignToUp(up, {std::cos(static_cast<double>(angle)), 0.0, -std::sin(static_cast<double>(angle))});
        }

        // Troncs des arbres d'une plaine (SowPlain), relatifs à `center` (repère de la planète) : une capsule chacun,
        // du pied jusqu'à sa hauteur, penchée et élargie comme l'arbre dessiné (GetTreeShape). nullptr sans arbre.
        JPH::RefConst<JPH::Shape> BuildTrees(const Terrain& terrain, const SowSettings& sow, const VegetationSet& set, TileKey key,
                                             Math::Vector3d& center, int& count) {
            thread_local std::vector<SownTree> trees;
            SowPlain(terrain, sow, set, key, trees);
            center = DirectionInTile(key, 0.5 * TileQuads, 0.5 * TileQuads) * terrain.GetRadius();
            count = 0;
            JPH::StaticCompoundShapeSettings compound;
            for (const SownTree& tree : trees) {
                const VegetationSet::Species& species = set.species[tree.species];
                const TreeShape shape = GetTreeShape(species, tree.angle);
                const float radius = species.trunkRadius * tree.scale * shape.width;
                const float height = species.trunkHeight * tree.scale;
                if (radius < 0.01f || height < 2.0f * radius) {
                    continue;
                }
                const Math::Vector3d up = Math::Normalize(tree.position);
                if (species.lying) {
                    // Tronc couché : l'axe x du modèle tourné comme computeCull (shaders/Vegetation.slang) : haut sur le
                    // radial, puis angle autour de lui ; descendu sur la pente le long du haut, comme TreePosition
                    // (shaders/Mesh.slang) plaque le bas du modèle.
                    const Math::Vector3d ground = Math::Normalize(Math::Vector3d(tree.ground.x, tree.ground.y, tree.ground.z));
                    const Math::Vector3d along = LyingAxis(up, tree.angle);
                    const double rise = Math::Dot(up, ground);
                    const Math::Vector3d axis = Math::Normalize(along - up * (Math::Dot(along, ground) / std::max(rise, 0.25)));
                    const Math::Vector3d middle = tree.position + ground * static_cast<double>(radius) - center;
                    const JPH::Quat rotation = JPH::Quat::sFromTo(JPH::Vec3::sAxisY(), JPH::Vec3(static_cast<float>(axis.x),
                                                                                              static_cast<float>(axis.y),
                                                                                              static_cast<float>(axis.z)));
                    compound.AddShape(JPH::Vec3(static_cast<float>(middle.x), static_cast<float>(middle.y), static_cast<float>(middle.z)),
                                      rotation, new JPH::CapsuleShape(0.5f * height - radius, radius));
                    ++count;
                    continue;
                }
                const Math::Vector3d trunk = AlignToUp(up, {shape.trunk.x, shape.trunk.y, shape.trunk.z});
                const Math::Vector3d middle = tree.position + trunk * (0.5 * height) - center;
                // Rotation qui amène +y (l'axe des capsules de Jolt) sur le tronc, comme Align dans shaders/Vegetation.slang.
                const JPH::Quat rotation = trunk.y < -0.9999 ? JPH::Quat(1.0f, 0.0f, 0.0f, 0.0f)
                                                             : JPH::Quat(static_cast<float>(trunk.z), 0.0f, static_cast<float>(-trunk.x),
                                                                         static_cast<float>(1.0 + trunk.y)).Normalized();
                compound.AddShape(JPH::Vec3(static_cast<float>(middle.x), static_cast<float>(middle.y), static_cast<float>(middle.z)),
                                  rotation, new JPH::CapsuleShape(0.5f * height - radius, radius));
                ++count;
            }
            if (count == 0) {
                return nullptr;
            }
            const JPH::ShapeSettings::ShapeResult result = compound.Create();
            return result.IsValid() ? result.Get() : nullptr;
        }
    }

    // Fils qui font les tuiles : file remplacée à chaque mise à jour par les tuiles manquantes, les plus proches
    // d'abord ; une tuile en cours finit toujours. Plusieurs fils : le sol de collision suit un vol bas et rapide.
    struct PlanetGround::Worker {
        struct Job
        {
            std::shared_ptr<const Terrain> terrain;
            std::uint64_t owner = 0;
            TileKey key;
            std::shared_ptr<const VegetationSet> vegetation; // plaine d'arbres, sinon tuile de sol
            SowSettings sow;
        };
        struct Done
        {
            std::uint64_t owner = 0;
            TileKey key;
            bool plain = false;
            Math::Vector3d center;
            JPH::RefConst<JPH::Shape> shape;
            int trees = 0;
        };

        std::mutex mutex;
        std::condition_variable_any wake;
        std::deque<Job> jobs;
        std::vector<Done> done;
        // Tuiles en cours (une par fil) : pas remises dans la file, qu'un autre fil referait pour rien.
        std::vector<Job> running;
        std::vector<std::jthread> threads; // en dernier : arrêtés avant le reste

        explicit Worker(unsigned maxThreads) {
            // Un quart des cœurs, de 1 à maxThreads : le reste pour Jolt et le fil principal.
            const unsigned count = std::clamp(std::thread::hardware_concurrency() / 4, 1u, std::max(maxThreads, 1u));
            for (unsigned i = 0; i < count; ++i) {
                threads.emplace_back([this](std::stop_token stop) { Run(stop); });
            }
        }

        static bool Same(const Job& a, std::uint64_t owner, TileKey key, bool plain) {
            return a.owner == owner && a.key == key && (a.vegetation != nullptr) == plain;
        }

        void Run(std::stop_token stop) {
            while (true) {
                Job job;
                {
                    std::unique_lock lock(mutex);
                    if (!wake.wait(lock, stop, [&] { return !jobs.empty(); })) {
                        return;
                    }
                    job = std::move(jobs.front());
                    jobs.pop_front();
                    running.push_back(job);
                }
                Done result{job.owner, job.key, job.vegetation != nullptr, {}, nullptr, 0};
                result.shape = job.vegetation ? BuildTrees(*job.terrain, job.sow, *job.vegetation, job.key, result.center, result.trees)
                                              : BuildShape(*job.terrain, job.key, result.center);
                std::scoped_lock lock(mutex);
                std::erase_if(running, [&](const Job& other) { return Same(other, job.owner, job.key, result.plain); });
                done.push_back(std::move(result));
            }
        }

        void Replace(std::vector<Job>& next) {
            {
                std::scoped_lock lock(mutex);
                // Ni celles en cours, ni celles finies depuis Collect : elles arrivent à la prochaine mise à jour.
                std::erase_if(next, [&](const Job& job) {
                    const bool plain = job.vegetation != nullptr;
                    return std::ranges::any_of(running, [&](const Job& other) { return Same(other, job.owner, job.key, plain); })
                        || std::ranges::any_of(done, [&](const Done& other) {
                               return other.owner == job.owner && other.key == job.key && other.plain == plain;
                           });
                });
                jobs.assign(std::make_move_iterator(next.begin()), std::make_move_iterator(next.end()));
            }
            next.clear();
            wake.notify_all();
        }

        void Collect(std::vector<Done>& results) {
            std::scoped_lock lock(mutex);
            std::swap(results, done);
        }
    };

    PlanetGround::PlanetGround(JPH::ObjectLayer layer, unsigned maxThreads)
        : m_layer(layer), m_worker(std::make_unique<Worker>(maxThreads)) {}

    PlanetGround::~PlanetGround() = default;

    void PlanetGround::RemoveTiles(JPH::PhysicsSystem& system, PlanetState& state) {
        JPH::BodyInterface& bodies = system.GetBodyInterface();
        for (const auto& [packed, tile] : state.tiles) {
            if (!tile.body.IsInvalid()) {
                bodies.RemoveBody(tile.body);
                bodies.DestroyBody(tile.body);
            }
        }
        state.tiles.clear();
        RemovePlains(system, state);
        state.owner = m_nextOwner++; // les tuiles encore en cours seront ignorées
    }

    void PlanetGround::RemovePlains(JPH::PhysicsSystem& system, PlanetState& state) {
        JPH::BodyInterface& bodies = system.GetBodyInterface();
        for (const auto& [packed, plain] : state.plains) {
            if (!plain.body.IsInvalid()) {
                bodies.RemoveBody(plain.body);
                bodies.DestroyBody(plain.body);
            }
        }
        state.plains.clear();
        state.plainOwner = m_nextOwner++; // les plaines encore en cours seront ignorées
    }

    void PlanetGround::AddTile(JPH::PhysicsSystem& system, Entity entity, PlanetState& state, TileKey key,
                               const Math::Vector3d& center, const JPH::Shape* shape, int trees, bool plain) {
        auto& tiles = plain ? state.plains : state.tiles;
        const auto found = tiles.find(key.Pack());
        if (found == tiles.end() || found->second.built) {
            return; // plus demandée, ou déjà faite (tout de suite, pendant qu'elle était en cours)
        }
        found->second.built = true;
        found->second.trees = trees;
        if (!shape) {
            return; // plaine sans arbre
        }
        const Math::Quaternionf& r = state.rotation;
        JPH::BodyCreationSettings settings(shape, ToJolt(state.position + r.Rotate(center)), JPH::Quat(r.x, r.y, r.z, r.w).Normalized(),
                                           JPH::EMotionType::Static, m_layer);
        settings.mUserData = static_cast<JPH::uint64>(entt::to_integral(entity));
        settings.mFriction = plain ? 0.6f : 0.8f; // écorce ; terre, rochers
        found->second.body = system.GetBodyInterface().CreateAndAddBody(settings, JPH::EActivation::DontActivate);
    }

    void PlanetGround::UpdateVegetation(const Scene& scene, Entity entity, const PlanetComponent& planet, PlanetState& state,
                                        const std::filesystem::path& assetsDirectory, JPH::PhysicsSystem& system) {
        const VegetationComponent* component = scene.GetRegistry().try_get<VegetationComponent>(entity);
        const VegetationSet* set = component && !assetsDirectory.empty() ? &m_vegetation.Get(assetsDirectory, *component) : nullptr;
        const SowSettings sow = GetSowSettings(*state.terrain, planet);
        const bool none = !set || set->biomes.empty();
        if (none ? !state.vegetation : (state.vegetation && state.vegetation->revision == set->revision && state.sow == sow)) {
            return;
        }
        // Autres biomes, espèces ou réglages : les arbres sont à resemer (ceux en cours seront ignorés).
        RemovePlains(system, state);
        state.vegetation = none ? nullptr : std::make_shared<const VegetationSet>(*set);
        state.sow = sow;
        state.plainLevel = GetPlainLevel(*state.terrain);
        state.treeTop = 0.0;
        if (state.vegetation) {
            float scale = 0.0f;
            for (const BiomeGpu& biome : state.vegetation->biomes) {
                scale = std::max(scale, biome.humidity[3]);
            }
            for (const VegetationSet::Species& species : state.vegetation->species) {
                state.treeTop = std::max(state.treeTop, static_cast<double>(species.trunkHeight * species.maxScale * scale));
            }
        }
    }

    void PlanetGround::Request(const PlanetState& state, const Probe& probe, std::vector<TileKey>& keys, std::vector<TileKey>& plains,
                               bool& underMissing, TileKey& under) const {
        underMissing = false;
        const Terrain& terrain = *state.terrain;
        const Math::Vector3d local = state.rotation.Conjugate().Rotate(probe.position - state.position);
        const double distance = Math::Length(local);
        if (distance < 1.0e-3) {
            return;
        }
        const Math::Vector3d direction = local / distance;
        const std::uint32_t level = terrain.GetMaxLevel();
        const double radius = terrain.GetRadius();
        const double altitude = distance - (radius + terrain.GetHeight(direction, terrain.GetOctaves(level)));
        if (altitude > probe.reach + state.treeTop) {
            return; // trop haut : rien à toucher avant longtemps, ni le sol ni la cime d'un arbre
        }
        under = FindTile(direction, level);
        const auto found = state.tiles.find(under.Pack());
        // Tout près du sol et sans rien dessous : la tuile ne peut pas attendre le fil (il passerait au travers).
        underMissing = (found == state.tiles.end() || !found->second.built) && altitude < 3.0 + 0.25 * probe.speed;
        keys.push_back(under);

        // Les tuiles autour, dans le rayon `reach` : des points du plan tangent, plus serrés que les tuiles (dont le
        // bord fait de 0,8 à 1,2 fois sa valeur au centre d'une face), ramenés sur la sphère.
        const double edge = 0.5 * std::numbers::pi * radius / static_cast<double>(std::uint64_t{1} << level);
        const double spacing = 0.4 * edge;
        // Le disque est borné : sa hauteur suit la vitesse (une seconde de chute), pas sa largeur. À 15 km/s, un disque
        // de 15 km ferait des centaines de milliers de tuiles par image ; ce qui est devant un objet rapide vient de
        // sondes posées sur son chemin (PhysicsWorld::CollectProbes).
        const double reach = std::max(std::min(probe.reach, MaxProbeDisc), edge * 0.5) + spacing;
        const Math::Vector3d side = std::abs(direction.y) < 0.9 ? Math::Vector3d{0.0, 1.0, 0.0} : Math::Vector3d{1.0, 0.0, 0.0};
        const Math::Vector3d e1 = Math::Normalize(Math::Cross(direction, side));
        const Math::Vector3d e2 = Math::Cross(direction, e1);
        const int steps = static_cast<int>(std::ceil(reach / spacing));
        // Des plus proches aux plus lointaines : la file du fil les fait dans cet ordre.
        thread_local std::vector<std::pair<int, TileKey>> samples;
        samples.clear();
        for (int b = -steps; b <= steps; ++b) {
            for (int a = -steps; a <= steps; ++a) {
                const int square = a * a + b * b;
                if (square * spacing * spacing > reach * reach) {
                    continue;
                }
                const Math::Vector3d point = direction * radius + e1 * (a * spacing) + e2 * (b * spacing);
                samples.emplace_back(square, FindTile(Math::Normalize(point), level));
            }
        }
        std::ranges::sort(samples, {}, &std::pair<int, TileKey>::first);
        for (const auto& [square, key] : samples) {
            keys.push_back(key);
        }
        // Les plaines d'arbres qui contiennent ces tuiles (des plus proches aux plus lointaines aussi).
        if (state.vegetation) {
            const std::uint32_t shift = level - state.plainLevel;
            for (const TileKey& key : keys) {
                const TileKey plain{key.face, static_cast<std::uint8_t>(state.plainLevel), key.x >> shift, key.y >> shift};
                if (std::ranges::find(plains, plain) == plains.end()) {
                    plains.push_back(plain);
                }
            }
        }
    }

    void PlanetGround::Update(const Scene& scene, const Math::WorldPosition& anchor, std::span<const Probe> probes,
                              JPH::PhysicsSystem& system, const std::filesystem::path& assetsDirectory, bool wait) {
        ++m_update;
        for (auto& [entity, state] : m_planets) {
            state.seen = false;
        }
        for (const auto [entity, planet] : scene.GetRegistry().view<const PlanetComponent>().each()) {
            if (scene.GetShip(entity) != NullEntity) {
                continue; // une planète dans un vaisseau : un décor, pas un sol
            }
            PlanetState& state = m_planets[entity];
            const CraterComponent* craters = scene.GetRegistry().try_get<CraterComponent>(entity);
            const ErosionComponent* erosion = scene.GetRegistry().try_get<ErosionComponent>(entity);
            const ReliefShape shape = GetReliefShape(planet, craters, erosion);
            const bool changed = !state.terrain || planet.radius != state.radius || planet.relief != state.relief
                              || planet.seed != state.seed || shape != state.shape;
            if (changed || state.pending) {
                // Sa carte d'érosion pas encore prête (sans wait) : un sol sans vallées en attendant, refait avec.
                bool pending = false;
                std::shared_ptr<const Terrain> terrain = MakeTerrain(planet, craters, erosion, wait, &pending);
                if (changed || !pending) {
                    RemoveTiles(system, state);
                    state.terrain = std::move(terrain);
                    state.radius = planet.radius;
                    state.relief = planet.relief;
                    state.seed = planet.seed;
                    state.shape = shape;
                    state.pending = pending;
                }
            }
            const Math::Vector3d position = Math::Delta(anchor, scene.GetWorldPosition(entity));
            const Math::Quaternionf rotation = scene.GetWorldRotation(entity);
            if ((!state.tiles.empty() || !state.plains.empty()) && (Math::Length(position - state.position) > 1.0e-3 || !(rotation == state.rotation))) {
                RemoveTiles(system, state); // la planète a bougé : son sol est à refaire
            }
            state.position = position;
            state.rotation = rotation;
            state.gravity = planet.gravity;
            state.atmosphere = planet.atmosphere;
            state.atmosphereHeight = planet.atmosphereHeight;
            UpdateVegetation(scene, entity, planet, state, assetsDirectory, system);
            state.seen = true;
        }
        std::erase_if(m_planets, [&](auto& entry) {
            if (entry.second.seen) {
                return false;
            }
            RemoveTiles(system, entry.second);
            return true;
        });
        if (m_planets.empty()) {
            return;
        }

        // Tuiles et plaines finies sur les fils (une plaine sans arbre aussi : elle est faite).
        thread_local std::vector<Worker::Done> results;
        m_worker->Collect(results);
        for (const Worker::Done& done : results) {
            for (auto& [entity, state] : m_planets) {
                if (done.plain ? state.plainOwner == done.owner : state.owner == done.owner && done.shape) {
                    AddTile(system, entity, state, done.key, done.center, done.shape.GetPtr(), done.trees, done.plain);
                }
            }
        }
        results.clear();

        // Tuiles voulues autour de chaque sonde ; celle sous une sonde au ras du sol, tout de suite.
        // Les plaines d'arbres après toutes les tuiles de sol : le sol d'abord. Au chargement (wait), tout de suite.
        thread_local std::vector<TileKey> keys;
        thread_local std::vector<TileKey> plains;
        thread_local std::vector<Worker::Job> jobs;
        thread_local std::vector<Worker::Job> plainJobs;
        jobs.clear();
        plainJobs.clear();
        thread_local std::unordered_set<std::uint64_t> queued;
        thread_local std::unordered_set<std::uint64_t> queuedPlains;
        for (auto& [entity, state] : m_planets) {
            queued.clear();
            queuedPlains.clear();
            for (const Probe& probe : probes) {
                keys.clear();
                plains.clear();
                bool underMissing = false;
                TileKey under;
                Request(state, probe, keys, plains, underMissing, under);
                for (const TileKey& key : keys) {
                    Tile& tile = state.tiles[key.Pack()];
                    tile.lastUsed = m_update;
                    const bool now = wait || (underMissing && key == under);
                    if (!tile.built && now) {
                        Math::Vector3d center;
                        if (const JPH::RefConst<JPH::Shape> shape = BuildShape(*state.terrain, key, center)) {
                            AddTile(system, entity, state, key, center, shape.GetPtr(), 0, false);
                        }
                    }
                    if (!tile.built && queued.insert(key.Pack()).second) {
                        jobs.push_back({state.terrain, state.owner, key, nullptr, {}});
                    }
                }
                for (const TileKey& key : plains) {
                    Tile& plain = state.plains[key.Pack()];
                    plain.lastUsed = m_update;
                    if (!plain.built && wait) {
                        Math::Vector3d center;
                        int trees = 0;
                        const JPH::RefConst<JPH::Shape> shape = BuildTrees(*state.terrain, state.sow, *state.vegetation, key, center, trees);
                        AddTile(system, entity, state, key, center, shape.GetPtr(), trees, true);
                    }
                    if (!plain.built && queuedPlains.insert(key.Pack()).second) {
                        plainJobs.push_back({state.terrain, state.plainOwner, key, state.vegetation, state.sow});
                    }
                }
            }
        }
        jobs.insert(jobs.end(), std::make_move_iterator(plainJobs.begin()), std::make_move_iterator(plainJobs.end()));
        plainJobs.clear();
        m_worker->Replace(jobs);

        // Tuiles et plaines plus demandées depuis un moment.
        JPH::BodyInterface& bodies = system.GetBodyInterface();
        const auto unused = [&](const auto& entry) {
            const Tile& tile = entry.second;
            if (tile.lastUsed + KeepUpdates >= m_update) {
                return false;
            }
            if (!tile.body.IsInvalid()) {
                bodies.RemoveBody(tile.body);
                bodies.DestroyBody(tile.body);
            }
            return true;
        };
        thread_local std::vector<std::pair<std::uint64_t, std::uint64_t>> old; // dernière demande, plaine
        thread_local std::unordered_set<std::uint64_t> kept;
        for (auto& [entity, state] : m_planets) {
            std::erase_if(state.tiles, unused);
            // Les plaines faites restent tant qu'elles sont parmi les KeptPlains servies le plus récemment.
            old.clear();
            std::size_t recent = 0;
            for (const auto& [packed, plain] : state.plains) {
                if (plain.lastUsed + KeepUpdates >= m_update) {
                    ++recent;
                } else if (plain.built) {
                    old.emplace_back(plain.lastUsed, packed);
                }
            }
            std::ranges::sort(old, std::greater{});
            kept.clear();
            for (std::size_t i = 0; i < old.size() && recent + i < KeptPlains; ++i) {
                kept.insert(old[i].second);
            }
            std::erase_if(state.plains, [&](const auto& entry) { return !kept.contains(entry.first) && unused(entry); });
        }
    }

    void PlanetGround::Shift(JPH::PhysicsSystem& system, const Math::Vector3d& shift) {
        JPH::BodyInterface& bodies = system.GetBodyInterface();
        const JPH::RVec3 offset = ToJolt(shift);
        for (auto& [entity, state] : m_planets) {
            state.position += shift;
            for (const auto* tiles : {&state.tiles, &state.plains}) {
                for (const auto& [packed, tile] : *tiles) {
                    if (!tile.body.IsInvalid()) {
                        bodies.SetPosition(tile.body, bodies.GetPosition(tile.body) + offset, JPH::EActivation::DontActivate);
                    }
                }
            }
        }
    }

    void PlanetGround::Clear(JPH::PhysicsSystem& system) {
        for (auto& [entity, state] : m_planets) {
            RemoveTiles(system, state);
        }
        m_planets.clear();
    }

    Math::Vector3f PlanetGround::GetGravity(const Math::Vector3d& position, const Math::Vector3f& fallback) const {
        // La planète qui attire le plus ; sa part (1 jusqu'à GravityBlend rayons, 0 à GravityReach) remplace
        // d'autant la gravité du monde.
        double strongest = 0.0;
        double weight = 0.0;
        Math::Vector3d pull;
        for (const auto& [entity, state] : m_planets) {
            const Math::Vector3d offset = position - state.position;
            const double distance = Math::Length(offset);
            const double radius = state.radius;
            if (distance >= GravityReach * radius || distance < 1.0e-3) {
                continue;
            }
            const double t = std::clamp((GravityReach - distance / radius) / (GravityReach - GravityBlend), 0.0, 1.0);
            const double part = t * t * (3.0 - 2.0 * t);
            const double ratio = std::min(1.0, radius / distance);
            const double strength = state.gravity * ratio * ratio;
            if (part * strength > strongest || (strongest == 0.0 && part > weight)) {
                strongest = part * strength;
                weight = part;
                pull = offset * (-strength / distance);
            }
        }
        if (weight <= 0.0) {
            return fallback;
        }
        return Math::Vector3f(pull * weight) + fallback * static_cast<float>(1.0 - weight);
    }

    float PlanetGround::GetAir(const Math::Vector3d& position, float fallback) const {
        double weight = 0.0;
        double air = 0.0;
        for (const auto& [entity, state] : m_planets) {
            const double distance = Math::Length(position - state.position);
            const double radius = state.radius;
            if (distance >= GravityReach * radius) {
                continue;
            }
            const double t = std::clamp((GravityReach - distance / radius) / (GravityReach - GravityBlend), 0.0, 1.0);
            weight = std::max(weight, t * t * (3.0 - 2.0 * t));
            // Comme le ciel (Atmosphere.cpp) : densité divisée par e tous les huitièmes de sa hauteur, nulle au-dessus.
            const double height = std::max(static_cast<double>(state.atmosphereHeight), 100.0);
            const double above = std::max(distance - radius, 0.0);
            if (state.atmosphere > 0.0f && above < height) {
                air = std::max(air, state.atmosphere * std::exp(-8.0 * above / height));
            }
        }
        return static_cast<float>(air + fallback * (1.0 - weight));
    }

    int PlanetGround::GetTileCount() const {
        int count = 0;
        for (const auto& [entity, state] : m_planets) {
            count += static_cast<int>(std::ranges::count_if(state.tiles, [](const auto& entry) { return !entry.second.body.IsInvalid(); }));
        }
        return count;
    }

    int PlanetGround::GetTreeCount() const {
        int count = 0;
        for (const auto& [entity, state] : m_planets) {
            for (const auto& [packed, plain] : state.plains) {
                count += plain.trees;
            }
        }
        return count;
    }
}
