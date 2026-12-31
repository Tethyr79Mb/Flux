#include "Flux/Physics/PhysicsWorld.hpp"

#include "PhysicsContextImpl.hpp"
#include "Planetology/PlanetGround.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Physics.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Components/Sky.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/Scene/Seats.hpp"
#include "Flux/Scene/Ships.hpp"

// Jolt : ses en-têtes seulement ici (et jamais dans un en-tête public).
#include <Jolt/Jolt.h>

#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Flux {
    namespace {
        // Pas de simulation fixe : la même physique à 30 ou 144 images/s.
        constexpr float StepSeconds = 1.0f / 60.0f;
        // Au plus tant de pas par image : après un blocage, la simulation ralentit au lieu de s'emballer.
        constexpr int MaxStepsPerUpdate = 4;
        // En dessous de ce nombre de corps actifs, un monde est calculé sur le fil principal : réveiller les fils de
        // travail et les attendre coûtait 0,5 à 1 ms par monde et par pas, quand le calcul lui-même en prend 0,02 (un
        // vaisseau et son décor). Au-delà, les îlots de corps se répartissent sur les fils.
        constexpr JPH::uint ParallelBodyCount = 128;

        // Calques : les objets immobiles ne se testent pas entre eux ; ceux qui n'arrêtent que la caméra (verrière)
        // ne touchent rien, seul le lancer de la caméra les voit.
        namespace Layers {
            constexpr JPH::ObjectLayer NonMoving = 0;
            constexpr JPH::ObjectLayer Moving = 1;
            constexpr JPH::ObjectLayer CameraOnly = 2;
            constexpr JPH::uint Count = 3;
        }

        class BroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
            public:
            JPH::uint GetNumBroadPhaseLayers() const override { return Layers::Count; }
            JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
                return JPH::BroadPhaseLayer(static_cast<JPH::BroadPhaseLayer::Type>(layer));
            }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
            const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
                switch (static_cast<JPH::BroadPhaseLayer::Type>(layer)) {
                    case Layers::NonMoving: return "immobile";
                    case Layers::Moving: return "mobile";
                    default: return "caméra";
                }
            }
#endif
        };

        class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
            public:
            bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broadPhase) const override {
                const auto other = static_cast<JPH::BroadPhaseLayer::Type>(broadPhase);
                if (layer == Layers::CameraOnly || other == Layers::CameraOnly) {
                    return false;
                }
                return layer == Layers::Moving || other == Layers::Moving;
            }
        };

        class ObjectPairs final : public JPH::ObjectLayerPairFilter {
            public:
            bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
                if (a == Layers::CameraOnly || b == Layers::CameraOnly) {
                    return false;
                }
                return a == Layers::Moving || b == Layers::Moving;
            }
        };

        JPH::Vec3 ToJolt(const Math::Vector3f& v) { return {v.x, v.y, v.z}; }
        // Une place dans un monde : en double (JPH_DOUBLE_PRECISION), exacte même très loin de l'ancre.
        JPH::RVec3 ToJolt(const Math::Vector3d& v) { return {v.x, v.y, v.z}; }
        // Un déplacement : court, un float suffit.
        JPH::Vec3 ToJoltMotion(const Math::Vector3d& v) {
            return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
        }
        JPH::Quat ToJolt(const Math::Quaternionf& q) { return {q.x, q.y, q.z, q.w}; }
        // Jolt exige une rotation normalisée ; une rotation nulle (fichier abîmé) devient l'identité.
        JPH::Quat ToJoltRotation(const Math::Quaternionf& q) {
            const JPH::Quat rotation = ToJolt(q);
            return rotation.LengthSq() > 1.0e-12f ? rotation.Normalized() : JPH::Quat::sIdentity();
        }
        Math::Vector3f FromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
        Math::Quaternionf FromJolt(JPH::QuatArg q) { return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()}; }

        // Haut d'après la gravité ; sans gravité, le y du repère.
        JPH::Vec3 UpFrom(JPH::Vec3Arg gravity) {
            return -gravity.NormalizedOr(JPH::Vec3(0.0f, -1.0f, 0.0f));
        }
        // La même rotation, redressée au plus court pour que son y soit `up` (debout sur une planète).
        JPH::Quat Upright(JPH::QuatArg rotation, JPH::Vec3Arg up) {
            return (JPH::Quat::sFromTo(rotation.RotateAxisY(), up) * rotation).Normalized();
        }
        // Debout selon `up`, le z (l'avant du modèle glTF) vers `forward` ramené dans le plan du sol.
        JPH::Quat Facing(JPH::Vec3Arg forward, JPH::Vec3Arg up) {
            const JPH::Vec3 z = (forward - up * forward.Dot(up)).NormalizedOr(up.GetNormalizedPerpendicular());
            const JPH::Vec3 x = up.Cross(z);
            return JPH::Mat44(JPH::Vec4(x, 0.0f), JPH::Vec4(up, 0.0f), JPH::Vec4(z, 0.0f), JPH::Vec4(0.0f, 0.0f, 0.0f, 1.0f))
                .GetQuaternion()
                .Normalized();
        }

        float MaxComponent(const Math::Vector3f& v) {
            return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
        }

        // Forme de base de la collision (sans le décalage du centre), à l'échelle de l'entité. mesh : triangles déjà
        // prêts (ColliderShape::Mesh), dans le repère du modèle.
        JPH::ShapeSettings::ShapeResult CreateBaseShape(const ColliderComponent& collider, const Math::Vector3f& scale,
                                                        bool simulated, const JPH::Shape* mesh) {
            const Math::Vector3f absScale{std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)};
            // Une forme plate ou nulle n'a pas de volume : Jolt la refuserait. Un objet simulé minuscule (quelques
            // milligrammes, inertie quasi nulle) rend la simulation instable jusqu'aux NaN : 5 cm au moins.
            const float MinSize = simulated ? 0.05f : 1.0e-3f;
            if (collider.shape == ColliderShape::Mesh) {
                // Échelle de l'entité (miroir compris) ; une échelle nulle écraserait tout en un plan.
                const auto axis = [](float value) { return std::copysign(std::max(std::abs(value), 1.0e-3f), value); };
                return JPH::ScaledShapeSettings(mesh, JPH::Vec3(axis(scale.x), axis(scale.y), axis(scale.z))).Create();
            }
            if (collider.shape == ColliderShape::Sphere) {
                return JPH::SphereShapeSettings(std::max(collider.radius * MaxComponent(absScale), MinSize)).Create();
            }
            if (collider.shape == ColliderShape::Capsule) {
                const float radius = std::max(collider.radius * std::max(absScale.x, absScale.z), MinSize);
                const float halfCylinder = std::max(collider.height * absScale.y * 0.5f - radius, MinSize);
                return JPH::CapsuleShapeSettings(halfCylinder, radius).Create();
            }
            const JPH::Vec3 half = JPH::Vec3(std::max(collider.size.x * absScale.x, MinSize), std::max(collider.size.y * absScale.y, MinSize),
                                             std::max(collider.size.z * absScale.z, MinSize)) * 0.5f;
            // L'arrondi des arêtes ne peut pas dépasser la moitié du plus petit côté (sol fin).
            const float convexRadius = std::min(JPH::cDefaultConvexRadius, half.ReduceMin() * 0.5f);
            return JPH::BoxShapeSettings(half, convexRadius).Create();
        }

        // Forme de la collision, à l'échelle de l'entité. nullptr (et un message) si Jolt la refuse.
        JPH::RefConst<JPH::Shape> CreateShape(const ColliderComponent& collider, const Math::Vector3f& scale, bool simulated,
                                              const JPH::Shape* mesh) {
            JPH::RefConst<JPH::Shape> shape;
            JPH::ShapeSettings::ShapeResult result;
            if (collider.shape == ColliderShape::Mesh && scale == Math::Vector3f{1.0f, 1.0f, 1.0f}) {
                shape = mesh; // partagé par toutes les entités du même fichier
            } else {
                result = CreateBaseShape(collider, scale, simulated, mesh);
                if (result.HasError()) {
                    Log::Warning("forme de collision refusée : {}", result.GetError().c_str());
                    return nullptr;
                }
                shape = result.Get();
            }
            const Math::Vector3f center{collider.center.x * scale.x, collider.center.y * scale.y, collider.center.z * scale.z};
            if (center != Math::Vector3f{}) {
                result = JPH::RotatedTranslatedShapeSettings(ToJolt(center), JPH::Quat::sIdentity(), shape).Create();
                if (result.HasError()) {
                    return nullptr;
                }
                shape = result.Get();
            }
            return shape;
        }

        // Triangles d'un fichier glTF pour une collision (ColliderShape::Mesh). nullptr (et un message) s'il est
        // illisible ou animé : ses sommets ne sont pas dans la pose affichée.
        struct Character {
            JPH::Ref<JPH::CharacterVirtual> character; // son z : la direction du regard (le modèle regarde vers +z en glTF)
            float groundSpeed = 0.0f; // vitesse horizontale au dernier pas, pour les animations
            JPH::Vec3 walk = JPH::Vec3::sZero(); // vitesse de marche, qui rejoint la commande selon l'accélération
            float airTime = 0.0f;     // secondes sans toucher un sol où tenir debout (saut, chute, pente trop raide)
            Entity seat = NullEntity; // siège où il était posé au dernier pas
        };
    }

    namespace {
        // Ce qu'une région du dehors a de plus qu'un vaisseau : son ancre, et le sol et la gravité des planètes.
        struct Region {
            explicit Region(unsigned groundThreads) : ground(Layers::NonMoving, groundThreads) {}

            Math::WorldPosition anchor; // origine de son monde Jolt
            Planetology::PlanetGround ground;
            std::vector<Planetology::PlanetGround::Probe> probes;
            bool retired = false; // plus aucun joueur : ses corps passent dans les autres, puis elle disparaît
        };

        // Un monde Jolt : une région du dehors (UpdateRegions), ou celui d'un vaisseau (ShipComponent), dont les corps
        // sont dans son repère.
        struct Grid {
            Entity frame = NullEntity; // vaisseau ; NullEntity : une région du dehors, autour de son ancre
            std::unique_ptr<Region> region; // seulement pour une région
            std::unique_ptr<JPH::PhysicsSystem> system;
            std::unordered_map<Entity, JPH::BodyID> bodies;
            std::unordered_map<Entity, Character> characters;
            // Décors des vaisseaux posés dans ce monde (enfants d'un vaisseau qui y vit, sans les caisses) : une copie
            // cinématique qui le suit, vue du dehors. On s'y cogne, on y monte par la rampe. Clé : l'entité copiée ;
            // donnée du corps : le vaisseau, comme sa coque.
            std::unordered_map<Entity, JPH::BodyID> mirrors;
            // Repère du vaisseau (ou de la région : une place seulement) par rapport à la référence (Impl::anchor), pour
            // cette mise à jour : les corps n'y voient ni sa position ni sa rotation, seulement son échelle (celle de ses
            // enfants dans le monde).
            Math::Vector3d framePosition;
            Math::Quaternionf frameRotation;
            Math::Vector3f frameScale{1.0f, 1.0f, 1.0f};

            // Transformation relative à la référence ramenée dans le repère de ce monde.
            RelativeTransform InFrame(const RelativeTransform& transform) const {
                if (frame == NullEntity) {
                    return {transform.entity, transform.position - framePosition, transform.rotation, transform.scale};
                }
                const Math::Quaternionf inverse = frameRotation.Conjugate();
                return {transform.entity, inverse.Rotate(transform.position - framePosition),
                        Math::Normalize(inverse * transform.rotation), transform.scale};
            }
        };

    }

    struct PhysicsWorld::Impl {
        BroadPhaseLayers broadPhaseLayers;
        ObjectVsBroadPhase objectVsBroadPhase;
        ObjectPairs objectPairs;
        std::shared_ptr<PhysicsContext> context; // partagé avec les autres mondes ; le sien si on n'en donne pas
        PhysicsContext::Impl& shared;
        std::vector<std::unique_ptr<Grid>> grids; // [0] : la première région ; puis un par vaisseau, et les autres régions

        // Où regardent les régions : les joueurs, groupés quand ils sont tout près l'un de l'autre (UpdateRegions).
        struct Focus {
            Math::WorldPosition position;
            Grid* region = nullptr;
            int group = 0;
        };
        std::vector<Focus> focuses;
        std::vector<Focus> warping;
        std::vector<std::pair<Grid*, int>> claims; // de AssignRegions, gardés pour ne rien allouer à chaque pas
        std::vector<Grid*> kept;
        // Un joueur au dernier pas.
        struct KnownPlayer {
            Grid* region = nullptr;
            Math::WorldPosition position;
            bool warps = false;
        };
        std::unordered_map<Entity, KnownPlayer> knownPlayers;
        int regionCount = 1;

        bool anchored = false;
        Math::WorldPosition anchor; // référence des `transforms` : l'ancre de la première région
        std::vector<RelativeTransform> transforms;
        // Place de chaque entité dans `transforms`, par numéro d'entité (sans sa version) : FindTransform sert pour
        // chaque corps à chaque pas, une recherche dans toute la liste coûtait corps x entités.
        std::vector<std::uint32_t> transformIndex;
        double accumulator = 0.0;
        double time = 0.0; // simulé, en secondes
        // Saut demandé pendant une image sans pas de physique (plus de 60 images/s) : gardé pour le pas suivant, sinon
        // l'appui serait perdu avant d'être vu.
        // Commandes des personnages joués, reçues depuis le dernier pas de physique (gardées sans pas : moins d'un pas
        // écoulé), le saut retenu jusqu'au pas suivant.
        std::vector<std::pair<Entity, CharacterInput>> pendingInputs;
        // Dernier passage de chaque personnage d'un monde à l'autre : pas de nouveau passage juste après (au bas de
        // la rampe, il toucherait les deux sols à la fois).
        std::unordered_map<Entity, double> transfers;
        // Vitesse de marche d'un personnage qui change de monde, dans le repère du nouveau : son corps y est recréé à
        // la synchronisation suivante, et il s'arrêterait net en passant la rampe.
        std::unordered_map<Entity, JPH::Vec3> carriedWalk;
        // Vitesses d'un objet simulé ou d'un personnage qui change de région, reprises par son nouveau corps.
        std::unordered_map<Entity, std::pair<JPH::Vec3, JPH::Vec3>> carriedVelocity;
        Entity player = NullEntity;
        bool warnedChild = false;
        bool warnedMeshSimulated = false;
        // Enveloppe convexe de chaque vaisseau (ses collisions immobiles, dans son repère), pour qu'il bute sur le
        // décor ; nullptr : rien de solide, il passe partout.
        std::unordered_map<Entity, JPH::RefConst<JPH::Shape>> shipShapes;
        std::unordered_set<Entity> disabledColliders; // ColliderComponent::enabled à false, déjà sans corps
        std::vector<Entity> pilotedShips; // MoveShips : ceux des joueurs aux commandes (pas d'allocation par image)
        std::vector<Entity> leavingShips; // LeaveCarriers, gardé d'une image à l'autre : pas d'allocation
        std::vector<std::pair<Entity, Entity>> boardingShips; // MoveShips : vaisseau posé dans un porteur, et ce porteur
        // Réglages du monde (WorldComponent) : densité de l'air hors planètes, et freinage k de l'air (dv/dt = -k ·
        // densité · |v| · v), tiré de la vitesse de chute limite sur Terre (g = k · v²).
        float worldAir = 0.0f;
        float airDrag = DragFor(WorldComponent{}.terminalSpeed);

        Impl(std::shared_ptr<PhysicsContext> owner, PhysicsContext::Impl& details)
            : context(std::move(owner)), shared(details) {
            grids.push_back(CreateGrid(NullEntity));
        }

        ~Impl() {
            for (const std::unique_ptr<Grid>& grid : grids) {
                DestroyGrid(*grid);
            }
            grids.clear();
        }

        std::unique_ptr<Grid> CreateGrid(Entity frame) {
            auto grid = std::make_unique<Grid>();
            grid->frame = frame;
            grid->system = std::make_unique<JPH::PhysicsSystem>();
            // Le monde de la scène peut être grand ; un vaisseau, beaucoup moins.
            const bool world = frame == NullEntity;
            const JPH::uint maxBodies = world ? 65536 : 8192;
            constexpr JPH::uint BodyMutexes = 0; // 0 : valeur par défaut de Jolt
            const JPH::uint maxBodyPairs = world ? 65536 : 8192;
            const JPH::uint maxContacts = world ? 10240 : 4096;
            grid->system->Init(maxBodies, BodyMutexes, maxBodyPairs, maxContacts, broadPhaseLayers, objectVsBroadPhase, objectPairs);
            if (world) {
                grid->region = std::make_unique<Region>(grids.empty() ? 4u : 1u);
                if (!grids.empty()) {
                    grid->system->SetGravity(grids.front()->system->GetGravity());
                }
            }
            return grid;
        }

        static void DestroyGrid(Grid& grid) {
            if (grid.region) {
                grid.region->ground.Clear(*grid.system);
            }
            grid.characters.clear(); // leurs corps internes vivent dans le système
            JPH::BodyInterface& bodyInterface = grid.system->GetBodyInterface();
            for (auto* map : {&grid.bodies, &grid.mirrors}) {
                for (const auto& [entity, id] : *map) {
                    if (!id.IsInvalid()) {
                        bodyInterface.RemoveBody(id);
                        bodyInterface.DestroyBody(id);
                    }
                }
                map->clear();
            }
            grid.system.reset();
        }

        // Monde d'un vaisseau (nullptr : pas encore créé, ou frame n'en est pas un).
        Grid* FindGrid(Entity frame) {
            if (frame == NullEntity) {
                return nullptr;
            }
            const auto found = std::ranges::find(grids, frame, [](const std::unique_ptr<Grid>& grid) { return grid->frame; });
            return found == grids.end() ? nullptr : found->get();
        }

        // Région du dehors où est ce point (par rapport à la référence) : celle du joueur le plus proche.
        Grid& RegionAt(const Math::Vector3d& position) const {
            Grid* best = grids.front().get();
            if (regionCount > 1) {
                double nearest = std::numeric_limits<double>::max();
                for (const Focus& focus : focuses) {
                    const double distance = Math::Length(position - Math::Delta(anchor, focus.position));
                    if (distance < nearest) {
                        nearest = distance;
                        best = focus.region;
                    }
                }
            }
            return *best;
        }
        Grid& RegionAt(const Math::WorldPosition& position) const { return RegionAt(Math::Delta(anchor, position)); }

        // Monde où vit une entité : celui de son vaisseau, sinon la région où elle est. nullptr : pas encore placée.
        Grid* FindHolder(const Scene& scene, Entity entity) {
            if (const Entity ship = scene.GetShip(entity); ship != NullEntity) {
                return FindGrid(ship);
            }
            const RelativeTransform* transform = FindTransform(entity);
            return transform ? &RegionAt(transform->position) : nullptr;
        }

        // Transformation d'une entité par rapport à la référence, d'après la liste calculée pour cette mise à jour.
        const RelativeTransform* FindTransform(Entity entity) const {
            const auto index = static_cast<std::size_t>(entt::to_entity(entity));
            if (entity == NullEntity || index >= transformIndex.size()) {
                return nullptr;
            }
            const std::uint32_t slot = transformIndex[index];
            return slot < transforms.size() && transforms[slot].entity == entity ? &transforms[slot] : nullptr;
        }

        void ComputeTransforms(const Scene& scene) {
            scene.ComputeRelativeTransforms(anchor, transforms);
            // Cases anciennes laissées telles quelles : FindTransform vérifie l'entité (une case périmée, ou une entité
            // recréée sous le même numéro, ne répond pas).
            for (std::uint32_t slot = 0; slot < transforms.size(); ++slot) {
                const auto index = static_cast<std::size_t>(entt::to_entity(transforms[slot].entity));
                if (index >= transformIndex.size()) {
                    transformIndex.resize(index + 1, std::numeric_limits<std::uint32_t>::max());
                }
                transformIndex[index] = slot;
            }
        }

        static float DragFor(float terminalSpeed) {
            const float speed = std::max(terminalSpeed, 1.0f);
            return 9.81f / (speed * speed);
        }

        // Densité de l'air en ce point d'un monde : celle des planètes ou du monde dehors. À bord d'un vaisseau, rien :
        // on n'y tombe jamais assez longtemps pour que l'air compte.
        float AirAt(const Grid& grid, JPH::RVec3Arg position) const {
            if (grid.frame != NullEntity) {
                return 0.0f;
            }
            if (!grid.region->ground.HasPlanets()) {
                return worldAir;
            }
            return grid.region->ground.GetAir({position.GetX(), position.GetY(), position.GetZ()}, worldAir);
        }

        Math::Vector3f GetOutsideGravity(const Math::WorldPosition& position, const Math::Vector3f& base) const {
            const Region& region = *RegionAt(position).region;
            return region.ground.GetGravity(Math::Delta(region.anchor, position), base);
        }

        // Vitesse freinée par l'air pendant un pas : implicite (v / (1 + k·ρ·|v|·dt)), stable même très vite.
        JPH::Vec3 Brake(JPH::Vec3Arg velocity, float air) const {
            return velocity / (1.0f + airDrag * air * velocity.Length() * StepSeconds);
        }

        // Gravité en ce point d'un monde (dans son repère) : celle du vaisseau à bord, celle des planètes ou du monde dehors.
        JPH::Vec3 GravityAt(const Grid& grid, JPH::RVec3Arg position) const {
            const JPH::Vec3 gravity = grid.system->GetGravity();
            if (grid.frame != NullEntity || !grid.region->ground.HasPlanets()) {
                return gravity;
            }
            const Math::Vector3d at{position.GetX(), position.GetY(), position.GetZ()};
            return ToJolt(grid.region->ground.GetGravity(at, FromJolt(gravity)));
        }

        // Ancre trop loin des joueurs de la région : les places sont en double, mais le premier tri de Jolt (broadphase)
        // est en float et grossit les boîtes avec la distance (1 m à 10 000 km, 8 mm à 100 km). Le monde de la région est
        // décalé pour que l'ancre soit sur focus.
        void Recenter(const Scene& scene, Grid& world, const Math::WorldPosition& focus) {
            constexpr double RecenterDistance = 1.0e5; // m
            Region& region = *world.region;
            const Math::Vector3d offset = Math::Delta(region.anchor, focus);
            if (Math::Length(offset) < RecenterDistance) {
                return;
            }
            JPH::BodyInterface& bodyInterface = world.system->GetBodyInterface();
            const JPH::RVec3 shift = -ToJolt(offset);
            for (auto* map : {&world.bodies, &world.mirrors}) {
                for (const auto& [entity, id] : *map) {
                    if (id.IsInvalid()) {
                        continue;
                    }
                    // Un décor immobile reprend sa place exacte : ajouté décalage après décalage (un warp en fait des
                    // milliers), l'arrondi le ferait glisser.
                    const bool still = scene.IsValid(entity) && bodyInterface.GetMotionType(id) == JPH::EMotionType::Static;
                    bodyInterface.SetPosition(id, still ? ToJolt(Math::Delta(focus, scene.GetWorldPosition(entity)))
                                                        : bodyInterface.GetPosition(id) + shift, JPH::EActivation::DontActivate);
                }
            }
            for (const auto& [entity, character] : world.characters) {
                character.character->SetPosition(character.character->GetPosition() + shift);
            }
            region.ground.Shift(*world.system, offset * -1.0);
            region.anchor = focus;
        }

        // Une région (un monde Jolt et son ancre) par groupe de joueurs : sur un serveur, chacun a une physique précise et
        // un tri des collisions efficace, où qu'il soit. Tout le reste va dans la région du joueur le plus proche
        // (RegionAt). Deux groupes sont toujours à plus de JoinDistance l'un de
        // l'autre (GroupFocuses) : la limite entre deux régions passe
        // toujours à des centaines de kilomètres de tout joueur, personne ne la voit. En solo, une seule région.
        // Rend vrai si un monde est apparu ou si un joueur arrive quelque part d'un coup : le sol est à faire avant de
        // bouger.
        bool UpdateRegions(const Scene& scene) {
            constexpr double ShareDistance = 1.0e5; // m : un seul point pour les joueurs voisins
            constexpr double JumpDistance = 1.0e4;  // m en un pas, hors warp : téléporté
            bool prepare = false;
            focuses.clear();
            warping.clear();
            std::erase_if(knownPlayers, [&](const auto& entry) { return !scene.IsValid(entry.first); });
            for (const auto [entity, character] : scene.GetRegistry().view<const CharacterComponent>().each()) {
                if (!character.player) {
                    continue;
                }
                const Math::WorldPosition position = scene.GetWorldPosition(entity);
                bool warps = false; // en warp, il file sans collision : il ne fait ni ne rejoint de région en passant
                for (Entity ship = scene.GetShip(entity); ship != NullEntity; ship = scene.GetShip(ship)) {
                    warps = warps || scene.Get<ShipComponent>(ship).passThrough;
                }
                const auto [found, added] = knownPlayers.try_emplace(entity);
                KnownPlayer& known = found->second;
                // Arrivé dans la partie, sorti de warp ou téléporté : rien n'est encore fait autour de lui.
                prepare = prepare || (!warps && (added || known.warps || Math::Length(Math::Delta(known.position, position)) > JumpDistance));
                known.position = position;
                known.warps = warps;
                std::vector<Focus>& points = warps ? warping : focuses;
                if (!std::ranges::any_of(points, [&](const Focus& focus) {
                        return focus.region == known.region && Math::Length(Math::Delta(focus.position, position)) < ShareDistance;
                    })) {
                    points.push_back({position, known.region, static_cast<int>(points.size())});
                }
            }
            if (focuses.empty()) {
                focuses.swap(warping); // tous en warp (le solo) : ils gardent leur monde, recentré sur eux
            }
            GroupFocuses();
            prepare = AssignRegions() || prepare;
            // Chaque région autour de son joueur le plus proche de l'ancre.
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (grid->region && !grid->region->retired) {
                    if (const Focus* focus = NearestFocus(*grid)) {
                        Recenter(scene, *grid, focus->position);
                    }
                }
            }
            anchor = grids.front()->region->anchor;
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (grid->region) {
                    grid->framePosition = Math::Delta(anchor, grid->region->anchor);
                }
            }
            for (auto& [entity, known] : knownPlayers) {
                known.region = &RegionAt(known.position);
            }
            return prepare;
        }

        // Groupes de points proches, de proche en proche : même numéro.
        void GroupFocuses() {
            constexpr double JoinDistance = 1.0e6;  // m
            constexpr double SplitDistance = 2.0e6; // déjà ensemble : séparés seulement plus loin (pas d'allers-retours)
            for (std::size_t i = 0; i < focuses.size(); ++i) {
                for (std::size_t j = 0; j < i; ++j) {
                    const bool together = focuses[i].region != nullptr && focuses[i].region == focuses[j].region;
                    if (focuses[i].group == focuses[j].group
                        || Math::Length(Math::Delta(focuses[i].position, focuses[j].position)) > (together ? SplitDistance : JoinDistance)) {
                        continue;
                    }
                    const int from = focuses[i].group;
                    const int to = focuses[j].group;
                    for (Focus& focus : focuses) {
                        focus.group = focus.group == from ? to : focus.group;
                    }
                }
            }
        }

        // Point de la région le plus proche de son ancre ; nullptr : aucun.
        const Focus* NearestFocus(const Grid& grid) const {
            const Focus* nearest = nullptr;
            for (const Focus& focus : focuses) {
                if (focus.region == &grid
                    && (!nearest || Math::Length(Math::Delta(grid.region->anchor, focus.position))
                                        < Math::Length(Math::Delta(grid.region->anchor, nearest->position)))) {
                    nearest = &focus;
                }
            }
            return nearest;
        }

        // Une région par groupe : il garde une de celles de ses joueurs (la plus peuplée de corps), sinon une nouvelle.
        // Faux si rien n'a changé.
        bool AssignRegions() {
            if (focuses.empty()) {
                return false; // personne (serveur vide) : les régions restent, sans joueur pour les départager
            }
            // Une région partagée par deux groupes (ils se séparent) reste à celui qui est près de son ancre : le décor
            // autour d'elle n'a pas à changer de monde.
            claims.clear();
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (grid->region) {
                    if (const Focus* nearest = NearestFocus(*grid)) {
                        claims.emplace_back(grid.get(), nearest->group);
                    } else if (regionCount == 1) {
                        claims.emplace_back(grid.get(), focuses.front().group); // premier joueur arrivé
                    }
                }
            }
            bool changed = false;
            kept.clear();
            for (std::size_t i = 0; i < focuses.size(); ++i) {
                const int group = focuses[i].group;
                if (std::ranges::find(focuses, group, &Focus::group) - focuses.begin() != static_cast<std::ptrdiff_t>(i)) {
                    continue; // groupe déjà servi
                }
                Grid* region = nullptr;
                for (const auto& [grid, owner] : claims) {
                    if (owner == group && (!region || grid->bodies.size() > region->bodies.size())) {
                        region = grid;
                    }
                }
                if (!region) {
                    grids.push_back(CreateGrid(NullEntity));
                    region = grids.back().get();
                    region->region->anchor = focuses[i].position;
                    changed = true;
                }
                kept.push_back(region);
                for (Focus& focus : focuses) {
                    if (focus.group == group) {
                        focus.region = region;
                    }
                }
            }
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (grid->region && !std::ranges::contains(kept, grid.get())) {
                    grid->region->retired = true;
                    changed = true;
                }
            }
            if (changed) {
                // La première de la liste sert de référence et répond quand il n'y en a qu'une : jamais une retirée.
                std::ranges::stable_partition(grids, [](const std::unique_ptr<Grid>& grid) { return grid->region && !grid->region->retired; });
                regionCount = static_cast<int>(kept.size());
            }
            return changed;
        }

        // Régions vidées par Synchronize.
        void RemoveRetiredRegions() {
            std::erase_if(grids, [](const std::unique_ptr<Grid>& grid) {
                if (!grid->region || !grid->region->retired) {
                    return false;
                }
                DestroyGrid(*grid);
                return true;
            });
        }

        // Ce qui peut toucher le sol d'une planète : personnages, vaisseaux à la racine, objets simulés du monde.
        void CollectProbes(const Scene& scene) {
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (grid->region) {
                    grid->region->probes.clear();
                }
            }
            const auto speedOf = [&](Entity entity) {
                if (const Grid* grid = FindHolder(scene, entity)) {
                    if (const auto found = grid->characters.find(entity); found != grid->characters.end()) {
                        return static_cast<double>(found->second.character->GetLinearVelocity().Length());
                    }
                }
                return 0.0;
            };
            for (const Entity entity : scene.GetRegistry().view<const CharacterComponent>()) {
                const double speed = speedOf(entity);
                const Math::WorldPosition position = scene.GetWorldPosition(entity);
                Region& region = *RegionAt(position).region;
                region.probes.push_back({Math::Delta(region.anchor, position), 20.0 + speed, speed});
            }
            for (const auto [entity, ship] : scene.GetRegistry().view<const ShipComponent>().each()) {
                if (scene.GetParent(entity) != NullEntity || ship.passThrough) {
                    continue; // en warp, il ne touche pas le sol : pas d'immenses disques de sol devant lui
                }
                const JPH::Shape* shape = GetShipShape(scene, entity);
                const double size = shape ? shape->GetLocalBounds().GetExtent().Length() : 10.0;
                const double speed = Math::Length(ship.velocity);
                Region& region = *RegionAt(scene.GetWorldPosition(entity)).region;
                const Math::Vector3d position = Math::Delta(region.anchor, scene.GetWorldPosition(entity));
                region.probes.push_back({position, size + 20.0 + speed, speed});
                // Rapide : le sol de là où il sera dans un quart, une demie et une seconde (le disque autour de lui est
                // borné, voir Planetology::PlanetGround::Request).
                const Math::Vector3d velocity(scene.GetWorldRotation(entity).Rotate(ship.velocity));
                for (const double ahead : {0.25, 0.5, 1.0}) {
                    if (speed * ahead > 100.0) {
                        region.probes.push_back({position + velocity * ahead, size + 20.0 + speed, speed});
                    }
                }
            }
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (!grid->region) {
                    continue;
                }
                const JPH::BodyInterface& bodyInterface = grid->system->GetBodyInterface();
                for (const auto& [entity, id] : grid->bodies) {
                    if (id.IsInvalid() || bodyInterface.GetMotionType(id) != JPH::EMotionType::Dynamic) {
                        continue;
                    }
                    // Endormi aussi : son sol doit rester là pour quand on le réveillera.
                    const JPH::RVec3 position = bodyInterface.GetCenterOfMassPosition(id);
                    const double speed = bodyInterface.IsActive(id) ? bodyInterface.GetLinearVelocity(id).Length() : 0.0;
                    const double size = bodyInterface.GetShape(id)->GetLocalBounds().GetExtent().Length();
                    grid->region->probes.push_back({{position.GetX(), position.GetY(), position.GetZ()}, size + 5.0 + speed, speed});
                }
            }
        }

        void UpdateGround(const Scene& scene, bool wait) {
            CollectProbes(scene);
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (grid->region) {
                    Region& region = *grid->region;
                    region.ground.Update(scene, region.anchor, region.probes, *grid->system, shared.assetsDirectory, wait);
                }
            }
        }

        // Objets simulés du monde : près d'une planète, Jolt les tire vers le bas du monde, on corrige vers son centre ;
        // dans l'air, ils sont freinés.
        void ApplyOutsideForces(const Grid& grid) {
            const bool planets = grid.region && grid.region->ground.HasPlanets();
            if (grid.frame != NullEntity || (!planets && worldAir <= 0.0f)) {
                return;
            }
            JPH::BodyInterface& bodyInterface = grid.system->GetBodyInterface();
            const JPH::Vec3 base = grid.system->GetGravity();
            for (const auto& [entity, id] : grid.bodies) {
                if (id.IsInvalid() || bodyInterface.GetMotionType(id) != JPH::EMotionType::Dynamic || !bodyInterface.IsActive(id)) {
                    continue;
                }
                const JPH::RVec3 position = bodyInterface.GetCenterOfMassPosition(id);
                if (planets) {
                    const JPH::Vec3 difference = GravityAt(grid, position) - base;
                    if (difference.LengthSq() > 1.0e-8f) {
                        bodyInterface.AddLinearVelocity(id, difference * (bodyInterface.GetGravityFactor(id) * StepSeconds));
                    }
                }
                if (const float air = AirAt(grid, position); air > 0.0f) {
                    bodyInterface.SetLinearVelocity(id, Brake(bodyInterface.GetLinearVelocity(id), air));
                }
            }
        }

        void ChooseAnchor(const Scene& scene) {
            // Là où est le joueur, sinon le premier objet physique : la simulation se passe autour de lui. Pas
            // seulement son secteur : à des centaines de milliers de km du coin du secteur (une planète en orbite),
            // les floats de Jolt perdraient des mètres, et le sol fait au chargement garderait ces trous.
            const entt::registry& registry = scene.GetRegistry();
            for (const auto [entity, character] : registry.view<const CharacterComponent>().each()) {
                if (character.player) {
                    anchor = grids.front()->region->anchor = scene.GetWorldPosition(entity);
                    anchored = true;
                    return;
                }
            }
            const auto first = [&](auto view) {
                if (view.begin() != view.end()) {
                    anchor = grids.front()->region->anchor = scene.GetWorldPosition(*view.begin());
                    anchored = true;
                }
            };
            first(registry.view<const ColliderComponent>());
            if (!anchored) {
                first(registry.view<const CharacterComponent>());
            }
            if (!anchored) {
                first(registry.view<const ShipComponent>());
            }
        }

        // Points de l'enveloppe d'un vaisseau : ses collisions immobiles (maillages : leurs sommets ; formes simples :
        // les coins de leur boîte), dans son repère ; ni les objets simulés, ni la verrière « caméra seulement », ni
        // les pièces mobiles (une plateforme descendue le soulèverait), ni les personnages, ni les vaisseaux qu'il transporte.
        void CollectShipPoints(const Scene& scene, Entity entity, const Math::Vector3f& position, const Math::Quaternionf& rotation,
                               const Math::Vector3f& scale, std::vector<Math::Vector3f>& points) {
            if (scene.TryGet<CharacterComponent>(entity)) {
                return;
            }
            const auto add = [&](const Math::Vector3f& local) {
                points.push_back(position + rotation.Rotate(Math::Vector3f{local.x * scale.x, local.y * scale.y, local.z * scale.z}));
            };
            if (const auto* collider = scene.TryGet<ColliderComponent>(entity);
                collider && collider->enabled && !collider->simulatePhysics && !collider->cameraOnly && !collider->movable) {
                if (collider->shape == ColliderShape::Mesh) {
                    if (const CollisionMesh* mesh = FindMesh(scene, entity, *collider); mesh && mesh->shape) {
                        // Enveloppe du maillage, calculée une fois à sa lecture (quelques centaines de points).
                        for (const Math::Vector3f& point : mesh->hull) {
                            add(point);
                        }
                    }
                } else {
                    Math::Vector3f half = collider->size * 0.5f;
                    if (collider->shape == ColliderShape::Sphere) {
                        half = {collider->radius, collider->radius, collider->radius};
                    } else if (collider->shape == ColliderShape::Capsule) {
                        half = {collider->radius, collider->height * 0.5f, collider->radius};
                    }
                    for (int corner = 0; corner < 8; ++corner) {
                        add(collider->center + Math::Vector3f{(corner & 1) ? half.x : -half.x, (corner & 2) ? half.y : -half.y,
                                                              (corner & 4) ? half.z : -half.z});
                    }
                }
            }
            scene.ForEachChild(entity, [&](Entity child) {
                if (scene.TryGet<ShipComponent>(child)) {
                    return; // il bouge de lui-même
                }
                const TransformComponent& transform = scene.Get<TransformComponent>(child);
                const Math::Vector3f offset{static_cast<float>(transform.position.x) * scale.x,
                                            static_cast<float>(transform.position.y) * scale.y,
                                            static_cast<float>(transform.position.z) * scale.z};
                CollectShipPoints(scene, child, position + rotation.Rotate(offset), Math::Normalize(rotation * transform.rotation),
                                  {scale.x * transform.scale.x, scale.y * transform.scale.y, scale.z * transform.scale.z}, points);
            });
        }

        // Enveloppe convexe du vaisseau, calculée une fois : elle passe sous les ailes et entre les dérives (pas de
        // vol sous un surplomb), mais suffit pour se poser et buter contre le sol ou un mur.
        const JPH::Shape* GetShipShape(const Scene& scene, Entity ship) {
            if (const auto found = shipShapes.find(ship); found != shipShapes.end()) {
                return found->second.GetPtr();
            }
            std::vector<Math::Vector3f> points;
            CollectShipPoints(scene, ship, {}, {}, scene.Get<TransformComponent>(ship).scale, points);
            JPH::RefConst<JPH::Shape> shape;
            if (points.size() >= 4) {
                JPH::Array<JPH::Vec3> hull;
                hull.reserve(points.size());
                for (const Math::Vector3f& point : points) {
                    hull.push_back(ToJolt(point));
                }
                const JPH::ShapeSettings::ShapeResult result = JPH::ConvexHullShapeSettings(hull, 0.02f).Create();
                if (result.HasError()) {
                    Log::Warning("« {} » : enveloppe de collision du vaisseau impossible ({}), il traversera le décor",
                                 scene.Get<NameComponent>(ship).name, result.GetError().c_str());
                } else {
                    // Jolt place une forme par son centre de masse, ici on la place par l'origine du vaisseau : le
                    // centre est ramené sur elle. Sinon un vaisseau au train bas s'enfonçait d'autant dans le sol.
                    const JPH::Shape* envelope = result.Get();
                    shape = new JPH::OffsetCenterOfMassShape(envelope, -envelope->GetCenterOfMass());
                }
            }
            return shipShapes.emplace(ship, shape).first->second.GetPtr();
        }

        // Le décor immobile du monde (pas la verrière « caméra seulement », ni les caisses, coques et copies qui
        // bougent) : ce sur quoi un vaisseau bute.
        // Ce qu'un vaisseau à la racine heurte : le décor immobile du monde, et les autres vaisseaux (leur coque, et les
        // copies de leur décor : murs et sol d'une station, coque d'un chasseur). Ni les siennes, ni les objets
        // simulés (caisses), ni ce qui n'arrête que la caméra, ni les personnages : l'enveloppe est pleine sous le
        // ventre, et quelqu'un entre les pattes (à l'ascenseur) l'empêchait de se savoir posé.
        class ShipFilter final : public JPH::BodyFilter {
            public:
            ShipFilter(const Grid& grid, Entity self) : m_grid(grid), m_self(self) {}
            bool ShouldCollideLocked(const JPH::Body& body) const override {
                if (body.GetObjectLayer() == Layers::CameraOnly || body.IsDynamic()) {
                    return false;
                }
                const auto entity = static_cast<Entity>(static_cast<entt::id_type>(body.GetUserData()));
                return body.IsStatic() || (entity != m_self && !m_grid.characters.contains(entity));
            }

            private:
            const Grid& m_grid;
            Entity m_self;
        };

        // Enfoncement le plus profond de l'enveloppe dans le décor, à cette place.
        float Penetration(const Grid& grid, Entity self, const JPH::Shape& shape, JPH::QuatArg rotation, JPH::RVec3Arg position) const {
            JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
            const ShipFilter filter(grid, self);
            grid.system->GetNarrowPhaseQuery().CollideShape(&shape, JPH::Vec3::sOne(),
                                                            JPH::RMat44::sRotationTranslation(rotation, position),
                                                            JPH::CollideShapeSettings{}, position, collector, {}, {},
                                                            filter);
            float deepest = 0.0f;
            for (const JPH::CollideShapeResult& hit : collector.mHits) {
                deepest = std::max(deepest, hit.mPenetrationDepth);
            }
            return deepest;
        }

        // Premier obstacle sur le trajet de l'enveloppe : fraction du trajet et normale de la surface (vers le
        // vaisseau). Les surfaces dont on s'éloigne ou qu'on longe (posé au sol, on roule) ne comptent pas. contact : le
        // point touché, depuis position.
        bool CastShip(const Grid& grid, Entity self, const JPH::Shape& shape, JPH::QuatArg rotation, JPH::RVec3Arg position,
                      JPH::Vec3Arg motion, float& fraction, JPH::Vec3& normal, JPH::Vec3* contact = nullptr) const {
            const JPH::RShapeCast cast(&shape, JPH::Vec3::sOne(), JPH::RMat44::sRotationTranslation(rotation, position),
                                       motion);
            JPH::ShapeCastSettings settings;
            settings.mReturnDeepestPoint = true; // déjà au contact : un vrai point de contact
            // Au contact (1 mm), Jolt prend parfois la face touchée pour une face arrière et l'ignore : le vaisseau
            // s'enfonçait alors d'une image dans le sol. Le tri se fait plus bas, sur la vraie normale de la face.
            settings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
            JPH::AllHitCollisionCollector<JPH::CastShapeCollector> collector;
            const ShipFilter filter(grid, self);
            grid.system->GetNarrowPhaseQuery().CastShape(cast, settings, position, collector, {}, {}, filter); // contacts depuis position
            bool hit = false;
            fraction = 1.0f;
            for (const JPH::ShapeCastResult& result : collector.mHits) {
                if (result.mFraction >= fraction) {
                    continue;
                }
                // Normale de la face touchée (celle du sol, d'un mur) : plus sûre que l'axe de pénétration, quelconque
                // quand deux faces planes se touchent tout juste.
                JPH::BodyLockRead lock(grid.system->GetBodyLockInterfaceNoLock(), result.mBodyID2);
                if (!lock.Succeeded()) {
                    continue;
                }
                const JPH::Vec3 surface = lock.GetBody().GetWorldSpaceSurfaceNormal(result.mSubShapeID2, position + result.mContactPointOn2);
                if (surface.Dot(motion) >= -1.0e-6f) {
                    continue;
                }
                fraction = result.mFraction;
                normal = surface;
                if (contact) {
                    *contact = result.mContactPointOn2;
                }
                hit = true;
            }
            return hit;
        }

        // Pente du sol sous le vaisseau : plan passant par le sol sous les quatre coins de son enveloppe (rayons vers
        // son bas, sur `reach` mètres sous elle). Pas la face que l'enveloppe toucherait la première : sur un sol
        // bosselé, elle change dès qu'il tourne un peu, et se remettre parallèle à elle le ferait basculer sans fin
        // d'une face à l'autre. Faux si un coin est au-dessus du vide. above : départ des rayons au-dessus de l'enveloppe.
        bool FindGroundSlope(const Grid& grid, Entity self, const JPH::Shape& shape, JPH::QuatArg rotation, JPH::RVec3Arg position,
                             float reach, JPH::Vec3& normal, float above = 0.0f) const {
            const JPH::AABox bounds = shape.GetLocalBounds();
            const JPH::Vec3 center = bounds.GetCenter();
            const JPH::Vec3 extent = bounds.GetExtent();
            const JPH::Vec3 down = rotation * JPH::Vec3(0.0f, -1.0f, 0.0f);
            const float length = above + 2.0f * extent.GetY() + reach;
            const ShipFilter filter(grid, self);
            std::array<JPH::Vec3, 4> ground; // depuis position
            for (int corner = 0; corner < 4; ++corner) {
                // Un peu en retrait des coins : sous un bout d'aile, le sol ne compte pas plus qu'ailleurs.
                const JPH::Vec3 local(center.GetX() + extent.GetX() * (corner & 1 ? 0.8f : -0.8f), center.GetY() + extent.GetY() + above,
                                      center.GetZ() + extent.GetZ() * (corner & 2 ? 0.8f : -0.8f));
                const JPH::RRayCast ray(position + rotation * local, down * length);
                JPH::RayCastResult hit;
                if (!grid.system->GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, filter)) {
                    return false;
                }
                ground[corner] = JPH::Vec3(ray.GetPointOnRay(hit.mFraction) - position);
            }
            // Normale du quadrilatère : produit de ses diagonales, tournée vers le haut du vaisseau.
            const JPH::Vec3 cross = (ground[3] - ground[0]).Cross(ground[2] - ground[1]);
            if (cross.LengthSq() < 1.0e-12f) {
                return false;
            }
            normal = cross.Dot(down) > 0.0f ? -cross.Normalized() : cross.Normalized();
            return true;
        }

        // Dans un autre vaisseau à la racine (le hangar d'une station, d'un porte-vaisseaux : dans la boîte de son
        // enveloppe), la gravité de son pont : un vaisseau garé sans pilote s'y pose sur ses roues, même loin de
        // toute planète. Rend ce porteur, ou NullEntity. Parcourt les vaisseaux de la scène : seulement pour ceux qui
        // tombent ou se posent, peu nombreux.
        Entity FindCarrierGravity(const Scene& scene, Entity self, const Math::WorldPosition& at, JPH::Vec3& gravity) {
            for (const auto [other, carrier] : scene.GetRegistry().view<const ShipComponent>().each()) {
                if (other == self || carrier.gravity <= 0.0f || scene.GetParent(other) != NullEntity) {
                    continue;
                }
                const JPH::Shape* hull = GetShipShape(scene, other);
                if (!hull) {
                    continue;
                }
                const Math::Quaternionf rotation = scene.GetWorldRotation(other);
                const Math::Vector3f local = rotation.Conjugate().Rotate(Math::Vector3f(Math::Delta(scene.GetWorldPosition(other), at)));
                if (hull->GetLocalBounds().Contains(ToJolt(local))) {
                    gravity = ToJolt(rotation.Rotate(Math::Vector3f{0.0f, -carrier.gravity, 0.0f}));
                    return other;
                }
            }
            return NullEntity;
        }

        // Le premier sol sous ce vaisseau, vers le bas du pont (gravity), est celui du porteur : il est dans son hangar, pas
        // posé sur une planète entre ses pieds ou sous son aile.
        bool IsAboveDeck(const Grid& grid, Entity self, Entity carrier, JPH::RVec3Arg position, JPH::Vec3Arg gravity) const {
            constexpr float Reach = 100.0f; // m : plus haut qu'un hangar
            const ShipFilter filter(grid, self);
            const JPH::RRayCast ray(position, UpFrom(gravity) * -Reach);
            JPH::RayCastResult hit;
            return grid.system->GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, filter)
                   && static_cast<Entity>(static_cast<entt::id_type>(grid.system->GetBodyInterfaceNoLock().GetUserData(hit.mBodyID))) == carrier;
        }

        // Vaisseau sans pilote qui touche le sol autrement que sur ses roues (sur le nez, une aile, le dos) : il bascule
        // autour du point touché jusqu'à être parallèle au sol, et ses frottements l'arrêtent. Sinon il restait en
        // équilibre et dévalait la pente. up : le haut du lieu ; velocity : dans le monde physique ; pivot : déplacement
        // de son origine qui laisse en place le point touché.
        // Faux s'il n'y a rien à faire : déjà parallèle au sol, ou en l'air.
        bool TipOver(const Grid& grid, Entity self, const JPH::Shape& shape, JPH::RVec3Arg position, JPH::Vec3Arg up, float delta,
                     Math::Quaternionf& rotation, JPH::Vec3& velocity, JPH::Vec3& pivot) const {
            constexpr float Near = 1.0f;       // m sous lui : il bascule encore s'il décolle un instant
            constexpr float Touch = 0.15f;     // m : il touche, il frotte
            constexpr float TipRate = JPH::JPH_PI / 3.0f; // 60 °/s, comme le stabilisateur d'atterrissage
            constexpr float Friction = 30.0f;  // m/s² : arrêté en 1 s à 30 m/s
            const JPH::Quat from = ToJoltRotation(rotation);
            float fraction = 1.0f;
            JPH::Vec3 normal;
            JPH::Vec3 contact;
            if (!CastShip(grid, self, shape, from, position, up * -Near, fraction, normal, &contact)) {
                return false;
            }
            if (fraction * Near < Touch && normal.Dot(up) > 0.5f) { // plus raide que 60° : une paroi, il y glisse
                const float speed = velocity.Length();
                velocity = speed > Friction * delta ? velocity * (1.0f - Friction * delta / speed) : JPH::Vec3::sZero();
            }
            // Pente du sol là où il se posera : cherchée comme s'il était déjà droit, d'assez haut pour que le côté
            // amont ne parte pas de sous la montagne.
            const JPH::Vec3 extent = shape.GetLocalBounds().GetExtent();
            JPH::Vec3 target;
            if (!FindGroundSlope(grid, self, shape, Upright(from, up), position, 2.0f * extent.Length(), target, extent.Length())
                || target.Dot(up) < 0.5f) {
                target = up;
            }
            const JPH::Vec3 top = from.RotateAxisY();
            const float angle = std::acos(std::clamp(top.Dot(target), -1.0f, 1.0f));
            if (angle < 1.0e-3f) {
                return false;
            }
            // Sur le dos : par le côté.
            const JPH::Vec3 axis = top.Cross(target).NormalizedOr(from.RotateAxisZ());
            const JPH::Quat step = JPH::Quat::sRotation(axis, std::min(angle, TipRate * delta));
            const JPH::Quat tipped = (step * from).Normalized();
            // Le point du vaisseau qui touche, avant la descente de l'essai.
            const JPH::Vec3 point = contact + up * (fraction * Near);
            pivot = point - step * point;
            const float before = Penetration(grid, self, shape, from, position);
            const float after = Penetration(grid, self, shape, tipped, position + pivot);
            if (after > before) {
                pivot += normal * (after - before + 0.001f);
            }
            rotation = FromJolt(tipped);
            return true;
        }

        // Mouvement des vaisseaux (ShipComponent::velocity, angularVelocity), dans leurs propres axes. Un vaisseau à la
        // racine bute sur le décor immobile du monde et sur les autres vaisseaux (ShipFilter : une station, un
        // chasseur) : il s'arrête contre le sol ou un mur et glisse le long, et ne
        // tourne pas s'il devait s'y enfoncer. Posé (le décor sous son ventre, à moins de 5 cm), il ne tourne pas du tout.
        // Sans pilote (ShipComponent::fallsWithoutPilot), ses moteurs ne le portent plus : il tombe avec la gravité du
        // lieu, freiné par l'air, jusqu'à se poser. Dans le hangar d'une station, la gravité de son pont
        // (FindCarrierGravity) ; sinon, dans une scène à planètes, seulement près d'elles (leur gravité) : dans
        // l'espace, il reste où il est ; sans planète, avec la gravité du monde (sol plat).
        // Vaisseau garé à bord d'un autre (dans le hangar d'une station) qui en sort en vol, sans le pilote automatique :
        // hors de l'enveloppe de la station (et d'une marge), il la quitte. À la racine de la scène, à la même place dans
        // le monde, il retrouve les collisions et le warp, comme un personnage qui descend à terre. Sans cela, il
        // restait enfant de la station jusque dans l'espace, et le warp le croyait amarré.
        void LeaveCarriers(Scene& scene) {
            constexpr float Margin = 20.0f; // m autour de l'enveloppe : pas d'allers-retours au ras de la porte
            leavingShips.clear();
            for (const auto [entity, ship] : scene.GetRegistry().view<const ShipComponent>().each()) {
                if (scene.GetParent(entity) == NullEntity || ship.autopilot || ship.velocity == Math::Vector3f{}) {
                    continue; // à la racine, mené par le jeu (amarrage), ou immobile (garé, amarré)
                }
                const Entity carrier = scene.GetShip(entity); // le vaisseau qui le porte (pas lui-même)
                const JPH::Shape* hull = carrier != NullEntity ? GetShipShape(scene, carrier) : nullptr;
                if (!hull) {
                    continue;
                }
                const Math::Vector3f local = scene.GetWorldRotation(carrier).Conjugate().Rotate(
                    Math::Vector3f(Math::Delta(scene.GetWorldPosition(carrier), scene.GetWorldPosition(entity))));
                JPH::AABox bounds = hull->GetLocalBounds();
                bounds.ExpandBy(JPH::Vec3::sReplicate(Margin));
                if (!bounds.Contains(ToJolt(local))) {
                    leavingShips.push_back(entity);
                }
            }
            for (const Entity entity : leavingShips) {
                scene.SetParentKeepingWorld(entity, NullEntity);
            }
        }

        // L'inverse : un vaisseau de la racine posé dans le hangar d'une station, ou qui y tombe sans pilote, redevient son
        // enfant. À la racine, son « dehors » est le monde, où la gravité est celle de la planète, même à 200 km : le
        // pont n'était pas « en bas », et le personnage qui sortait du siège passait au travers.
        void BoardCarriers(Scene& scene) {
            for (const auto& [entity, carrier] : boardingShips) {
                scene.SetParentKeepingWorld(entity, carrier);
            }
            boardingShips.clear();
        }

        void MoveShips(Scene& scene, double deltaSeconds) {
            LeaveCarriers(scene);
            // Vaisseaux aux commandes d'un joueur, quel qu'il soit : ils ne tombent pas (quelques-uns, cherchés un par un).
            pilotedShips.clear();
            for (const auto [entity, character] : scene.GetRegistry().view<const CharacterComponent>().each()) {
                if (const Entity ship = character.player ? Ships::GetPilotedShip(scene, entity) : NullEntity; ship != NullEntity) {
                    pilotedShips.push_back(ship);
                }
            }
            // Lu dans la scène, pas dans le sol des planètes : au premier pas, il ne connaît pas encore les planètes.
            const auto planets = scene.GetRegistry().view<const PlanetComponent>();
            const bool hasPlanets = planets.begin() != planets.end();
            for (const auto [entity, ship] : scene.GetRegistry().view<ShipComponent>().each()) {
                TransformComponent& transform = scene.Get<TransformComponent>(entity);
                const Entity parent = scene.GetParent(entity);
                const bool root = parent == NullEntity;
                const bool piloted = std::ranges::contains(pilotedShips, entity);
                // Garé dans le hangar d'une station (son enfant), il bute sur le décor de celle-ci, dans le monde
                // physique de la station : posé sur le pont, il ne tourne plus quand on s'assoit aux commandes (il
                // tournait sur place, et vu du cockpit la station semblait s'incliner). Sauf mené par le pilote
                // automatique, qui le pose lui-même sur son quai.
                const Math::WorldPosition place = scene.GetWorldPosition(entity);
                const Grid* grid = root ? &RegionAt(place) : nullptr;
                if (!root) {
                    const auto found = std::ranges::find(grids, parent, [](const std::unique_ptr<Grid>& candidate) { return candidate->frame; });
                    grid = found != grids.end() && !ship.autopilot ? found->get() : nullptr;
                }
                // En warp, il file sans collision (des milliers de km par image : le warp du jeu le tient loin des planètes).
                const JPH::Shape* shape = grid && !ship.passThrough ? GetShipShape(scene, entity) : nullptr;
                // Sans forme de collision, rien ne l'arrêterait : il ne tombe pas. Le pilote automatique le tient.
                const bool falls = shape && ship.fallsWithoutPilot && !piloted && !ship.autopilot;
                // Immobile, sans pilote ni chute : rien à tester, il garde son état (posé ou non). Une station ne
                // cherche plus son sol à chaque image : son enveloppe englobe le hangar, et un chasseur racine garé
                // dedans lui faisait tester ses 19 000 triangles un par un (26 ms par image et par chasseur).
                const bool resting = !falls && !piloted && !ship.autopilot;
                // Posé à bord d'une station (sur le pont, ou amarré : Docking le dit posé), sans pilote : le décor du
                // hangar ne bouge pas, rien à retester. Amarré à son quai, il ne tombe pas non plus sur le pont.
                const bool parkedAboard = !root && ship.grounded && !piloted && !ship.autopilot;
                if ((!shape || resting || parkedAboard) && ship.velocity == Math::Vector3f{} && ship.angularVelocity == Math::Vector3f{}) {
                    continue;
                }
                ship.grounded = false;
                JPH::Vec3 lift = JPH::Vec3::sZero();
                // Sa place dans le repère de son monde physique : autour de l'ancre, ou dans celui de la station
                // (les corps n'y voient que son échelle).
                const JPH::Vec3 scale = grid ? ToJolt(grid->frameScale) : JPH::Vec3::sOne();
                const JPH::RVec3 origin = !shape ? JPH::RVec3::sZero()
                                         : root ? ToJolt(Math::Delta(grid->region->anchor, place))
                                                : JPH::RVec3(transform.position.x * scale.GetX(), transform.position.y * scale.GetY(),
                                                             transform.position.z * scale.GetZ());
                if (shape) {
                    const JPH::RVec3 start = origin;
                    const JPH::Vec3 up = ToJolt(transform.rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f}));
                    float fraction = 1.0f;
                    JPH::Vec3 normal;
                    // Stabilisateur d'atterrissage : à moins de 4 m d'un sol (pente < 60°) et lent sur le plan (moins
                    // de 10 m/s), le vaisseau se remet parallèle au sol, à 60 °/s au plus, sans toucher à son cap.
                    const float flatSpeed = std::hypot(ship.velocity.x, ship.velocity.z);
                    const bool leveling = flatSpeed < 10.0f && FindGroundSlope(*grid, entity, *shape, ToJoltRotation(transform.rotation), start, 4.0f, normal)
                                          && normal.Dot(up) > 0.5f;
                    if (leveling) {
                        const JPH::Vec3 axis = up.Cross(normal);
                        const float angle = std::asin(std::min(1.0f, axis.Length()));
                        if (angle > 1.0e-3f) {
                            constexpr float LevelRate = JPH::JPH_PI / 3.0f; // 60 °/s
                            const float step = std::min(angle, LevelRate * static_cast<float>(deltaSeconds));
                            const Math::Quaternionf level = Math::Quaternionf::FromAxisAngle(FromJolt(axis), step);
                            const Math::Quaternionf leveled = Math::Normalize(level * transform.rotation);
                            // Posé sur une aile, il se redresse en s'appuyant dessus : il remonte de ce qu'il
                            // s'enfoncerait (le train touche le sol au lieu de passer dessous).
                            const float before = Penetration(*grid, entity, *shape, ToJoltRotation(transform.rotation), start);
                            const float after = Penetration(*grid, entity, *shape, ToJoltRotation(leveled), start);
                            if (after > before) {
                                lift = normal * (after - before + 0.001f);
                            }
                            transform.rotation = leveled;
                        }
                    }
                    // Posé : obstacle à moins de 15 cm vers son bas (sur un sol bosselé, le stabilisateur le soulève de
                    // quelques centimètres en le remettant à plat), face tournée vers son haut (pente < 45°). Il ne
                    // tourne plus de lui-même (le stabilisateur, si : il se met à plat sur ses roues).
                    const JPH::Vec3 down = ToJolt(transform.rotation.Rotate(Math::Vector3f{0.0f, -1.0f, 0.0f}));
                    ship.grounded = CastShip(*grid, entity, *shape, ToJoltRotation(transform.rotation), start, down * 0.15f, fraction, normal)
                                    && normal.Dot(-down) > 0.7f;
                    const float delta = static_cast<float>(deltaSeconds);
                    JPH::Vec3 gravity = JPH::Vec3::sZero();
                    bool tipping = false;
                    const Entity carrier = root && !ship.autopilot && (falls || ship.grounded) ? FindCarrierGravity(scene, entity, place, gravity)
                                                                                              : NullEntity;
                    if (carrier != NullEntity && IsAboveDeck(*grid, entity, carrier, start, gravity)) {
                        boardingShips.emplace_back(entity, carrier);
                    }
                    if (falls) {
                        if (!root) {
                            gravity = grid->system->GetGravity(); // dans un hangar : celle du pont
                        } else if (carrier == NullEntity) {
                            gravity = hasPlanets ? ToJolt(grid->region->ground.GetGravity({start.GetX(), start.GetY(), start.GetZ()}, Math::Vector3f{}))
                                                 : grid->system->GetGravity();
                        }
                        if (!leveling && gravity.LengthSq() > 1.0e-6f) {
                            JPH::Vec3 velocity = ToJolt(transform.rotation.Rotate(ship.velocity));
                            tipping = TipOver(*grid, entity, *shape, start, UpFrom(gravity), delta, transform.rotation, velocity, lift);
                            ship.velocity = transform.rotation.Conjugate().Rotate(FromJolt(velocity));
                            ship.grounded = ship.grounded && !tipping;
                        }
                    }
                    if (ship.grounded) {
                        ship.angularVelocity = {};
                        if (falls) {
                            // Posé sans pilote : freins serrés. Il ne glisse pas sur une pente avec la vitesse de sa
                            // chute (sans frottement, il partirait à l'infini). Et il descend sur le sol (1 mm près) :
                            // sinon il restait en l'air de ce qui le séparait du sol à cette image (jusqu'à 15 cm).
                            ship.velocity = {};
                            lift += down * std::max(0.0f, 0.15f * fraction - 0.001f);
                        }
                    } else if (falls) {
                        JPH::Vec3 velocity = ToJolt(transform.rotation.Rotate(ship.velocity)) + gravity * delta;
                        if (const float air = AirAt(*grid, start); air > 0.0f) {
                            velocity /= 1.0f + airDrag * air * velocity.Length() * delta;
                        }
                        ship.velocity = transform.rotation.Conjugate().Rotate(FromJolt(velocity));
                    }
                }
                const Math::Quaternionf previousRotation = transform.rotation;
                constexpr float RadiansPerDegree = JPH::JPH_PI / 180.0f;
                const float speed = Math::Length(ship.angularVelocity) * RadiansPerDegree;
                if (speed > 0.0f) {
                    const Math::Quaternionf turn = Math::Quaternionf::FromAxisAngle(ship.angularVelocity, speed * static_cast<float>(deltaSeconds));
                    transform.rotation = Math::Normalize(transform.rotation * turn);
                }
                Math::Vector3d move = Math::Vector3d(transform.rotation.Rotate(ship.velocity)) * deltaSeconds;
                move += Math::Vector3d(FromJolt(lift));
                if (shape) {
                    const JPH::RVec3 start = origin;
                    if (speed > 0.0f) {
                        // Une rotation qui l'enfoncerait dans le décor (nez contre le sol) est refusée.
                        const float before = Penetration(*grid, entity, *shape, ToJoltRotation(previousRotation), start);
                        const float after = Penetration(*grid, entity, *shape, ToJoltRotation(transform.rotation), start);
                        if (after > before + 0.01f) {
                            transform.rotation = previousRotation;
                            move = Math::Vector3d(transform.rotation.Rotate(ship.velocity)) * deltaSeconds + Math::Vector3d(FromJolt(lift));
                        }
                    }
                    const JPH::Quat rotation = ToJoltRotation(transform.rotation);
                    JPH::RVec3 position = start;
                    JPH::Vec3 motion = ToJoltMotion(move);
                    // Deux passes : jusqu'à l'obstacle, puis le reste du trajet le long de sa surface.
                    for (int pass = 0; pass < 2 && motion.LengthSq() > 1.0e-12f; ++pass) {
                        float fraction = 1.0f;
                        JPH::Vec3 normal;
                        if (!CastShip(*grid, entity, *shape, rotation, position, motion, fraction, normal)) {
                            position += motion;
                            break;
                        }
                        // Arrêté un peu avant le contact (1 mm), pour ne pas s'y coller.
                        const float length = motion.Length();
                        position += motion * std::max(0.0f, fraction - 0.001f / length);
                        motion *= 1.0f - fraction;
                        motion -= normal * std::min(0.0f, motion.Dot(normal));
                        // Sa vitesse aussi perd ce qui allait dans l'obstacle (posé, il ne « pousse » plus le sol).
                        const JPH::Vec3 velocity = ToJolt(transform.rotation.Rotate(ship.velocity));
                        const JPH::Vec3 slid = velocity - normal * std::min(0.0f, velocity.Dot(normal));
                        ship.velocity = transform.rotation.Conjugate().Rotate(FromJolt(slid));
                        // Et sa vitesse de croisière ce qui reste vers l'avant : contre le sol, il ne pousse plus.
                        ship.cruiseSpeed = std::min(ship.cruiseSpeed, std::max(-ship.velocity.z, 0.0f));
                    }
                    const JPH::RVec3 moved = position - start;
                    move = {moved.GetX(), moved.GetY(), moved.GetZ()};
                }
                if (!root) {
                    // Dans l'espace de son parent (vaisseau dans un vaisseau), sans l'échelle de son monde physique.
                    transform.position += shape ? Math::Vector3d{move.x / scale.GetX(), move.y / scale.GetY(), move.z / scale.GetZ()} : move;
                    continue;
                }
                // Racine : son secteur change quand il en franchit la limite.
                const SectorComponent* sector = scene.TryGet<SectorComponent>(entity);
                Math::WorldPosition world{sector ? sector->sector : Math::Vector3i64{}, transform.position};
                world += move;
                transform.position = world.offset;
                if (world.sector != Math::Vector3i64{}) {
                    scene.Add<SectorComponent>(entity, world.sector);
                } else if (sector) {
                    scene.Remove<SectorComponent>(entity);
                }
            }
            BoardCarriers(scene);
        }

        void CreateBody(const Scene& scene, Grid& grid, Entity entity, const ColliderComponent& collider,
                        const RelativeTransform& transform) {
            // Coque d'un vaisseau : elle bouge avec lui, les objets de son parent s'y cognent.
            const bool hull = scene.TryGet<ShipComponent>(entity) != nullptr;
            bool simulated = collider.simulatePhysics && !hull && !collider.cameraOnly;
            if (simulated && scene.GetParent(entity) != grid.frame) {
                // La physique réécrirait la position locale comme si elle était celle de son repère.
                if (!warnedChild) {
                    Log::Warning("un objet simulé doit être une racine de la hiérarchie ou un enfant direct d'un vaisseau : "
                                 "« {} » est traité comme immobile", scene.Get<NameComponent>(entity).name);
                    warnedChild = true;
                }
                simulated = false;
            }
            const JPH::Shape* mesh = nullptr;
            if (collider.shape == ColliderShape::Mesh) {
                // Jolt ne simule pas un maillage (ni masse ni volume) : décor immobile ou coque.
                if (simulated && !warnedMeshSimulated) {
                    Log::Warning("« {} » : une collision en maillage ne peut pas être simulée, elle reste immobile",
                                 scene.Get<NameComponent>(entity).name);
                    warnedMeshSimulated = true;
                }
                simulated = false;
                const CollisionMesh* found = FindMesh(scene, entity, collider);
                mesh = found ? found->shape.GetPtr() : nullptr;
                if (!mesh) {
                    grid.bodies.emplace(entity, JPH::BodyID{}); // pas de nouvel essai à chaque image
                    return;
                }
            }
            const JPH::RefConst<JPH::Shape> shape = CreateShape(collider, transform.scale, simulated, mesh);
            if (!shape) {
                grid.bodies.emplace(entity, JPH::BodyID{}); // pas de nouvel essai à chaque image
                return;
            }
            const bool movable = collider.movable && !simulated && !collider.cameraOnly;
            const JPH::EMotionType motion = hull || movable ? JPH::EMotionType::Kinematic
                                          : simulated ? JPH::EMotionType::Dynamic
                                                      : JPH::EMotionType::Static;
            const bool moving = motion != JPH::EMotionType::Static;
            JPH::BodyCreationSettings settings(shape, ToJolt(transform.position), ToJoltRotation(transform.rotation),
                                               motion, collider.cameraOnly ? Layers::CameraOnly
                                                       : moving           ? Layers::Moving
                                                                          : Layers::NonMoving);
            settings.mUserData = static_cast<JPH::uint64>(entt::to_integral(entity));
            settings.mFriction = collider.friction;
            settings.mRestitution = collider.restitution;
            settings.mGravityFactor = collider.gravityFactor;
            if (simulated && collider.mass > 0.0f) {
                settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                settings.mMassPropertiesOverride.mMass = collider.mass;
            } else if ((hull || movable) && mesh) {
                // Coque ou pièce mobile en maillage : ni masse ni volume, mais Jolt en exige une pour un corps qui bouge (jamais
                // utilisée : rien ne pousse un corps cinématique).
                settings.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
                settings.mMassPropertiesOverride.mMass = 1.0f;
                settings.mMassPropertiesOverride.mInertia = JPH::Mat44::sIdentity();
            }
            const JPH::BodyID id = grid.system->GetBodyInterface().CreateAndAddBody(
                settings, moving ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
            grid.bodies.emplace(entity, id);
            if (const auto carried = carriedVelocity.find(entity); carried != carriedVelocity.end() && simulated && grid.region) {
                grid.system->GetBodyInterface().SetLinearAndAngularVelocity(id, carried->second.first, carried->second.second);
            }
        }

        // Maillage de collision d'une entité : son fichier, ou à défaut celui de son modèle. Lu une fois par fichier.
        const CollisionMesh* FindMesh(const Scene& scene, Entity entity, const ColliderComponent& collider) {
            std::string_view relative = collider.mesh;
            if (relative.empty()) {
                if (const auto* model = scene.TryGet<ModelComponent>(entity)) {
                    relative = model->model;
                }
            }
            const CollisionMesh* mesh = relative.empty() ? nullptr : shared.FindMesh(relative);
            if (!mesh) {
                Log::Warning("« {} » : collision en maillage sans fichier (ni maillage, ni modèle 3D)",
                             scene.Get<NameComponent>(entity).name);
            }
            return mesh;
        }

        void CreateCharacter(Grid& grid, Entity entity, const CharacterComponent& component, const RelativeTransform& transform) {
            const float radius = std::max(component.radius, 0.05f);
            const float halfCylinder = std::max(component.height * 0.5f - radius, 0.01f);
            // Capsule posée sur l'origine de l'entité : ses pieds.
            const JPH::RefConst<JPH::Shape> shape = JPH::RotatedTranslatedShapeSettings(
                JPH::Vec3(0.0f, halfCylinder + radius, 0.0f), JPH::Quat::sIdentity(), new JPH::CapsuleShape(halfCylinder, radius)).Create().Get();

            JPH::Ref<JPH::CharacterVirtualSettings> settings = new JPH::CharacterVirtualSettings();
            settings->mShape = shape;
            settings->mMaxSlopeAngle = JPH::DegreesToRadians(50.0f);
            // Seuls les contacts sous le centre de la sphère du bas comptent comme sol.
            settings->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -radius);
            // Corps interne : les objets dynamiques et les rayons voient le personnage. Un peu plus mince que la
            // capsule (comme l'exemple de Jolt) : il est téléporté à chaque pas, et s'il touchait ce que la capsule
            // touche, il éjecterait les caisses en les repoussant.
            constexpr float InnerFraction = 0.9f;
            settings->mInnerBodyShape = JPH::RotatedTranslatedShapeSettings(
                JPH::Vec3(0.0f, halfCylinder + radius, 0.0f), JPH::Quat::sIdentity(),
                new JPH::CapsuleShape(halfCylinder + radius * (1.0f - InnerFraction), radius * InnerFraction)).Create().Get();
            settings->mInnerBodyLayer = Layers::Moving;

            Character character;
            // Seul le cap compte : un personnage reste debout (sur une planète, vers le haut de l'endroit).
            const JPH::RVec3 position(ToJolt(transform.position));
            const JPH::Vec3 forward = ToJolt(transform.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f}));
            character.character = new JPH::CharacterVirtual(settings, position, Facing(forward, UpFrom(GravityAt(grid, position))),
                                                            static_cast<JPH::uint64>(entt::to_integral(entity)), grid.system.get());
            if (const auto carried = carriedWalk.find(entity); carried != carriedWalk.end()) {
                character.walk = carried->second;
            }
            if (const auto carried = carriedVelocity.find(entity); carried != carriedVelocity.end()) {
                character.character->SetLinearVelocity(carried->second.first);
            }
            grid.characters.emplace(entity, std::move(character));
        }

        // Jolt ne réveille pas les corps endormis quand la gravité change : une caisse posée en apesanteur y resterait.
        static void SetGridGravity(Grid& grid, JPH::Vec3Arg gravity) {
            if (grid.system->GetGravity() == gravity) {
                return;
            }
            grid.system->SetGravity(gravity);
            JPH::BodyInterface& bodyInterface = grid.system->GetBodyInterface();
            for (const auto& [entity, id] : grid.bodies) {
                if (!id.IsInvalid() && bodyInterface.GetMotionType(id) == JPH::EMotionType::Dynamic) {
                    bodyInterface.ActivateBody(id);
                }
            }
        }

        // Vaisseaux apparus ou disparus, repère de chacun pour cette mise à jour.
        void SynchronizeGrids(const Scene& scene) {
            std::erase_if(grids, [&](const std::unique_ptr<Grid>& grid) {
                if (grid->frame == NullEntity || (scene.IsValid(grid->frame) && scene.TryGet<ShipComponent>(grid->frame))) {
                    return false;
                }
                DestroyGrid(*grid);
                return true;
            });
            for (const auto [entity, ship] : scene.GetRegistry().view<const ShipComponent>().each()) {
                Grid* grid = FindGrid(entity);
                if (!grid) {
                    grids.push_back(CreateGrid(entity));
                    grid = grids.back().get();
                }
                if (const RelativeTransform* transform = FindTransform(entity)) {
                    grid->framePosition = transform->position;
                    grid->frameRotation = transform->rotation;
                    grid->frameScale = transform->scale;
                }
                SetGridGravity(*grid, JPH::Vec3(0.0f, -ship.gravity, 0.0f)); // le sol du pont
            }
            // Réglages du monde : le premier trouvé. Sans lui, la gravité reste celle donnée par SetGravity.
            const auto worlds = scene.GetRegistry().view<const WorldComponent>();
            if (worlds.begin() != worlds.end()) {
                const WorldComponent& world = worlds.get<const WorldComponent>(*worlds.begin());
                for (const std::unique_ptr<Grid>& grid : grids) {
                    if (grid->region) {
                        SetGridGravity(*grid, JPH::Vec3(0.0f, -std::max(world.gravity, 0.0f), 0.0f));
                    }
                }
                worldAir = std::max(world.air, 0.0f);
                airDrag = DragFor(world.terminalSpeed);
            } else {
                worldAir = 0.0f;
                airDrag = DragFor(WorldComponent{}.terminalSpeed);
            }
        }

        // Collisions coupées ou remises par le jeu : l'enveloppe de leur vaisseau est à recalculer.
        void SynchronizeDisabled(const Scene& scene) {
            std::erase_if(disabledColliders, [&](Entity entity) {
                if (!scene.IsValid(entity)) {
                    return true;
                }
                const auto* collider = scene.TryGet<ColliderComponent>(entity);
                if (collider && !collider->enabled) {
                    return false;
                }
                if (!collider || !collider->movable) { // une pièce mobile n'est pas dans l'enveloppe
                    shipShapes.erase(scene.GetShip(entity));
                }
                return true;
            });
            for (const auto [entity, collider] : scene.GetRegistry().view<const ColliderComponent>().each()) {
                if (!collider.enabled && disabledColliders.insert(entity).second && !collider.movable) {
                    shipShapes.erase(scene.GetShip(entity));
                }
            }
        }

        // Nouvelles entités, entités détruites, composants ajoutés ou retirés, entités passées d'un repère à l'autre.
        void Synchronize(Scene& scene) {
            SynchronizeGrids(scene);
            SynchronizeDisabled(scene);
            for (const std::unique_ptr<Grid>& grid : grids) {
                JPH::BodyInterface& bodyInterface = grid->system->GetBodyInterface();
                std::erase_if(grid->bodies, [&](const auto& entry) {
                    const auto [entity, id] = entry;
                    const auto* collider = scene.IsValid(entity) ? scene.TryGet<ColliderComponent>(entity) : nullptr;
                    if (collider && collider->enabled && !scene.TryGet<CharacterComponent>(entity)
                        && FindHolder(scene, entity) == grid.get()) {
                        return false;
                    }
                    if (!id.IsInvalid()) {
                        if (grid->region && bodyInterface.GetMotionType(id) == JPH::EMotionType::Dynamic) {
                            carriedVelocity[entity] = {bodyInterface.GetLinearVelocity(id), bodyInterface.GetAngularVelocity(id)};
                        }
                        bodyInterface.RemoveBody(id);
                        bodyInterface.DestroyBody(id);
                    }
                    return true;
                });
                std::erase_if(grid->characters, [&](const auto& entry) {
                    const auto& [entity, character] = entry;
                    if (!scene.IsValid(entity) || !scene.TryGet<CharacterComponent>(entity) || scene.GetParent(entity) != grid->frame) {
                        return true;
                    }
                    if (!grid->region || FindHolder(scene, entity) == grid.get()) {
                        return false;
                    }
                    carriedWalk[entity] = character.walk; // passe dans une autre région : même repère, même élan
                    carriedVelocity[entity] = {character.character->GetLinearVelocity(), JPH::Vec3::sZero()};
                    return true;
                });
            }

            entt::registry& registry = scene.GetRegistry();
            player = NullEntity;
            for (const auto [entity, component] : registry.view<const CharacterComponent>().each()) {
                if (component.player && player == NullEntity) {
                    player = entity;
                }
                // Racine, ou enfant direct d'un vaisseau : sinon il suivrait deux maîtres (ignoré).
                const Entity frame = scene.GetShip(entity);
                if (scene.GetParent(entity) != frame) {
                    continue;
                }
                Grid* grid = FindHolder(scene, entity);
                const RelativeTransform* transform = FindTransform(entity);
                if (grid && transform && !grid->characters.contains(entity)) {
                    CreateCharacter(*grid, entity, component, grid->InFrame(*transform));
                }
            }
            for (const auto [entity, collider] : registry.view<const ColliderComponent>().each()) {
                if (!collider.enabled || registry.all_of<CharacterComponent>(entity)) {
                    continue;
                }
                Grid* grid = FindHolder(scene, entity);
                const RelativeTransform* transform = FindTransform(entity);
                if (grid && transform && !grid->bodies.contains(entity)) {
                    CreateBody(scene, *grid, entity, collider, grid->InFrame(*transform));
                }
            }
            carriedWalk.clear();
            carriedVelocity.clear();
            SynchronizeMirrors(scene);
            RemoveRetiredRegions();
        }

        // Monde où vit le vaisseau d'un monde de vaisseau (celui de la scène, ou d'un vaisseau plus grand).
        Grid* FindOuterGrid(const Scene& scene, const Grid& grid) {
            return grid.frame == NullEntity ? nullptr : FindHolder(scene, grid.frame);
        }

        // Décor du bord, immobile ou déplacé par le jeu (ColliderComponent::movable) ; ni caisse, ni vaisseau à quai.
        static bool IsDecor(const Scene& scene, const JPH::BodyInterface& bodies, Entity entity, JPH::BodyID id) {
            const JPH::EMotionType motion = bodies.GetMotionType(id);
            return motion == JPH::EMotionType::Static
                   || (motion == JPH::EMotionType::Kinematic && !scene.TryGet<ShipComponent>(entity));
        }

        // Copies, dans le monde qui l'entoure, des décors de chaque vaisseau : sans elles, on traverserait
        // le vaisseau du dehors et on ne pourrait pas monter à bord.
        void SynchronizeMirrors(const Scene& scene) {
            for (const std::unique_ptr<Grid>& outer : grids) {
                JPH::BodyInterface& outerBodies = outer->system->GetBodyInterface();
                std::erase_if(outer->mirrors, [&](const auto& entry) {
                    const auto [entity, id] = entry;
                    // Gardée tant que l'original existe, dans un vaisseau qui vit dans ce monde.
                    if (scene.IsValid(entity)) {
                        const Grid* inner = FindHolder(scene, entity);
                        if (inner && FindOuterGrid(scene, *inner) == outer.get()) {
                            const auto source = inner->bodies.find(entity);
                            if (source != inner->bodies.end() && !source->second.IsInvalid()) {
                                return false;
                            }
                        }
                    }
                    outerBodies.RemoveBody(id);
                    outerBodies.DestroyBody(id);
                    return true;
                });
            }
            for (const std::unique_ptr<Grid>& inner : grids) {
                Grid* outer = FindOuterGrid(scene, *inner);
                if (!outer) {
                    continue;
                }
                const JPH::BodyInterface& innerBodies = inner->system->GetBodyInterface();
                for (const auto& [entity, id] : inner->bodies) {
                    if (id.IsInvalid() || outer->mirrors.contains(entity)
                        || !IsDecor(scene, innerBodies, entity, id)
                        || innerBodies.GetObjectLayer(id) == Layers::CameraOnly) {
                        continue; // caisses (dans le vaisseau seulement), verrière (caméra seulement)
                    }
                    const RelativeTransform* transform = FindTransform(entity);
                    if (!transform) {
                        continue;
                    }
                    const RelativeTransform target = outer->InFrame(*transform);
                    JPH::BodyCreationSettings settings(innerBodies.GetShape(id), ToJolt(target.position),
                                                       ToJoltRotation(target.rotation), JPH::EMotionType::Kinematic,
                                                       Layers::Moving);
                    settings.mUserData = static_cast<JPH::uint64>(entt::to_integral(inner->frame));
                    settings.mFriction = innerBodies.GetFriction(id);
                    // Un maillage n'a ni masse ni volume : Jolt en exige une pour un corps qui bouge, jamais utilisée
                    // (cinématique : rien ne le pousse).
                    settings.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
                    settings.mMassPropertiesOverride.mMass = 1.0f;
                    settings.mMassPropertiesOverride.mInertia = JPH::Mat44::sIdentity();
                    outer->mirrors.emplace(entity, outer->system->GetBodyInterface().CreateAndAddBody(settings, JPH::EActivation::Activate));
                }
            }
        }

        // Coques des vaisseaux et pièces mobiles : amenées là où elles sont maintenant dans la scène, en steps pas (vitesse comprise : ce qui
        // les touche est poussé, un personnage posé dessus est emporté).
        void MoveHulls(const Scene& scene, int steps) {
            for (const std::unique_ptr<Grid>& grid : grids) {
                JPH::BodyInterface& bodyInterface = grid->system->GetBodyInterface();
                for (const auto& [entity, id] : grid->bodies) {
                    if (id.IsInvalid() || bodyInterface.GetMotionType(id) != JPH::EMotionType::Kinematic) {
                        continue;
                    }
                    if (const RelativeTransform* transform = FindTransform(entity)) {
                        const RelativeTransform target = grid->InFrame(*transform);
                        bodyInterface.MoveKinematic(id, ToJolt(target.position), ToJoltRotation(target.rotation),
                                                    StepSeconds * static_cast<float>(steps));
                    }
                }
                for (const auto& [entity, id] : grid->mirrors) {
                    if (const RelativeTransform* transform = FindTransform(entity)) {
                        const RelativeTransform target = grid->InFrame(*transform);
                        bodyInterface.MoveKinematic(id, ToJolt(target.position), ToJoltRotation(target.rotation),
                                                    StepSeconds * static_cast<float>(steps));
                    }
                }
            }
        }

        // Point d'un monde (dans son repère) ramené dans celui d'un autre.
        static Math::Vector3d Convert(const Grid& from, const Grid& to, JPH::RVec3Arg point) {
            Math::Vector3d position{point.GetX(), point.GetY(), point.GetZ()};
            position = from.framePosition
                     + (from.frame != NullEntity ? Math::Vector3d(from.frameRotation.Rotate(Math::Vector3f(position))) : position);
            return to.InFrame({NullEntity, position, {}, {1.0f, 1.0f, 1.0f}}).position;
        }

        // Premier obstacle du monde `to` sur ce segment (dans son repère), hors personnages et vaisseau `ignored` :
        // fraction du segment, ou rien.
        std::optional<float> CastOutside(const Grid& to, const Math::Vector3d& from, const Math::Vector3f& segment, Entity ignored) const {
            class Filter final : public JPH::BodyFilter {
                public:
                Filter(const Grid& grid, Entity ignored) : m_grid(grid), m_ignored(ignored) {}
                bool ShouldCollideLocked(const JPH::Body& body) const override {
                    const auto entity = static_cast<Entity>(static_cast<entt::id_type>(body.GetUserData()));
                    return entity != m_ignored && !m_grid.characters.contains(entity);
                }

                private:
                const Grid& m_grid;
                Entity m_ignored;
            };
            const Filter filter(to, ignored);
            const JPH::RRayCast ray(ToJolt(from), ToJolt(segment));
            JPH::RayCastResult hit;
            if (!to.system->GetNarrowPhaseQuery().CastRay(ray, hit, to.system->GetDefaultBroadPhaseLayerFilter(Layers::Moving),
                                                          to.system->GetDefaultLayerFilter(Layers::Moving), filter)) {
                return std::nullopt;
            }
            return hit.mFraction;
        }

        // Un sol sous ces pieds (point du monde `to`, dans son repère), à moins de `below` mètres, qui n'est pas le
        // vaisseau `ignored`.
        bool HasGroundBelow(const Grid& to, const Math::Vector3d& feet, Entity ignored, float below) const {
            // Du genou (30 cm au-dessus des pieds) à `below` sous eux, vers le bas de ce monde.
            const Math::Vector3d up(FromJolt(UpFrom(GravityAt(to, ToJolt(feet)))));
            constexpr float Knee = 0.3f;
            return CastOutside(to, feet + up * static_cast<double>(Knee), Math::Vector3f(up * -static_cast<double>(Knee + below)), ignored)
                .has_value();
        }

        // Sortie d'un siège (pieds, dans le repère du vaisseau) remontée sur le sol du dehors quand il passe au-dessus :
        // le nez sur une butte, la place prévue pour un sol plat est sous le terrain, et le personnage tombait dans le
        // vide. `eye` : l'œil du siège, forcément à l'air libre, d'où l'on cherche ce sol.
        // Vaisseau très penché (planté sur le nez) : il va basculer sur ses roues (TipOver). La sortie est celle du
        // vaisseau déjà droit, posée au sol : sinon il se couchait sur le personnage et le coinçait sous son ventre.
        JPH::RVec3 AboveOutsideGround(const Scene& scene, const Grid& grid, JPH::RVec3Arg seat, JPH::RVec3Arg eye, JPH::RVec3Arg exit) {
            const Grid* outer = FindOuterGrid(scene, grid);
            // Sortie sur le plancher du vaisseau (cabine) : le dehors n'y change rien.
            constexpr double Floor = 0.3;
            const Math::Vector3d inside{exit.GetX(), exit.GetY() + Floor, exit.GetZ()};
            if (!outer || CastOutside(grid, inside, {0.0f, -static_cast<float>(2.0 * Floor), 0.0f}, NullEntity)) {
                return exit;
            }
            const Math::Vector3d from = Convert(grid, *outer, eye);
            Math::Vector3d feet = Convert(grid, *outer, exit);
            const JPH::Vec3 gravity = GravityAt(*outer, ToJolt(feet));
            const Math::Vector3d up(FromJolt(UpFrom(gravity)));
            const Math::Vector3f shipUp = outer->frameRotation.Conjugate().Rotate(grid.frameRotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f}));
            const bool tilted = gravity.LengthSq() > 1.0e-6f && Math::Dot(shipUp, Math::Vector3f(up)) < 0.77f; // plus de 40°
            if (tilted) {
                const Math::Vector3d base = Convert(grid, *outer, seat);
                feet = base + Math::Vector3d(Math::Quaternionf::FromTo(shipUp, Math::Vector3f(up)).Rotate(Math::Vector3f(feet - base)));
            }
            const double eyeHeight = std::max(Math::Dot(from - feet, up), 0.0);
            // A hauteur de l'œil d'abord : de plus haut, on finirait sur ce qui surplombe la sortie (passerelle d'un
            // hangar). De plus haut seulement si la butte cache la sortie depuis l'œil.
            constexpr double Rise = 10.0;
            for (const double rise : {0.0, Rise}) {
                const Math::Vector3d start = from + up * rise;
                const Math::Vector3d top = feet + up * (eyeHeight + rise);
                if ((rise > 0.0 && CastOutside(*outer, from, Math::Vector3f(up * rise), grid.frame))
                    || CastOutside(*outer, start, Math::Vector3f(top - start), grid.frame)) {
                    continue;
                }
                constexpr double Below = 20.0; // m : penché, le siège est haut, le sol est plus bas que la sortie
                const double drop = eyeHeight + rise + (tilted ? Below : 0.0);
                const std::optional<float> hit = CastOutside(*outer, top, Math::Vector3f(up * -drop), grid.frame);
                if (!hit) {
                    return exit; // le sol est plus bas : la sortie est à l'air libre
                }
                // Un peu au-dessus : ses pieds arrondis ne touchent pas une pente par leur milieu.
                constexpr double Margin = 0.05;
                const Math::Vector3d ground = top - up * (drop * static_cast<double>(*hit) - Margin);
                return ToJolt(Convert(*outer, grid, ToJolt(ground)));
            }
            return exit; // un mur entre le siège et la sortie
        }

        // Monde où un personnage doit passer, d'après ce qui le porte : monter sur le décor d'un vaisseau (sa copie
        // dans ce monde) le fait passer à bord ; en l'air à bord, avec le sol du dehors sous les pieds, il en sort.
        // Posé sur le vaisseau, il en sort aussi quand le sol du dehors arrive à ses pieds : ce sol (une planète)
        // n'existe pas dans le monde du vaisseau, et le bout d'une rampe enfoncé dedans l'emmènerait dessous, puis
        // dans la planète. Le même seuil pour monter à bord : pas d'allers-retours au pied de la rampe.
        // nullptr : il reste où il est.
        Grid* FindTransfer(const Scene& scene, const Grid& grid, const Character& character) {
            constexpr float AirReach = 0.3f;  // en l'air : le sol à moins de 30 cm sous les pieds
            constexpr float FootReach = 0.05f; // posé : le sol à leur hauteur
            const JPH::CharacterVirtual& body = *character.character;
            const auto state = body.GetGroundState();
            const float reach = state == JPH::CharacterVirtual::EGroundState::InAir ? AirReach : FootReach;
            if (Grid* outer = FindOuterGrid(scene, grid);
                outer && HasGroundBelow(*outer, Convert(grid, *outer, body.GetPosition()), grid.frame, reach)) {
                return outer;
            }
            if (state == JPH::CharacterVirtual::EGroundState::OnGround) {
                const auto ground = static_cast<Entity>(static_cast<entt::id_type>(body.GetGroundUserData()));
                if (ground != grid.frame && scene.IsValid(ground) && scene.TryGet<ShipComponent>(ground)
                    && scene.GetShip(ground) == grid.frame) {
                    const JPH::RVec3 feet = body.GetPosition();
                    const bool outside = HasGroundBelow(grid, {feet.GetX(), feet.GetY(), feet.GetZ()}, ground, FootReach);
                    return outside ? nullptr : FindGrid(ground);
                }
            }
            return nullptr;
        }

        // Personnages passés à bord d'un vaisseau ou sortis : ils changent de parent, à la même place dans le monde ;
        // leur corps change de monde à la prochaine mise à jour.
        void TransferCharacters(Scene& scene) {
            constexpr double Cooldown = 0.5; // secondes
            std::erase_if(transfers, [&](const auto& entry) { return time - entry.second >= Cooldown; });
            struct Move {
                Entity entity;
                const Grid* from;
                Grid* target;
            };
            std::vector<Move> moves;
            for (const std::unique_ptr<Grid>& grid : grids) {
                for (const auto& [entity, character] : grid->characters) {
                    const auto last = transfers.find(entity);
                    if (character.seat != NullEntity || (last != transfers.end() && time - last->second < Cooldown)) {
                        continue;
                    }
                    if (Grid* target = FindTransfer(scene, *grid, character)) {
                        moves.push_back({entity, grid.get(), target});
                    }
                }
            }
            for (const auto& [entity, from, target] : moves) {
                const Character& character = from->characters.at(entity);
                const JPH::CharacterVirtual& body = *character.character;
                const Math::Vector3d position = Convert(*from, *target, body.GetPosition());
                // Debout dans le nouveau repère, même cap dans le monde (les repères du monde sont l'identité).
                const Math::Quaternionf rotation = target->frameRotation.Conjugate() * from->frameRotation * FromJolt(body.GetRotation());
                const JPH::RVec3 feet(ToJolt(position));
                carriedWalk[entity] = ToJolt(target->frameRotation.Conjugate().Rotate(from->frameRotation.Rotate(FromJolt(character.walk))));
                scene.SetParent(entity, target->frame);
                Write(scene, *target, entity, feet, Upright(ToJoltRotation(rotation), UpFrom(GravityAt(*target, feet))));
                transfers[entity] = time;
            }
        }

        // Personnage sur un siège : posé dessus, face à son -z, sans physique (true). En se relevant, il est remis
        // debout devant le siège.
        bool Sit(const Scene& scene, const Grid& grid, Character& character, Entity seat, JPH::Vec3Arg up) {
            if (seat == NullEntity && character.seat == NullEntity) {
                return false; // debout, comme d'habitude
            }
            JPH::CharacterVirtual& body = *character.character;
            const Entity previous = std::exchange(character.seat, NullEntity);
            const RelativeTransform* found = FindTransform(seat != NullEntity ? seat : previous);
            if (!found) {
                return false; // pas de siège, ou siège disparu : il reste où il est
            }
            const RelativeTransform transform = grid.InFrame(*found);
            const Math::Vector3f forward = transform.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f});
            JPH::RVec3 position = ToJolt(transform.position);
            if (seat == NullEntity) {
                // Vient de se relever : à la sortie du siège, dans son repère.
                const auto* component = scene.IsValid(previous) ? scene.TryGet<SeatComponent>(previous) : nullptr;
                const SeatComponent settings = component ? *component : SeatComponent{};
                const JPH::RVec3 seatPlace = position;
                const JPH::RVec3 eye = position + ToJolt(transform.rotation.Rotate(settings.eye));
                position += ToJolt(transform.rotation.Rotate(settings.exit));
                body.SetPosition(AboveOutsideGround(scene, grid, seatPlace, eye, position));
                body.SetLinearVelocity(JPH::Vec3::sZero());
                return false;
            }
            // Le modèle regarde vers son +z : dans le sens du siège.
            body.SetPosition(position);
            body.SetRotation(Facing(ToJolt(forward), up));
            body.SetLinearVelocity(JPH::Vec3::sZero());
            character.groundSpeed = 0.0f;
            character.airTime = 0.0f;
            character.walk = JPH::Vec3::sZero();
            character.seat = seat;
            return true;
        }

        const CharacterInput* FindInput(Entity entity) const {
            for (const auto& [owner, input] : pendingInputs) {
                if (owner == entity) {
                    return &input;
                }
            }
            return nullptr;
        }

        void UpdateCharacters(Grid& grid, const Scene& scene, bool jumpStep) {
            JPH::PhysicsSystem& system = *grid.system;
            for (auto& [entity, character] : grid.characters) {
                const CharacterComponent& component = scene.Get<CharacterComponent>(entity);
                JPH::CharacterVirtual& body = *character.character;
                // Le bas de l'endroit : celui du monde, du vaisseau, ou le centre de la planète.
                const JPH::Vec3 gravity = GravityAt(grid, body.GetPosition());
                const JPH::Vec3 up = UpFrom(gravity);
                body.SetUp(up);
                if (Sit(scene, grid, character, component.seat, up)) {
                    continue;
                }
                JPH::Quat rotation = Upright(body.GetRotation(), up);
                body.UpdateGroundVelocity();

                JPH::Vec3 wanted = JPH::Vec3::sZero();
                bool jump = false;
                JPH::Vec3 face = JPH::Vec3::sZero();
                if (const CharacterInput* input = FindInput(entity)) {
                    // Commande dans le repère du monde, ramenée dans celui du vaisseau.
                    wanted = ToJolt(grid.frame == NullEntity ? input->move : grid.frameRotation.Conjugate().Rotate(input->move));
                    wanted -= up * wanted.Dot(up); // dans le plan du sol
                    if (wanted.LengthSq() > 1.0f) {
                        wanted = wanted.Normalized();
                    }
                    wanted *= input->run && component.canRun ? component.runSpeed * component.runFactor : component.walkSpeed;
                    jump = jumpStep && input->jump;
                    face = ToJolt(grid.frame == NullEntity ? input->face : grid.frameRotation.Conjugate().Rotate(input->face));
                    face -= up * face.Dot(up);
                }
                // La marche rejoint la commande à l'accélération voulue, pour démarrer comme pour s'arrêter : les pas
                // de l'animation suivent groundSpeed, ils restent ainsi en accord avec le chemin parcouru. Ramenée
                // dans le plan du sol, dont le haut tourne sur une planète.
                JPH::Vec3 walk = character.walk - up * character.walk.Dot(up);
                const JPH::Vec3 change = wanted - walk;
                const float reach = std::max(component.acceleration * component.accelerationFactor, 0.5f) * StepSeconds;
                const float distance = change.Length();
                walk = distance > reach ? walk + change * (reach / distance) : wanted;
                character.walk = walk;

                // Comme l'exemple CharacterVirtual de Jolt : au sol, on part de la vitesse du sol (plateforme qui
                // bouge) et on peut sauter ; en l'air, la vitesse verticale continue et la gravité s'ajoute.
                const JPH::Vec3 vertical = up * body.GetLinearVelocity().Dot(up);
                const JPH::Vec3 ground = body.GetGroundVelocity();
                JPH::Vec3 velocity;
                const bool onGround = body.GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround;
                if (onGround && (vertical - ground).Dot(up) < 0.1f) {
                    velocity = ground;
                    if (jump) {
                        velocity += up * (component.jumpSpeed * component.jumpFactor);
                    }
                } else if (const float air = AirAt(grid, body.GetPosition()); air > 0.0f) {
                    velocity = Brake(vertical, air); // la chute plafonne
                } else {
                    velocity = vertical;
                }
                // Sur une pente praticable, seule la part de la gravité qui plaque contre le sol compte : Jolt
                // projette la vitesse sur la pente, et la gravité entière l'y faisait glisser à chaque pas.
                JPH::Vec3 fall = gravity;
                if (onGround && !body.IsSlopeTooSteep(body.GetGroundNormal())) {
                    const JPH::Vec3 normal = body.GetGroundNormal();
                    fall = normal * gravity.Dot(normal);
                }
                velocity += fall * StepSeconds + walk; // la direction reste pilotable en l'air
                body.SetLinearVelocity(velocity);

                // Le personnage se tourne peu à peu vers où il marche (à l'arrêt, vers face), autour du haut de l'endroit.
                const JPH::Vec3 heading = wanted.LengthSq() > 1.0e-4f ? wanted : face;
                if (heading.LengthSq() > 1.0e-4f) {
                    const JPH::Vec3 forward = rotation.RotateAxisZ();
                    const JPH::Vec3 target = heading.Normalized();
                    const float difference = std::atan2(forward.Cross(target).Dot(up), forward.Dot(target));
                    constexpr float TurnSpeed = 12.0f; // rad/s
                    const float turn = std::clamp(difference, -TurnSpeed * StepSeconds, TurnSpeed * StepSeconds);
                    rotation = (JPH::Quat::sRotation(up, turn) * rotation).Normalized();
                }
                body.SetRotation(rotation);

                JPH::CharacterVirtual::ExtendedUpdateSettings update;
                update.mStickToFloorStepDown = -up * 0.5f;
                update.mWalkStairsStepUp = up * 0.4f;
                const JPH::RVec3 before = body.GetPosition();
                body.ExtendedUpdate(StepSeconds, gravity, update, system.GetDefaultBroadPhaseLayerFilter(Layers::Moving),
                                    system.GetDefaultLayerFilter(Layers::Moving), {}, {}, *shared.tempAllocator);

                // Vitesse des pas : le chemin vraiment parcouru (nulle contre un mur), par rapport au sol qui peut
                // bouger, dans le plan du sol ; nulle en l'air.
                if (body.GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround) {
                    const JPH::Vec3 moved = JPH::Vec3(body.GetPosition() - before) / StepSeconds - body.GetGroundVelocity();
                    character.groundSpeed = (moved - up * moved.Dot(up)).Length();
                    character.airTime = 0.0f;
                } else {
                    character.groundSpeed = 0.0f;
                    character.airTime += StepSeconds;
                }
            }
        }

        // Position d'une entité d'après la simulation : secteur et décalage pour une racine du monde, position locale
        // pour un enfant direct d'un vaisseau (dans son espace, à son échelle).
        void Write(Scene& scene, const Grid& grid, Entity entity, JPH::RVec3Arg position, JPH::QuatArg rotation) {
            TransformComponent& transform = scene.Get<TransformComponent>(entity);
            transform.rotation = FromJolt(rotation.Normalized());
            if (grid.frame != NullEntity) {
                const Math::Vector3f& scale = grid.frameScale;
                const auto unscale = [](double value, float factor) { return factor != 0.0f ? value / factor : 0.0; };
                transform.position = {unscale(position.GetX(), scale.x), unscale(position.GetY(), scale.y),
                                      unscale(position.GetZ(), scale.z)};
                return;
            }
            Math::WorldPosition world = grid.region->anchor;
            world += Math::Vector3d{position.GetX(), position.GetY(), position.GetZ()};
            transform.position = world.offset;
            if (world.sector != Math::Vector3i64{}) {
                scene.Add<SectorComponent>(entity, world.sector);
            } else if (scene.TryGet<SectorComponent>(entity)) {
                scene.Remove<SectorComponent>(entity);
            }
        }

        void WriteBack(Scene& scene, const Grid& grid) {
            JPH::BodyInterface& bodyInterface = grid.system->GetBodyInterface();
            for (const auto& [entity, id] : grid.bodies) {
                if (id.IsInvalid() || bodyInterface.GetMotionType(id) != JPH::EMotionType::Dynamic || !bodyInterface.IsActive(id)) {
                    continue; // immobile, coque (suit son vaisseau) ou endormi : n'a pas bougé de lui-même
                }
                JPH::RVec3 position;
                JPH::Quat rotation;
                bodyInterface.GetPositionAndRotation(id, position, rotation);
                Write(scene, grid, entity, position, rotation);
            }
            for (const auto& [entity, character] : grid.characters) {
                Write(scene, grid, entity, character.character->GetPosition(), character.character->GetRotation());
                CharacterComponent& component = scene.Get<CharacterComponent>(entity);
                component.groundSpeed = character.groundSpeed;
                component.airTime = character.airTime;
            }
        }

        // Tous les corps de la scène et l'enveloppe des vaisseaux, sans avancer la simulation.
        void Prepare(Scene& scene) {
            if (!anchored) {
                ChooseAnchor(scene);
                if (!anchored) {
                    return;
                }
            }
            UpdateRegions(scene);
            ComputeTransforms(scene);
            Synchronize(scene);
            for (const Entity entity : scene.GetRegistry().view<const ShipComponent>()) {
                if (scene.GetParent(entity) == NullEntity) {
                    GetShipShape(scene, entity); // vaisseau à la racine : il bute sur le décor (MoveShips)
                }
            }
            // Le sol des planètes autour de tout ce qui peut le toucher, sans attendre : rien ne tombe au travers.
            UpdateGround(scene, true);
        }

        void Update(Scene& scene, double deltaSeconds, std::span<const std::pair<Entity, CharacterInput>> inputs) {
            // Commandes de ce pas ; d'un appel sans pas de physique ne reste que le saut.
            for (auto& [entity, input] : pendingInputs) {
                input = {.jump = input.jump};
            }
            for (const auto& [entity, input] : inputs) {
                const auto found = std::ranges::find(pendingInputs, entity, &std::pair<Entity, CharacterInput>::first);
                if (found == pendingInputs.end()) {
                    pendingInputs.emplace_back(entity, input);
                } else {
                    found->second = {.move = input.move, .run = input.run, .jump = found->second.jump || input.jump};
                }
            }
            if (!anchored) {
                ChooseAnchor(scene);
                if (!anchored) {
                    return; // rien de physique dans la scène
                }
            }
            if (UpdateRegions(scene)) {
                // Région nouvelle, ou joueur déplacé d'un coup (d'une station à une planète) : le décor et le sol de là-bas
                // doivent exister avant que les vaisseaux bougent, sinon ils passent au travers.
                ComputeTransforms(scene);
                Synchronize(scene);
                UpdateGround(scene, true);
            }
            MoveShips(scene, deltaSeconds);
            ComputeTransforms(scene);
            Synchronize(scene);
            UpdateGround(scene, false);

            accumulator = std::min(accumulator + deltaSeconds, static_cast<double>(StepSeconds * MaxStepsPerUpdate));
            const int steps = static_cast<int>(accumulator / StepSeconds);
            if (steps == 0) {
                return;
            }
            accumulator -= steps * static_cast<double>(StepSeconds);
            MoveHulls(scene, steps);
            for (int step = 0; step < steps; ++step) {
                // Le saut au premier pas seulement : plusieurs pas dans une image (moins de 60 images/s) le
                // donneraient plusieurs fois, le personnage touchant encore le sol au deuxième.
                for (const std::unique_ptr<Grid>& grid : grids) {
                    UpdateCharacters(*grid, scene, step == 0);
                    ApplyOutsideForces(*grid);
                    JPH::JobSystem* jobs = grid->system->GetNumActiveBodies(JPH::EBodyType::RigidBody) < ParallelBodyCount
                                               ? static_cast<JPH::JobSystem*>(shared.serialJobs.get())
                                               : shared.jobSystem.get();
                    grid->system->Update(StepSeconds, 1, shared.tempAllocator.get(), jobs);
                }
            }
            pendingInputs.clear();
            time += steps * static_cast<double>(StepSeconds);
            for (const std::unique_ptr<Grid>& grid : grids) {
                WriteBack(scene, *grid);
            }
            TransferCharacters(scene);
        }
        // Recul libre d'une sphère (la caméra) : fraction de `sweep` parcourue avant de toucher, dans chaque monde.
        float CastSphere(const Scene& scene, Entity followed, const Math::WorldPosition& from, const Math::Vector3f& sweep,
                         float radius, Entity ignoredShip) const {
            if (!anchored) {
                return 1.0f;
            }
            // Coques des vaisseaux où se trouve le joueur : la caméra est dedans, elles ne l'arrêtent pas.
            std::unordered_set<Entity> aboard;
            for (Entity ship = scene.GetShip(followed); ship != NullEntity; ship = scene.GetShip(ship)) {
                aboard.insert(ship);
            }
            if (ignoredShip != NullEntity) {
                aboard.insert(ignoredShip); // sa coque, et les copies de son décor dans le monde extérieur
            }
            const Math::Vector3d start = Math::Delta(anchor, from);
            const JPH::RefConst<JPH::Shape> sphere = new JPH::SphereShape(radius);
            float fraction = 1.0f;
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (ignoredShip != NullEntity && grid->frame == ignoredShip) {
                    continue; // son décor de bord, dans son propre monde
                }
                // Les objets simulés (caisses) et les personnages ne repoussent pas la caméra : elle sauterait sans
                // cesse. Seuls les décors immobiles et les coques comptent.
                class Filter final : public JPH::BodyFilter {
                    public:
                    Filter(const Grid& grid, const std::unordered_set<Entity>& aboard) : m_grid(grid), m_aboard(aboard) {}
                    bool ShouldCollideLocked(const JPH::Body& body) const override {
                        const auto entity = static_cast<Entity>(static_cast<entt::id_type>(body.GetUserData()));
                        return !body.IsDynamic() && !m_grid.characters.contains(entity) && !m_aboard.contains(entity);
                    }

                    private:
                    const Grid& m_grid;
                    const std::unordered_set<Entity>& m_aboard;
                };
                const Filter filter(*grid, aboard);
                const Math::Quaternionf inverse = grid->frameRotation.Conjugate();
                const bool world = grid->frame == NullEntity;
                if (world && grid.get() != &RegionAt(start)) {
                    continue; // une autre région du dehors
                }
                const Math::Vector3d origin = world ? start - grid->framePosition : inverse.Rotate(start - grid->framePosition);
                const Math::Vector3f direction = world ? sweep : inverse.Rotate(sweep);
                const JPH::RShapeCast cast(sphere, JPH::Vec3::sOne(), JPH::RMat44::sTranslation(ToJolt(origin)),
                                           ToJolt(direction));
                JPH::ShapeCastSettings settings;
                // Vue de l'intérieur, une verrière ou une coque en maillage montre l'envers de ses faces.
                settings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;
                JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
                grid->system->GetNarrowPhaseQuery().CastShape(cast, settings, JPH::RVec3::sZero(), collector, {}, {}, filter);
                if (collector.HadHit()) {
                    fraction = std::min(fraction, collector.mHit.mFraction);
                }
            }
            return fraction;
        }

        std::optional<PhysicsWorld::RayHit> CastRay(const Scene& scene, const Math::WorldPosition& from,
                                                    const Math::Vector3f& segment, Entity ignoredShip) const {
            if (!anchored) {
                return std::nullopt;
            }
            // Le tireur et tout ce qu'il porte : les corps de son monde, et ses copies dans le monde du dehors
            // (dont la donnée est le vaisseau lui-même).
            class Filter final : public JPH::BodyFilter {
                public:
                Filter(const Scene& scene, Entity ship) : m_scene(scene), m_ship(ship) {}
                bool ShouldCollideLocked(const JPH::Body& body) const override {
                    const auto entity = static_cast<Entity>(static_cast<entt::id_type>(body.GetUserData()));
                    if (m_ship == NullEntity || !m_scene.IsValid(entity)) {
                        return true;
                    }
                    for (Entity ship = entity; ship != NullEntity; ship = m_scene.GetShip(ship)) {
                        if (ship == m_ship) {
                            return false;
                        }
                        if (!m_scene.IsValid(ship)) {
                            break;
                        }
                    }
                    return true;
                }

                private:
                const Scene& m_scene;
                Entity m_ship;
            };
            const Filter filter(scene, ignoredShip);
            const Math::Vector3d start = Math::Delta(anchor, from);
            std::optional<PhysicsWorld::RayHit> nearest;
            for (const std::unique_ptr<Grid>& grid : grids) {
                if (ignoredShip != NullEntity && grid->frame == ignoredShip) {
                    continue;
                }
                const Math::Quaternionf inverse = grid->frameRotation.Conjugate();
                const bool world = grid->frame == NullEntity;
                if (world && grid.get() != &RegionAt(start)) {
                    continue; // une autre région du dehors
                }
                const Math::Vector3d origin = world ? start - grid->framePosition : inverse.Rotate(start - grid->framePosition);
                const Math::Vector3f direction = world ? segment : inverse.Rotate(segment);
                const JPH::RRayCast ray(ToJolt(origin), ToJolt(direction));
                JPH::RayCastResult hit;
                if (!grid->system->GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, filter)) {
                    continue;
                }
                if (!nearest || hit.mFraction < nearest->fraction) {
                    const auto entity = static_cast<Entity>(static_cast<entt::id_type>(
                        grid->system->GetBodyInterfaceNoLock().GetUserData(hit.mBodyID)));
                    nearest = PhysicsWorld::RayHit{entity, hit.mFraction};
                }
            }
            return nearest;
        }

        std::optional<PhysicsWorld::RayHit> CastShipRay(Entity ship, const Math::Vector3d& from, const Math::Vector3f& segment,
                                                        Entity ignored) const {
            const auto grid = std::ranges::find(grids, ship, &Grid::frame);
            if (ship == NullEntity || grid == grids.end()) {
                return std::nullopt;
            }
            class Filter final : public JPH::BodyFilter {
                public:
                explicit Filter(Entity ignored) : m_ignored(static_cast<JPH::uint64>(entt::to_integral(ignored))) {}
                bool ShouldCollideLocked(const JPH::Body& body) const override { return body.GetUserData() != m_ignored; }

                private:
                JPH::uint64 m_ignored;
            };
            const JPH::RRayCast ray(ToJolt(from), ToJolt(segment));
            JPH::RayCastResult hit;
            if (!(*grid)->system->GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, Filter(ignored))) {
                return std::nullopt;
            }
            const auto entity = static_cast<Entity>(
                static_cast<entt::id_type>((*grid)->system->GetBodyInterfaceNoLock().GetUserData(hit.mBodyID)));
            return PhysicsWorld::RayHit{entity, hit.mFraction};
        }
    };

    PhysicsWorld::PhysicsWorld(std::shared_ptr<PhysicsContext> context) {
        if (!context) {
            context = std::make_shared<PhysicsContext>();
        }
        PhysicsContext::Impl& details = *context->m_impl;
        m_impl = std::make_unique<Impl>(std::move(context), details);
    }

    PhysicsWorld::~PhysicsWorld() = default;

    void PhysicsWorld::Prepare(Scene& scene) {
        m_impl->Prepare(scene);
    }

    void PhysicsWorld::UpdatePlayers(Scene& scene, double deltaSeconds, std::span<const std::pair<Entity, CharacterInput>> inputs) {
        m_impl->Update(scene, deltaSeconds, inputs);
    }

    void PhysicsWorld::Update(Scene& scene, double deltaSeconds, const CharacterInput& input) {
        const std::pair<Entity, CharacterInput> player{m_impl->player, input};
        m_impl->Update(scene, deltaSeconds, std::span(&player, m_impl->player != NullEntity ? 1 : 0));
    }

    void PhysicsWorld::ResetCharacter(Entity character) {
        for (const auto& grid : m_impl->grids) {
            grid->characters.erase(character);
        }
        m_impl->carriedWalk.erase(character);
    }

    void PhysicsWorld::SetGravity(const Math::Vector3f& gravity) {
        for (const std::unique_ptr<Grid>& grid : m_impl->grids) {
            if (grid->region) {
                grid->system->SetGravity(ToJolt(gravity));
            }
        }
    }

    void PhysicsWorld::SetAssetsDirectory(const std::filesystem::path& directory) {
        m_impl->context->SetAssetsDirectory(directory);
    }

    Math::Vector3f PhysicsWorld::GetGravity() const {
        return FromJolt(m_impl->grids.front()->system->GetGravity());
    }

    Math::Vector3f PhysicsWorld::GetUp(const Scene& scene, Entity entity) const {
        const Math::Vector3f y{0.0f, 1.0f, 0.0f};
        if (!scene.IsValid(entity)) {
            return y;
        }
        const Impl& impl = *m_impl;
        const Entity ship = scene.GetShip(entity);
        if (ship != NullEntity) {
            // À bord : le haut du pont (sans gravité, celui du vaisseau quand même).
            const auto grid = std::ranges::find(impl.grids, ship, [](const std::unique_ptr<Grid>& candidate) { return candidate->frame; });
            const JPH::Vec3 gravity = grid != impl.grids.end() ? (*grid)->system->GetGravity() : JPH::Vec3::sZero();
            return scene.GetWorldRotation(ship).Rotate(FromJolt(UpFrom(gravity)));
        }
        const JPH::Vec3 base = impl.grids.front()->system->GetGravity();
        if (!impl.anchored) {
            return FromJolt(UpFrom(base));
        }
        const Math::Vector3f gravity = impl.GetOutsideGravity(scene.GetWorldPosition(entity), FromJolt(base));
        return FromJolt(UpFrom(ToJolt(gravity)));
    }

    Math::Vector3f PhysicsWorld::GetOutsideGravity(const Scene& scene, Entity entity) const {
        const Impl& impl = *m_impl;
        const Math::Vector3f base = FromJolt(impl.grids.front()->system->GetGravity());
        if (!scene.IsValid(entity)) {
            return base;
        }
        // Garé dans le hangar d'un autre vaisseau (enfant de la station), la gravité de son pont : la station n'est pas
        // alignée sur la planète voisine. Avec celle de la planète, l'aide au pilotage roulait le chasseur garé et la
        // caméra penchait l'horizon : la station semblait s'incliner.
        if (const Entity carrier = scene.GetShip(entity); carrier != NullEntity) {
            const float deck = scene.Get<ShipComponent>(carrier).gravity;
            return scene.GetWorldRotation(carrier).Rotate(Math::Vector3f{0.0f, -deck, 0.0f});
        }
        if (!impl.anchored) {
            return base;
        }
        return impl.GetOutsideGravity(scene.GetWorldPosition(entity), base);
    }

    float PhysicsWorld::GetOutsideAir(const Scene& scene, Entity entity) const {
        const Impl& impl = *m_impl;
        if (!scene.IsValid(entity) || !impl.anchored) {
            return impl.worldAir;
        }
        const Math::WorldPosition position = scene.GetWorldPosition(entity);
        const Region& region = *impl.RegionAt(position).region;
        return region.ground.GetAir(Math::Delta(region.anchor, position), impl.worldAir);
    }

    Entity PhysicsWorld::GetPlayer() const {
        return m_impl->player;
    }

    std::optional<PhysicsWorld::RayHit> PhysicsWorld::CastRay(const Scene& scene, const Math::WorldPosition& from,
                                                              const Math::Vector3f& segment, Entity ignoredShip) const {
        return m_impl->CastRay(scene, from, segment, ignoredShip);
    }

    std::optional<PhysicsWorld::RayHit> PhysicsWorld::CastShipRay(Entity ship, const Math::Vector3d& from,
                                                                  const Math::Vector3f& segment, Entity ignored) const {
        return m_impl->CastShipRay(ship, from, segment, ignored);
    }

    int PhysicsWorld::GetBodyCount() const {
        int count = 0;
        for (const std::unique_ptr<Grid>& grid : m_impl->grids) {
            count += static_cast<int>(std::ranges::count_if(grid->bodies, [](const auto& entry) { return !entry.second.IsInvalid(); }));
        }
        return count;
    }

    int PhysicsWorld::GetRegionCount() const {
        return m_impl->regionCount;
    }

    int PhysicsWorld::GetGroundTileCount() const {
        int count = 0;
        for (const std::unique_ptr<Grid>& grid : m_impl->grids) {
            count += grid->region ? grid->region->ground.GetTileCount() : 0;
        }
        return count;
    }

    int PhysicsWorld::GetGroundTreeCount() const {
        int count = 0;
        for (const std::unique_ptr<Grid>& grid : m_impl->grids) {
            count += grid->region ? grid->region->ground.GetTreeCount() : 0;
        }
        return count;
    }

    float PhysicsWorld::CastCamera(const Scene& scene, Entity player, const Math::WorldPosition& from,
                                   const Math::Vector3f& direction, float distance, float radius, Entity ignoredShip) const {
        if (distance <= 0.0f) {
            return 0.0f;
        }
        return distance * m_impl->CastSphere(scene, player, from, direction * distance, radius, ignoredShip);
    }
}
