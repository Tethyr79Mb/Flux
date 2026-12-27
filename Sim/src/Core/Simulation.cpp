#include "Flux/Core/Simulation.hpp"

#include "Flux/Animation/Animator.hpp"
#include "Flux/Animation/Attachments.hpp"
#include "Flux/Physics/PhysicsContext.hpp"
#include "Flux/Physics/PhysicsWorld.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Flux/Scene/Seats.hpp"
#include "Core/FlightSurroundings.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Flux {
    namespace {
        // Projectiles réservés d'avance : un combat chargé n'alloue pas en plein pas.
        constexpr std::size_t ReservedProjectiles = 4096;
        // Monde répliqué : vitesse verticale au-delà de laquelle un personnage est en l'air (saut, chute), m/s. Assez
        // haute pour qu'une course dans une pente ou un escalier n'y passe pas.
        constexpr double ReplicatedAirSpeed = 2.0;
        // Chute arrêtée sous cette vitesse verticale : posé, m/s.
        constexpr double ReplicatedLandingSpeed = 0.5;
        // Au-delà, un saut de place (téléporté, changé de secteur) et non un mouvement, m/s.
        constexpr double ReplicatedTeleportSpeed = 1000.0;
    }

    Simulation::Simulation()
        : m_physicsContext(std::make_shared<PhysicsContext>()),
          m_flightSurroundings(std::make_unique<FlightSurroundings>()) {
        RegisterEngineComponents(m_components);
        // Dans cet ordre, sur le client comme sur le serveur : leurs bits sont les mêmes.
        for (const std::string_view name : {CharacterActions::Forward, CharacterActions::Back, CharacterActions::Left, CharacterActions::Right}) {
            m_actions.Declare(name);
        }
        m_characterActions = {.run = m_actions.Declare(CharacterActions::Run),
                              .jump = m_actions.Declare(CharacterActions::Jump),
                              .interact = m_actions.Declare(CharacterActions::Interact)};
        m_projectiles.reserve(ReservedProjectiles);
        m_projectileHits.reserve(ReservedProjectiles);
    }

    // Défini ici, où PhysicsWorld et FlightSurroundings sont complets.
    Simulation::~Simulation() = default;

    void Simulation::SetProject(Project project) {
        m_prefabReader = SceneSerializer::ReadPrefabsFrom(project.assetsDirectory);
        m_animations.SetAssetsDirectory(project.assetsDirectory);
        m_project = std::move(project);
    }

    std::expected<void, std::string> Simulation::LoadScene(const std::filesystem::path& path) {
        if (auto loaded = SceneSerializer::Load(m_scene, m_components, path, m_prefabReader); !loaded) {
            return loaded;
        }
        SceneReplaced();
        return {};
    }

    void Simulation::SceneReplaced() {
        m_physics.reset(); // les corps de l'ancienne scène
        m_animations.Clear();
        m_clock.Reset();
        m_projectiles.clear();
        m_projectileHits.clear();
        m_characterMotions.clear(); // les entités de l'ancienne scène
        m_localCommand = {};
        m_commands.clear();
        RunSystems(Stage::Reset, 0.0);
        if (m_started) {
            StartPhysics();
        }
    }

    void Simulation::Start() {
        if (m_started) {
            return;
        }
        m_started = true;
        m_clock.Reset();
        m_animations.Clear();
        StartPhysics();
    }

    void Simulation::Stop() {
        m_started = false;
        m_physics.reset();
        m_projectiles.clear();
        m_projectileHits.clear();
        m_characterMotions.clear(); // les entités de l'ancienne scène
        m_localCommand = {};
        m_commands.clear();
        RunSystems(Stage::Reset, 0.0);
    }

    void Simulation::StartPhysics() {
        m_physicsContext->SetAssetsDirectory(m_project ? m_project->assetsDirectory : std::filesystem::path{});
        m_physics = std::make_unique<PhysicsWorld>(m_physicsContext);
        m_physics->Prepare(m_scene);
    }

    Entity Simulation::GetPlayer() const {
        if (m_replicated) {
            return m_scene.IsValid(m_localPlayer) ? m_localPlayer : NullEntity;
        }
        if (!m_physics) {
            return NullEntity;
        }
        const Entity player = m_physics->GetPlayer();
        return m_scene.IsValid(player) ? player : NullEntity;
    }

    const PlayerCommand& Simulation::GetPlayerCommand(Entity player) const {
        static const PlayerCommand None;
        for (const auto& [entity, command] : m_commands) {
            if (entity == player) {
                return command;
            }
        }
        return player == GetPlayer() ? m_localCommand : None;
    }

    void Simulation::SetPlayerCommand(Entity player, const PlayerCommand& command) {
        for (auto& [entity, existing] : m_commands) {
            if (entity == player) {
                existing = command;
                return;
            }
        }
        m_commands.emplace_back(player, command);
    }

    void Simulation::CollectPlayers() {
        m_players.clear();
        for (const auto [entity, character] : m_scene.GetRegistry().view<const CharacterComponent>().each()) {
            if (character.player) {
                m_players.push_back(entity);
            }
        }
        // Ordre fixe d'une scène à l'autre (pas celui du stockage d'EnTT) : les mêmes commandes donnent le même pas.
        std::ranges::sort(m_players, {}, [this](Entity entity) {
            const auto* id = m_scene.TryGet<IdComponent>(entity);
            return std::pair{id ? id->id.value : 0, static_cast<std::uint32_t>(entity)};
        });
        m_playerSteps.clear();
        for (const Entity player : m_players) {
            const PlayerCommand& command = GetPlayerCommand(player);
            m_playerSteps.push_back({.entity = player,
                                     .command = command,
                                     .pilotInput = {},
                                     .interactionPending = command.WasPressed(m_characterActions.interact)});
        }
    }

    Simulation::PlayerStep* Simulation::FindPlayerStep(Entity player) {
        for (PlayerStep& step : m_playerSteps) {
            if (step.entity == player) {
                return &step;
            }
        }
        return nullptr;
    }

    Seats::Durations Simulation::GetSeatDurations(Entity character) {
        // Durées des états « s'asseoir » et « se lever » de son graphe, à la vitesse de lecture.
        const auto* animator = m_scene.TryGet<AnimatorComponent>(character);
        const auto* model = m_scene.TryGet<ModelComponent>(character);
        if (!animator || !model) {
            return Seats::Durations{};
        }
        return Seats::Durations{Animator::GetTagDuration(m_animations, *animator, model->model, SitDownTag),
                                Animator::GetTagDuration(m_animations, *animator, model->model, StandUpTag)};
    }

    void Simulation::Step(double deltaSeconds) {
        if (m_replicated) {
            // La commande de cet écran part au serveur pendant l'étape (GetPlayerCommand), puis est oubliée.
            RunSystems(Stage::Replication, deltaSeconds);
            AnimateReplicated(deltaSeconds);
            m_localCommand = {};
            m_commands.clear();
            return;
        }
        if (!m_physics) {
            StartPhysics(); // scène changée sans LoadScene (par le code du jeu) : préparée maintenant
        }
        // Systèmes du jeu d'abord : Interagir près d'un donneur de missions sert à lui parler, pas à s'asseoir.
        CollectPlayers();
        RunSystems(Stage::Interaction, deltaSeconds);

        // Chaque personnage joué, par rapport à sa vue ; assis, les mêmes actions pilotent le vaisseau (poste de
        // pilotage).
        m_characterInputs.clear();
        m_shipInputs.clear();
        const Seats::DurationsFunction durations = [this](Entity character) { return GetSeatDurations(character); };
        for (PlayerStep& player : m_playerSteps) {
            if (!m_scene.IsValid(player.entity)) {
                continue; // détruit par un système du jeu
            }
            const PlayerCommand& command = player.command;
            const bool seated = m_scene.Get<CharacterComponent>(player.entity).seat != NullEntity;
            // Commandes du jeu (étape Interaction, SetPilotInput), complétées ici du manche et de ce qui entoure le
            // vaisseau.
            ShipInput shipInput = player.pilotInput;
            if (seated) {
                shipInput.stickYaw = command.stickYaw;
                shipInput.stickPitch = command.stickPitch;
                // Aide au pilotage : selon la gravité du dehors (planète, sol), rien dans l'espace.
                if (const Entity ship = Ships::GetPilotedShip(m_scene, player.entity); ship != NullEntity) {
                    if (const Math::Vector3f gravity = m_physics->GetOutsideGravity(m_scene, ship); Math::Length(gravity) > 0.01f) {
                        shipInput.up = Math::Normalize(gravity) * -1.0f;
                    }
                    const FlightState flight = m_flightSurroundings->Get(m_scene, m_physics.get(), ship);
                    shipInput.air = flight.air;
                    if (flight.nearPlanet) {
                        // À bord d'un porteur, le haut est celui de son pont : aide entière.
                        if (m_scene.GetShip(ship) == NullEntity) {
                            shipInput.level = Ships::GetLevelWeight(flight.boundary);
                        }
                        shipInput.planetUp = Math::Vector3f(flight.up);
                        shipInput.planetDistance = static_cast<float>(flight.boundary);
                        shipInput.planetCenter = static_cast<float>(flight.center);
                    }
                }
            } else {
                m_characterInputs.emplace_back(player.entity, CharacterInput{.move = command.move,
                                                                             .run = command.IsDown(m_characterActions.run),
                                                                             .jump = command.WasPressed(m_characterActions.jump)});
            }
            Seats::Update(m_scene, player.entity, deltaSeconds, {.interact = std::exchange(player.interactionPending, false)},
                          durations);
            if (const Entity ship = Ships::GetPilotedShip(m_scene, player.entity); ship != NullEntity) {
                m_shipInputs.emplace_back(ship, shipInput);
            }
        }
        Ships::Update(m_scene, m_shipInputs, deltaSeconds);
        RunSystems(Stage::BeforePhysics, deltaSeconds); // pilote automatique, warp et IA du jeu, après le pilote
        m_physics->UpdatePlayers(m_scene, deltaSeconds, m_characterInputs);
        // Projectiles après la physique, avant les dégâts et les armes du jeu (étape AfterPhysics) : les vaisseaux
        // sont à leur place de ce pas, les nouveaux tirs partent de la bouche des canons (avant, ils naîtraient en
        // retard d'un pas : 16 m à 1 000 m/s). Les anciens avancent d'abord.
        m_projectileHits.clear();
        Projectiles::GuideMissiles(m_scene, m_projectiles, deltaSeconds);
        Projectiles::Update(
            m_projectiles, deltaSeconds,
            [this](const Math::WorldPosition& from, const Math::Vector3f& segment, Entity ship) -> std::optional<std::pair<Entity, float>> {
                if (const auto hit = m_physics->CastRay(m_scene, from, segment, ship)) {
                    return std::pair{hit->entity, hit->fraction};
                }
                return std::nullopt;
            },
            &m_projectileHits);
        RunSystems(Stage::AfterPhysics, deltaSeconds); // dégâts (GetProjectileHits), armes du joueur et des ennemis
        Animator::Update(m_scene, m_animations, deltaSeconds); // après la physique : les pas du personnage de ce pas
        UpdateAttachments();
        // Les commandes des autres joueurs ne valent que pour ce pas (celle de cet écran reste : vol libre, caméra).
        m_playerSteps.clear();
        m_commands.clear();
    }

    void Simulation::AnimateReplicated(double deltaSeconds) {
        // Le serveur envoie la place et le siège, pas les pas : vitesse au sol et temps en l'air des personnages mesurés ici, d'un pas à
        // l'autre, pour que l'animateur choisisse repos, marche, course ou chute comme sur le serveur.
        std::swap(m_characterMotions, m_previousCharacterMotions);
        m_characterMotions.clear();
        for (const auto [entity, character] : m_scene.GetRegistry().view<CharacterComponent>().each()) {
            const TransformComponent& transform = m_scene.Get<TransformComponent>(entity);
            CharacterMotion& motion = m_characterMotions.emplace_back(
                CharacterMotion{.entity = entity, .parent = m_scene.GetParent(entity), .position = transform.position});
            const auto previous = std::ranges::lower_bound(m_previousCharacterMotions, entity, {}, &CharacterMotion::entity);
            const bool known = previous != m_previousCharacterMotions.end() && previous->entity == entity
                && previous->parent == motion.parent && deltaSeconds > 0.0;
            const Math::Vector3d velocity = known ? (motion.position - previous->position) * (1.0 / deltaSeconds) : Math::Vector3d{};
            if (!known || character.seat != NullEntity || Math::Length(velocity) > ReplicatedTeleportSpeed) {
                character.groundSpeed = 0.0f; // arrivé, assis, monté à bord ou déplacé d'un coup
                character.airTime = 0.0f;
                continue;
            }
            const Math::Vector3d up(transform.rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f}));
            motion.vertical = Math::Dot(velocity, up);
            // Parti : vite vers le haut ou le bas. Retombé : une chute qui s'arrête. Le haut du saut, où la vitesse
            // verticale passe par zéro, reste en l'air.
            motion.inAir = previous->inAir ? !(previous->vertical < -ReplicatedLandingSpeed && motion.vertical > -ReplicatedLandingSpeed)
                                           : std::abs(motion.vertical) > ReplicatedAirSpeed;
            character.groundSpeed = motion.inAir ? 0.0f : static_cast<float>(Math::Length(velocity - up * motion.vertical));
            character.airTime = motion.inAir ? character.airTime + static_cast<float>(deltaSeconds) : 0.0f;
        }
        std::ranges::sort(m_characterMotions, {}, &CharacterMotion::entity);
        Animator::Update(m_scene, m_animations, deltaSeconds);
        UpdateAttachments();
    }

    void Simulation::UpdateAttachments() {
        Attachments::Update(m_scene, m_animations, m_attachmentPose);
    }

    bool Simulation::ConsumeInteraction(Entity player) {
        PlayerStep* step = FindPlayerStep(player);
        return step && std::exchange(step->interactionPending, false);
    }

    void Simulation::SetPilotInput(Entity player, const ShipInput& input) {
        if (PlayerStep* step = FindPlayerStep(player)) {
            step->pilotInput = input;
        }
    }

    FlightState Simulation::GetFlightState(Entity ship) {
        return ship != NullEntity && m_scene.IsValid(ship) ? m_flightSurroundings->Get(m_scene, m_physics.get(), ship) : FlightState{};
    }

    void Simulation::AddSystem(Stage stage, std::string name, StepFunction function) {
        RemoveSystem(name);
        m_systems.push_back({stage, std::move(name), std::move(function)});
    }

    void Simulation::RemoveSystem(std::string_view name) {
        std::erase_if(m_systems, [&](const System& system) { return system.name == name; });
    }

    void Simulation::ClearSystems() {
        m_systems.clear();
    }

    void Simulation::RunSystems(Stage stage, double deltaSeconds) {
        // Par indice et par copie : un système peut en ajouter ou en retirer un autre.
        for (std::size_t i = 0; i < m_systems.size(); ++i) {
            if (m_systems[i].stage == stage && m_systems[i].function) {
                const StepFunction function = m_systems[i].function;
                function(*this, deltaSeconds);
            }
        }
    }
}
