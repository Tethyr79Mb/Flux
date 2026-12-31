#include "Flux/Core/PlayerCamera.hpp"

#include "Flux/Core/Engine.hpp"
#include "Flux/Physics/PhysicsWorld.hpp"
#include "Flux/Platform/Input.hpp"
#include "Flux/Platform/Window.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Seats.hpp"
#include "Flux/UI/Context.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Flux {
    namespace {
        // Caméra qui suit le personnage : un peu moins que la verticale, au-dessus comme en dessous.
        constexpr float FollowMaxPitch = 1.3f;

        // Zone morte au centre : sans elle, un pointeur presque centré ferait dériver le vaisseau lentement.
        constexpr float PointerDeadZone = 0.06f;

        // Retour d'une secousse (Kick), en 1/s : au plus fort après 1 / KickRate s, finie après environ 6 / KickRate.
        constexpr float KickRate = 20.0f;

        // Inclinaison du manche, zone morte retirée (de 0 à son bord, puis linéaire jusqu'à 1).
        Math::Vector2f Stick(Math::Vector2f pointer) {
            const float length = std::hypot(pointer.x, pointer.y);
            if (length <= PointerDeadZone) {
                return {};
            }
            return pointer * ((length - PointerDeadZone) / ((1.0f - PointerDeadZone) * length));
        }

        // Inverse de Stick : le pointeur qui donne cette inclinaison (non nulle), pour le stick de la manette.
        Math::Vector2f PointerFor(Math::Vector2f stick) {
            const float length = std::hypot(stick.x, stick.y);
            return stick * ((PointerDeadZone + (1.0f - PointerDeadZone) * length) / length);
        }
    }

    void PlayerCamera::HandleInput(Engine& engine, Entity player, double deltaSeconds) {
        Window& window = engine.GetWindow();
        const UI::Context& ui = engine.GetUi();
        Scene& scene = engine.GetScene();
        // Comme le vol libre : clic droit maintenu (commencé hors de l'interface) pour tourner autour du personnage.
        const Input& input = window.GetInput();
        const bool held = window.HasFocus() && input.IsMouseButtonDown(MouseButton::Right);
        const bool started = input.WasMouseButtonPressed(MouseButton::Right) && !ui.WantsMouse() && !engine.InterfaceWantsMouse();
        m_followRotating = held && (m_followRotating || started);
        constexpr float Sensitivity = 0.0025f;
        const Math::Vector2f mouse = input.GetMouseDelta();
        // Aux commandes, sans clic droit : la souris dirige le vaisseau, curseur caché. Alt maintenu le libère (panneaux
        // de l'éditeur), comme un menu qui met le jeu en pause ou une fenêtre du jeu (HoldCursor).
        const bool piloting = Seats::GetPilotSeat(scene, player) != NullEntity;
        const bool steering = piloting && !m_followRotating && window.HasFocus() && !engine.IsInterfacePausing()
                           && !engine.IsCursorHeld() && engine.GetGameState() == GameState::Running && !input.IsKeyDown(Key::LeftAlt)
                           && !input.IsKeyDown(Key::RightAlt);
        // La première image où le curseur se cache, son déplacement vient d'avant : ignoré.
        const bool wasLocked = window.IsCursorLocked();
        window.SetCursorLocked(m_followRotating || steering);
        // Stick droit de la manette : il donne le manche tant qu'il est incliné (le réticule le suit), et le ramène
        // au centre quand on le lâche, comme son ressort ; la souris reprend ensuite là.
        const Math::Vector2f pad = input.GetGamepad().rightStick;
        const bool padTilted = pad.x != 0.0f || pad.y != 0.0f;
        if (!steering) {
            m_pointer = {}; // le manche lâché revient au centre : le vaisseau arrête de tourner
            m_padSteering = false;
        } else if (padTilted) {
            m_pointer = PointerFor({pad.x, -pad.y}); // stick vers le haut : nez vers le haut, comme la souris
                                                     // (sauf « Inverser l'axe vertical », appliqué par Gamepad)
            m_padSteering = true;
        } else if (m_padSteering) {
            m_pointer = {};
            m_padSteering = false;
        } else if (wasLocked) {
            // 400 points de souris du centre au bord : à peu près ce qu'on tournait d'un geste jusqu'ici.
            constexpr float PointerSensitivity = 1.0f / 400.0f;
            m_pointer = m_pointer + mouse * PointerSensitivity;
            if (const float length = std::hypot(m_pointer.x, m_pointer.y); length > 1.0f) {
                m_pointer = m_pointer * (1.0f / length);
            }
        }
        if (m_followRotating) {
            if (Seats::GetPilotSeat(scene, player) != NullEntity) {
                // Aux commandes (cockpit ou vue extérieure) : on tourne la tête, sans perdre le vaisseau de vue.
                m_lookYaw = std::clamp(m_lookYaw - mouse.x * Sensitivity, -2.0f, 2.0f);
                m_lookPitch = std::clamp(m_lookPitch - mouse.y * Sensitivity, -1.2f, 1.2f);
            } else {
                m_followYaw = std::remainder(m_followYaw - mouse.x * Sensitivity, 2.0f * std::numbers::pi_v<float>);
                m_followPitch = std::clamp(m_followPitch - mouse.y * Sensitivity, -FollowMaxPitch, FollowMaxPitch);
            }
        }
        // À pied : le stick droit tourne la vue autour du personnage (ou dans ses yeux), comme la souris au clic droit.
        if (!piloting && padTilted && window.HasFocus() && !engine.IsInterfacePausing()
            && engine.GetGameState() == GameState::Running) {
            constexpr float PadLookSpeed = 2.6f; // rad/s, stick au bout : environ 150 °/s
            const float turn = PadLookSpeed * static_cast<float>(deltaSeconds);
            m_followYaw = std::remainder(m_followYaw - pad.x * turn, 2.0f * std::numbers::pi_v<float>);
            m_followPitch = std::clamp(m_followPitch + pad.y * turn, -FollowMaxPitch, FollowMaxPitch);
        }
        if (const float wheel = input.GetWheelDelta(); wheel != 0.0f && !ui.WantsMouse() && !engine.InterfaceWantsMouse()) {
            constexpr float MinDistance = 1.0f;
            constexpr float MinChaseZoom = 0.9f; // en tailles du vaisseau : plus près, on entrerait dans sa coque
            if (Seats::GetPilotSeat(scene, player) != NullEntity) {
                // Aux commandes, comme à pied : en arrière, le cockpit passe à la vue extérieure ; en avant au plus près,
                // retour dans le cockpit.
                if (m_cockpitView) {
                    if (wheel < 0.0f) {
                        m_cockpitView = false;
                        m_chaseZoom = MinChaseZoom;
                        m_chaseShown = -1.0f;
                    }
                } else if (wheel > 0.0f && m_chaseZoom <= MinChaseZoom) {
                    m_cockpitView = true;
                } else {
                    m_chaseZoom = std::clamp(m_chaseZoom * std::pow(0.85f, wheel), MinChaseZoom, 8.0f);
                }
            } else if (m_firstPerson) {
                if (wheel < 0.0f) { // en arrière : la caméra ressort doucement derrière le personnage
                    m_firstPerson = false;
                    m_followDistance = 1.5f;
                    m_followShown = 0.0f;
                }
            } else if (wheel > 0.0f && m_followDistance <= MinDistance) {
                m_firstPerson = true; // déjà au plus près : un cran de plus passe dans ses yeux
            } else {
                m_followDistance = std::clamp(m_followDistance * std::pow(0.85f, wheel), MinDistance, 30.0f);
            }
        }
    }

    Entity PlayerCamera::GetCockpitSeat(const Scene& scene, Entity player) const {
        // Dès qu'il s'assoit (animation comprise) et jusqu'à ce qu'il soit debout : la vue part du siège, dans l'axe
        // du vaisseau, au lieu de rester tournée vers où regardait la caméra quand il est monté.
        if (!m_cockpitView || player == NullEntity) {
            return NullEntity;
        }
        const auto* character = scene.TryGet<CharacterComponent>(player);
        if (!character || character->seatState == SeatState::Standing || !scene.IsValid(character->seat)) {
            return NullEntity;
        }
        const auto* seat = scene.TryGet<SeatComponent>(character->seat);
        return seat && seat->pilot ? character->seat : NullEntity;
    }

    void PlayerCamera::TurnWithShip(Engine& engine, Entity player) {
        Scene& scene = engine.GetScene();
        const Math::Vector3f up = engine.GetPhysics()->GetUp(scene, player);
        const Math::Vector3f y{0.0f, 1.0f, 0.0f};
        if (!m_followFrameSet) {
            // Début du suivi : derrière le personnage, vers où il regarde, à peine penchée. Garder la direction de la
            // caméra d'avant (celle de l'éditeur) faisait commencer la partie face au sol, ou dos à ce que montre la scène.
            m_followFrame = Math::Quaternionf::FromTo(y, up);
            m_followFrameSet = true;
            constexpr float StartPitch = 0.12f; // tangente de l'angle vers le bas
            // Un personnage regarde vers son +z (un vaisseau, vers son -z).
            Aim(Math::Normalize(scene.GetWorldRotation(player).Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f}) - up * StartPitch));
        }
        // Le vaisseau a tourné depuis la dernière image : la caméra aussi, comme la tête de quelqu'un à bord.
        const Entity ship = scene.GetShip(player);
        const Math::Quaternionf rotation = ship != NullEntity ? scene.GetWorldRotation(ship) : Math::Quaternionf{};
        if (ship != NullEntity && ship == m_followShip) {
            m_followFrame = Math::Normalize(rotation * m_followShipRotation.Conjugate() * m_followFrame);
        }
        m_followShip = ship;
        m_followShipRotation = rotation;
        // Redressée au plus court sur le haut de l'endroit : en marchant autour d'une planète, l'horizon reste droit.
        m_followFrame = Math::Normalize(Math::Quaternionf::FromTo(m_followFrame.Rotate(y), up) * m_followFrame);
    }

    void PlayerCamera::Aim(const Math::Vector3f& direction) {
        const Math::Vector3f forward = m_followFrame.Conjugate().Rotate(direction);
        m_followYaw = std::atan2(-forward.x, -forward.z);
        m_followPitch = std::clamp(std::asin(std::clamp(forward.y, -1.0f, 1.0f)), -FollowMaxPitch, FollowMaxPitch);
    }

    void PlayerCamera::MeasureShip(Engine& engine, Entity ship) {
        Scene& scene = engine.GetScene();
        // Boîte des modèles du vaisseau dans son repère (sans les personnages à bord) : la caméra vise son centre,
        // à une distance proportionnelle à sa taille.
        m_chaseShip = ship;
        Math::Vector3f min{1.0e9f, 1.0e9f, 1.0e9f};
        Math::Vector3f max = min * -1.0f;
        const auto visit = [&](auto&& self, Entity entity, const Math::Vector3d& position, const Math::Quaternionf& rotation,
                               const Math::Vector3f& scale) -> void {
            if (scene.TryGet<CharacterComponent>(entity)) {
                return;
            }
            if (scene.TryGet<ModelComponent>(entity) || scene.TryGet<MeshRendererComponent>(entity)) {
                if (const std::optional<Math::Box3f> box = engine.GetMeshBounds(entity)) {
                    for (int corner = 0; corner < 8; ++corner) {
                        const Math::Vector3f local{(corner & 1) ? box->max.x : box->min.x, (corner & 2) ? box->max.y : box->min.y,
                                                   (corner & 4) ? box->max.z : box->min.z};
                        const Math::Vector3f point = Math::Vector3f(position)
                                                   + rotation.Rotate(Math::Vector3f{local.x * scale.x, local.y * scale.y, local.z * scale.z});
                        min = {std::min(min.x, point.x), std::min(min.y, point.y), std::min(min.z, point.z)};
                        max = {std::max(max.x, point.x), std::max(max.y, point.y), std::max(max.z, point.z)};
                    }
                }
            }
            scene.ForEachChild(entity, [&](Entity child) {
                const TransformComponent& transform = scene.Get<TransformComponent>(child);
                const Math::Vector3f offset{static_cast<float>(transform.position.x) * scale.x,
                                            static_cast<float>(transform.position.y) * scale.y,
                                            static_cast<float>(transform.position.z) * scale.z};
                self(self, child, position + Math::Vector3d(rotation.Rotate(offset)), rotation * transform.rotation,
                     Math::Vector3f{scale.x * transform.scale.x, scale.y * transform.scale.y, scale.z * transform.scale.z});
            });
        };
        visit(visit, ship, {}, {}, {1.0f, 1.0f, 1.0f});
        if (min.x > max.x) {
            m_chaseCenter = {};
            m_chaseRadius = 10.0f; // rien d'affiché : une taille de chasseur
            return;
        }
        m_chaseCenter = (min + max) * 0.5f;
        m_chaseRadius = std::max(1.0f, Math::Length(max - min) * 0.5f);
    }

    void PlayerCamera::FollowHeading(Engine& engine, Entity ship, const Math::Quaternionf& shipRotation, double deltaSeconds) {
        const Math::Vector3f z{0.0f, 0.0f, -1.0f};
        const Math::Vector3f y{0.0f, 1.0f, 0.0f};
        const Math::Vector3f forward = shipRotation.Rotate(z);
        const bool snap = !m_chaseFrameSet;
        if (snap) {
            m_chaseFrame = shipRotation;
            m_chaseFrameSet = true;
        }
        // Au plus court vers le nouvel avant du vaisseau : lacet et tangage suivis, le roulis (rotation autour de
        // l'avant) n'a pas d'effet. Le haut de la caméra est donc transporté d'une image à l'autre.
        m_chaseFrame = Math::Normalize(Math::Quaternionf::FromTo(m_chaseFrame.Rotate(z), forward) * m_chaseFrame);
        // Près d'une planète (ou dans un hangar posé dessus), le haut se redresse sur la verticale : horizon droit.
        // Dans l'espace, pas de haut : la caméra garde le sien.
        const Math::Vector3f gravity = engine.GetPhysics()->GetOutsideGravity(engine.GetScene(), ship);
        const float gravityLength = Math::Length(gravity);
        if (gravityLength < 0.01f) {
            return;
        }
        const Math::Vector3f vertical = gravity * (-1.0f / gravityLength);
        // Verticale et haut de la caméra ramenés dans le plan de l'écran ; en vol presque vertical, la verticale
        // n'y a plus de direction : on garde le haut actuel.
        const Math::Vector3f wanted = vertical - forward * Math::Dot(vertical, forward);
        const float wantedLength = Math::Length(wanted);
        if (wantedLength < 0.2f) {
            return;
        }
        const Math::Vector3f up = m_chaseFrame.Rotate(y);
        const Math::Vector3f target = wanted * (1.0f / wantedLength);
        const float angle = std::atan2(Math::Dot(Math::Cross(up, target), forward), Math::Dot(up, target));
        constexpr double LevelRate = 4.0; // 1/s : redressée en environ une demi-seconde, sans à-coup
        const float share = snap ? 1.0f : static_cast<float>(1.0 - std::exp(-LevelRate * deltaSeconds));
        m_chaseFrame = Math::Normalize(Math::Quaternionf::FromAxisAngle(forward, angle * share) * m_chaseFrame);
    }

    void PlayerCamera::PlaceChase(Engine& engine, Entity seat, double deltaSeconds) {
        Scene& scene = engine.GetScene();
        Camera& camera = engine.GetCamera();
        const Entity ship = scene.GetShip(seat);
        if (ship == NullEntity) {
            return;
        }
        if (ship != m_chaseShip) {
            MeasureShip(engine, ship);
            m_chaseShown = -1.0f;
            m_chaseFrameSet = false;
        }
        // Derrière le vaisseau, un peu au-dessus (on regarde légèrement vers le bas), dans son cap mais sans son roulis
        // (demande de Bruno) : on voit le vaisseau s'incliner. Le clic droit tourne autour.
        constexpr float LookDown = 0.2f;
        const Math::Quaternionf shipRotation = scene.GetWorldRotation(ship);
        FollowHeading(engine, ship, shipRotation, deltaSeconds);
        const Math::Quaternionf rotation = m_chaseFrame * Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, m_lookYaw)
                                         * Math::Quaternionf::FromAxisAngle({1.0f, 0.0f, 0.0f}, m_lookPitch - LookDown);
        Math::WorldPosition target = scene.GetWorldPosition(ship);
        target += Math::Vector3d(shipRotation.Rotate(m_chaseCenter));
        const Math::Vector3f back = rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f});
        const float distance = m_chaseRadius * m_chaseZoom;
        // Un mur derrière le vaisseau (hangar) : la caméra s'avance, sans que le vaisseau lui-même l'arrête.
        constexpr float CameraRadius = 0.2f;
        const float free = engine.GetPhysics()->CastCamera(scene, seat, target, back, distance, CameraRadius, ship);
        if (m_chaseShown < 0.0f || free < m_chaseShown) {
            m_chaseShown = free;
        } else {
            constexpr double ReturnRate = 6.0;
            m_chaseShown += (free - m_chaseShown) * static_cast<float>(1.0 - std::exp(-ReturnRate * deltaSeconds));
        }
        camera.position = target;
        camera.position += Math::Vector3d(back) * static_cast<double>(m_chaseShown);
        camera.SetRotation(rotation);
    }

    float PlayerCamera::GetSteerYaw() const {
        return -Stick(m_pointer).x;
    }

    float PlayerCamera::GetSteerPitch() const {
        return -Stick(m_pointer).y;
    }

    void PlayerCamera::WidenWithThrust(Engine& engine, Entity player, double deltaSeconds) {
        // Champ de vision du pilote élargi quand le vaisseau accélère vers l'avant (moteurs à fond, boost, mode voyage) :
        // le décor semble filer plus vite. Accélération mesurée sur sa vitesse dans le monde, pour qu'un virage, qui
        // tourne sa vitesse dans ses axes, n'y compte pas.
        constexpr float FovPerThrust = 3.0f;  // ° pour une accélération égale à ShipComponent::acceleration
        constexpr float FovMax = 8.0f;        // °
        constexpr float FovSettle = 0.4f;     // s
        const float baseFov = engine.GetBaseVerticalFov(); // réglage du joueur
        Scene& scene = engine.GetScene();
        float wanted = 0.0f;
        const Entity seat = Seats::GetPilotSeat(scene, player);
        const Entity ship = seat != NullEntity ? scene.GetShip(seat) : NullEntity;
        if (ship != NullEntity && deltaSeconds > 0.0) {
            const ShipComponent& component = scene.Get<ShipComponent>(ship);
            const Math::Quaternionf rotation = scene.GetWorldRotation(ship);
            const Math::Vector3f velocity = rotation.Rotate(component.velocity);
            if (ship == m_fovShip) {
                const Math::Vector3f forward = rotation.Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f});
                const float thrust = Math::Dot(velocity - m_fovVelocity, forward) / static_cast<float>(deltaSeconds);
                wanted = std::clamp(thrust / std::max(component.acceleration, 1.0f) * FovPerThrust, 0.0f, FovMax);
            }
            m_fovVelocity = velocity;
        }
        m_fovShip = ship;
        if (deltaSeconds > 0.0) {
            m_fovExtra += (wanted - m_fovExtra) * (1.0f - std::exp(-static_cast<float>(deltaSeconds) / FovSettle));
        }
        if (ship == NullEntity && m_fovExtra < 0.01f) {
            m_fovExtra = 0.0f; // revenu : la caméra du personnage garde son champ de vision
            if (m_fovWidened) {
                engine.GetCamera().verticalFov = baseFov;
                m_fovWidened = false;
            }
            return;
        }
        engine.GetCamera().verticalFov = baseFov + m_fovExtra * std::numbers::pi_v<float> / 180.0f;
        m_fovWidened = true;
    }

    void PlayerCamera::Place(Engine& engine, Entity player, double deltaSeconds) {
        Scene& scene = engine.GetScene();
        Camera& camera = engine.GetCamera();
        m_hiddenPlayer = NullEntity;
        TurnWithShip(engine, player);
        WidenWithThrust(engine, player, deltaSeconds);
        if (const Entity pilotSeat = Seats::GetPilotSeat(scene, player); pilotSeat != NullEntity && !m_cockpitView) {
            PlaceChase(engine, pilotSeat, deltaSeconds);
            Aim(camera.GetForward()); // en se relevant, elle regarde où regardait la vue extérieure
            m_followShown = -1.0f; // en se relevant, la caméra se replace d'un coup derrière le personnage
            return;
        }
        m_chaseShown = -1.0f;
        m_chaseFrameSet = false; // en ressortant, la vue extérieure repart derrière le vaisseau, dans son axe
        if (const Entity seat = GetCockpitSeat(scene, player); seat != NullEntity) {
            // Vue cockpit : depuis l'œil du pilote, dans l'axe du siège (roulis du vaisseau compris).
            const Math::Quaternionf seatRotation = scene.GetWorldRotation(seat);
            camera.position = scene.GetWorldPosition(seat);
            camera.position += Math::Vector3d(seatRotation.Rotate(scene.Get<SeatComponent>(seat).eye));
            // Tête du pilote : en retard sur ce que fait le vaisseau (entrer dans un virage, en sortir), elle se recale
            // en HeadSettle secondes ; on voit le cockpit tourner autour de soi, ce qui donne au vaisseau sa masse.
            // Bornée à quelques degrés : la visée reste devant.
            Math::Quaternionf head;
            if (const Entity ship = scene.GetShip(seat); ship != NullEntity && deltaSeconds > 0.0) {
                constexpr float HeadSettle = 0.25f;   // s
                constexpr float HeadLag = 0.06f;      // s : degrés de retard par °/s d'écart
                constexpr float HeadMaxAngle = 4.0f;  // °
                constexpr float Radians = std::numbers::pi_v<float> / 180.0f;
                const Math::Vector3f turn = scene.Get<ShipComponent>(ship).angularVelocity;
                m_headTurn = m_headTurn + (turn - m_headTurn) * (1.0f - std::exp(-static_cast<float>(deltaSeconds) / HeadSettle));
                Math::Vector3f lag = (m_headTurn - turn) * HeadLag;
                if (const float angle = Math::Length(lag); angle > HeadMaxAngle) {
                    lag = lag * (HeadMaxAngle / angle);
                }
                // Dans les axes du vaisseau, ramenée dans ceux du siège.
                if (const float angle = Math::Length(lag); angle > 1.0e-3f) {
                    const Math::Quaternionf shipRotation = scene.GetWorldRotation(ship);
                    head = seatRotation.Conjugate() * shipRotation * Math::Quaternionf::FromAxisAngle(lag, angle * Radians)
                         * shipRotation.Conjugate() * seatRotation;
                }
            }
            camera.SetRotation(seatRotation * head * Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, m_lookYaw)
                                 * Math::Quaternionf::FromAxisAngle({1.0f, 0.0f, 0.0f}, m_lookPitch));
            Aim(camera.GetForward()); // en se relevant, elle regarde où regardait le pilote
            m_followShown = -1.0f; // en ressortant, la caméra se replace d'un coup derrière le personnage
            m_hiddenPlayer = player;
            return;
        }
        m_lookYaw = 0.0f;
        m_lookPitch = 0.0f;
        m_headTurn = {};
        m_followPitch = std::clamp(m_followPitch, -FollowMaxPitch, FollowMaxPitch);
        camera.SetRotation(m_followFrame * Math::Quaternionf::FromYawPitchRoll(m_followYaw, m_followPitch, 0.0f));

        // Secousse : la vue seule tourne, une fois la caméra placée (elle ne se déplace pas autour du personnage).
        const Math::Vector2f kick = AdvanceKick(deltaSeconds);
        const auto shake = [&] {
            camera.SetRotation(m_followFrame * Math::Quaternionf::FromYawPitchRoll(m_followYaw + kick.x, m_followPitch + kick.y, 0.0f));
        };

        // Derrière le personnage, visant un peu sous le haut de sa tête.
        const auto* character = scene.TryGet<CharacterComponent>(player);
        const float eyeHeight = character ? character->height * 0.9f : 1.6f;
        Math::WorldPosition target = scene.GetWorldPosition(player);
        target += Math::Vector3d(m_followFrame.Rotate(Math::Vector3f{0.0f, eyeHeight, 0.0f}));

        if (m_firstPerson) {
            // Depuis ses yeux : rien entre la tête et la caméra, pas besoin de chercher les murs. Son ombre reste.
            camera.position = target;
            shake();
            m_followShown = 0.0f;
            m_hiddenPlayer = player;
            return;
        }

        // Un mur entre le personnage et la caméra : elle s'avance devant lui. Sphère un peu plus grosse que ce que
        // le plan proche découpe (0,1 m devant l'œil, écran 16/9 : 0,12 m au coin), pour ne jamais voir à travers.
        constexpr float CameraRadius = 0.2f;
        const Math::Vector3f back = camera.GetForward() * -1.0f;
        float free = engine.GetPhysics()->CastCamera(scene, player, target, back, m_followDistance, CameraRadius);
        // Porté par un ascenseur, il va entrer dans le puits : la caméra se rapproche avant, au lieu de sauter.
        constexpr float LiftAnticipation = 0.7f; // s
        const Math::Vector3f up = m_followFrame.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f});
        const float ahead = MeasureLift(scene, player, up, deltaSeconds) * LiftAnticipation;
        if (std::abs(ahead) > 0.1f && m_followShown > 0.0f) {
            Math::WorldPosition next = target;
            next += Math::Vector3d(up * ahead);
            const float soon = engine.GetPhysics()->CastCamera(scene, player, next, back, m_followDistance, CameraRadius);
            if (soon < m_followShown) {
                constexpr double EnterRate = 7.0; // par seconde
                m_followShown += (soon - m_followShown) * static_cast<float>(1.0 - std::exp(-EnterRate * deltaSeconds));
                free = std::min(free, m_followShown); // et elle ne ressort pas en même temps
            }
        }
        // Elle rentre d'un coup (sinon on verrait le mur de l'intérieur) et ressort en douceur (pas de bond quand
        // le mur ne cache plus rien, par exemple en passant une porte).
        if (m_followShown < 0.0f || free < m_followShown) {
            m_followShown = free;
        } else {
            constexpr double ReturnRate = 6.0; // par seconde : les deux tiers du chemin en 1/6 s
            m_followShown += (free - m_followShown) * static_cast<float>(1.0 - std::exp(-ReturnRate * deltaSeconds));
        }

        camera.position = target;
        camera.position += Math::Vector3d(back) * static_cast<double>(m_followShown);
        shake();
        // Caméra poussée contre la tête (dos au mur, sous une verrière) : on verrait l'intérieur du crâne, on ne
        // dessine plus le personnage (vue à la première personne), comme la vue cockpit.
        constexpr float HideDistance = 0.5f;
        if (m_followShown < HideDistance) {
            m_hiddenPlayer = player;
        }
    }

    float PlayerCamera::MeasureLift(const Scene& scene, Entity player, const Math::Vector3f& up, double deltaSeconds) {
        // À bord, dans le repère du vaisseau : son vol ne compte pas. Dehors, depuis l'image d'avant.
        const Entity ship = scene.GetShip(player);
        const Math::WorldPosition place = scene.GetWorldPosition(player);
        const double height = ship != NullEntity ? scene.Get<TransformComponent>(player).position.y
                                                 : Math::Dot(Math::Delta(m_liftPlace, place), Math::Vector3d(up));
        const double moved = ship != NullEntity ? height - m_liftHeight : height;
        const auto* character = scene.TryGet<CharacterComponent>(player);
        // Un saut ou une chute n'est pas un ascenseur ; un changement de repère ou une téléportation non plus.
        const bool carried = character && character->airTime <= 0.0f;
        const bool known = m_liftKnown && ship == m_liftShip && std::abs(moved) < 1.0;
        const float speed = known && carried && deltaSeconds > 0.0 ? static_cast<float>(moved / deltaSeconds) : 0.0f;
        constexpr double Settle = 0.08; // s : les pas de la physique ne tombent pas juste sur les images
        m_liftSpeed += (speed - m_liftSpeed) * static_cast<float>(1.0 - std::exp(-deltaSeconds / Settle));
        m_liftHeight = height;
        m_liftPlace = place;
        m_liftShip = ship;
        m_liftKnown = true;
        return m_liftSpeed;
    }

    void PlayerCamera::Kick(float pitch, float yaw) {
        // Ressort amorti au plus juste : lancé à cette vitesse, il monte exactement jusqu'à l'angle demandé.
        m_kickSpeed = m_kickSpeed + Math::Vector2f{yaw, pitch} * (KickRate * std::numbers::e_v<float>);
    }

    Math::Vector2f PlayerCamera::AdvanceKick(double deltaSeconds) {
        // Solution exacte : la même secousse à 30 comme à 144 images par seconde.
        const float time = static_cast<float>(deltaSeconds);
        const Math::Vector2f drive = m_kickSpeed + m_kick * KickRate;
        const float decay = std::exp(-KickRate * time);
        m_kick = (m_kick + drive * time) * decay;
        m_kickSpeed = drive * decay - m_kick * KickRate;
        return m_kick;
    }

    void PlayerCamera::Reset() {
        m_kick = {};
        m_kickSpeed = {};
        m_liftKnown = false;
        m_liftSpeed = 0.0f;
        m_followShown = -1.0f;
        m_followShip = NullEntity;
        m_followFrameSet = false;
        m_hiddenPlayer = NullEntity;
    }

    Math::Vector3f PlayerCamera::GetWalkForward() const {
        return m_followFrame.Rotate(Math::Vector3f{-std::sin(m_followYaw), 0.0f, -std::cos(m_followYaw)});
    }

    Math::Vector3f PlayerCamera::GetWalkRight() const {
        return m_followFrame.Rotate(Math::Vector3f{std::cos(m_followYaw), 0.0f, -std::sin(m_followYaw)});
    }
}
