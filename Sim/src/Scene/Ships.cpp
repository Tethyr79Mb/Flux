#include "Flux/Scene/Ships.hpp"

#include "Flux/Scene/Scene.hpp"
#include "Flux/Scene/Seats.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Flux::Ships {
    namespace {

        // Pilotage sur six axes, façon combat spatial avec assistance de vol. Le vaisseau garde sa vitesse dans le
        // monde (inertie) ; ses propulseurs, limités à ShipComponent::acceleration sur chaque axe, la ramènent vers
        // celle commandée : vers l'avant la vitesse de croisière (Z/S la changent, elle reste sans commande), sur les
        // côtés et en hauteur le glissement tant que les touches sont tenues, sinon zéro (il reste à sa hauteur). En
        // virage, il dérive donc avant de repartir vers son nez. Le frein vise l'arrêt complet. Lacet et tangage au manche
        // (ShipInput::stickYaw, le pointeur de la souris), roulis aux touches : des vitesses de rotation, que les
        // propulseurs prennent à ShipComponent::turnAcceleration (le vaisseau entre dans le virage et en ressort avec
        // son inertie, au lieu de suivre la souris comme une caméra). Posé au sol, il ne
        // fait que décoller : ni rotation ni déplacement à plat. Avec ShipComponent::levelAssist et une gravité
        // (ShipInput::up), le lacet tourne autour de la verticale du lieu (virer garde l'horizon à plat) et, sans
        // roulis commandé, les ailes reviennent à plat ; le tangage reste où le pilote le laisse (piquer pour se poser).
        constexpr float RetroFactor = 3.0f;          // poussée pour ralentir, en multiple de ShipComponent::acceleration
        constexpr float SpaceSlowdownTime = 5.0f;    // fonte de la vitesse du voyage après son arrêt (constante de temps, s)
        constexpr float AirSlowdownTime = 1.5f;
        constexpr float ThrottleRate = 2.5f;         // poussée des moteurs (flammes) : de coupés à fond en 0,4 s
        // Poussée montrée : à vitesse constante, à la vitesse max ; en prenant de la vitesse, à l'arrêt puis à la vitesse
        // max. Toujours nettement plus forte en accélérant.
        constexpr float CruiseThrottle = 0.5f;
        constexpr float StartThrottle = 0.75f;
        constexpr float AccelerationThrottle = 0.9f;
        // Mode voyage dans l'air (densité, 1 : au sol sur Terre) : entier en dessous de TravelAirStart (haute
        // atmosphère), de moins en moins rapide jusqu'à TravelAirEnd (environ 6 km d'altitude sur Terre), où il se coupe.
        constexpr float TravelAirStart = 0.02f;
        constexpr float TravelAirEnd = 0.25f;

        void Pilot(ShipComponent& ship, const Math::Quaternionf& rotation, double deltaSeconds, const ShipInput& input) {
            const float delta = static_cast<float>(deltaSeconds);
            if (delta <= 0.0f) {
                return; // pause
            }
            const auto approach = [](float& value, float target, float step) { value += std::clamp(target - value, -step, step); };

            // Mode voyage : allumé ou éteint par Tab, coupé par le frein ou au sol ; son régime y va en
            // ShipComponent::travelSpoolTime secondes.
            if (input.travel) {
                ship.travel = !ship.travel;
            }
            // Dans l'espace et la haute atmosphère : bridé à mesure que l'air s'épaissit, il s'y coupe dans l'air épais
            // (et ne s'y allume pas). Traverser l'atmosphère d'une grande planète ne se fait plus à la vitesse du vol
            // au ras du sol.
            if (input.brake || ship.grounded || input.air >= TravelAirEnd) {
                ship.travel = false;
            }
            const float spool = ship.travelSpoolTime > 0.0f ? delta / ship.travelSpoolTime : 1.0f;
            approach(ship.travelLevel, ship.travel ? 1.0f : 0.0f, spool);
            const float thick = std::clamp((input.air - TravelAirStart) / (TravelAirEnd - TravelAirStart), 0.0f, 1.0f);
            const float thin = 1.0f - thick * thick * (3.0f - 2.0f * thick);
            const float travel = 1.0f + (std::max(ship.travelFactor, 1.0f) - 1.0f) * ship.travelLevel * thin;

            // Rotation voulue : manche et roulis en fraction de la vitesse de rotation de chaque axe (le tiers en mode
            // voyage) ; la vitesse de rotation y va progressivement.
            const Math::Vector3f rate = ship.turnRate * (1.0f - 0.67f * ship.travelLevel);
            constexpr float Degrees = 180.0f / std::numbers::pi_v<float>; // vitesses de rotation en °/s
            Math::Vector3f turn{std::clamp(input.stickPitch, -1.0f, 1.0f) * rate.x,
                                std::clamp(input.stickYaw, -1.0f, 1.0f) * rate.y, // vers la gauche
                                -std::clamp(input.roll, -1.0f, 1.0f) * rate.z};  // +z : vers la gauche
            // En orbite, l'aide s'efface (level) : sinon, sorti d'une station, le vaisseau roulerait d'un coup pour se
            // caler sur l'horizon d'une planète à des centaines de km.
            const float level = ship.levelAssist && Math::Length(input.up) > 0.5f ? std::clamp(input.level, 0.0f, 1.0f) : 0.0f;
            if (level > 0.0f) {
                // Haut du lieu dans les axes du vaisseau. Le lacet tourne autour de lui (du haut du vaisseau sans aide).
                const Math::Vector3f up = rotation.Conjugate().Rotate(input.up);
                turn = Math::Vector3f{turn.x, 0.0f, turn.z}
                     + (Math::Vector3f{0.0f, 1.0f, 0.0f} * (1.0f - level) + up * level) * turn.y;
                if (input.roll == 0.0f) {
                    // Inclinaison : angle de l'aile droite au-dessus de l'horizon (sur le dos : au-delà de 90°).
                    // Indéfinie nez à la verticale : l'aide s'efface.
                    const float horizontal = std::sqrt(up.x * up.x + up.y * up.y);
                    const float weight = std::clamp((horizontal - 0.1f) / 0.3f, 0.0f, 1.0f);
                    const float bank = std::atan2(up.x, up.y);
                    turn.z -= bank * Degrees * ship.levelRate * level * weight * weight * (3.0f - 2.0f * weight);
                }
                turn.x = std::clamp(turn.x, -rate.x, rate.x);
                turn.y = std::clamp(turn.y, -rate.y, rate.y);
                turn.z = std::clamp(turn.z, -rate.z, rate.z);
            }
            // Courbure de la planète : à plat, le vaisseau tourne avec l'horizon qui défile sous lui (vitesse horizontale /
            // distance au centre). Sinon son nez, fixe dans l'espace, pique peu à peu vers le sol, d'autant plus vite
            // qu'il va vite (5° en 10 s à 5 km/s sur 600 km de rayon), et les propulseurs ne rattrapent pas la vitesse.
            // Pas en mode voyage : là, on vise librement à travers l'espace.
            Math::Vector3f carry{};
            if (level > 0.0f && Math::Length(input.planetUp) > 0.5f && input.planetCenter > 0.0f && !ship.grounded) {
                const Math::Vector3f up = rotation.Conjugate().Rotate(input.planetUp);
                carry = Math::Cross(up, ship.velocity) * (Degrees * level * (1.0f - ship.travelLevel) / input.planetCenter);
                turn = turn + carry;
            }
            if (ship.grounded) {
                turn = {};
                ship.angularVelocity = {};
            }
            const Math::Vector3f turnStep = ship.turnAcceleration * delta;
            approach(ship.angularVelocity.x, turn.x, turnStep.x);
            approach(ship.angularVelocity.y, turn.y, turnStep.y);
            approach(ship.angularVelocity.z, turn.z, turnStep.z);
            // Inertie : la physique tourne le vaisseau de cette rotation pendant l'image ; sa vitesse, dans ses axes,
            // tourne d'autant dans l'autre sens pour rester la même dans le monde. Sauf la part due à la courbure : la
            // vitesse tourne avec le vaisseau et reste parallèle au sol.
            const Math::Vector3f inertial = ship.angularVelocity - carry;
            if (const float angle = Math::Length(inertial) * delta / Degrees; angle > 0.0f) {
                ship.velocity = Math::Quaternionf::FromAxisAngle(inertial, angle).Conjugate().Rotate(ship.velocity);
            }

            // Dans l'air, la portance range la vitesse derrière le nez : virer ou cabrer change vraiment de direction.
            // Pas de traînée qui borne la vitesse : on fonce au ras du sol aussi vite que dans l'espace.
            const float air = std::max(input.air, 0.0f);
            // Boost : plus vite, plus fort, droit devant (sans effet en mode voyage, déjà plus rapide).
            const bool boosting = input.boost && !input.brake && !ship.grounded && ship.travelLevel == 0.0f;
            const float boost = boosting ? std::max(ship.boost, 1.0f) : 1.0f;
            const float acceleration = ship.acceleration * boost * travel;
            const float maxSpeed = ship.maxSpeed * travel;
            // En mode voyage, la vitesse suit le nez (comme dans l'air) : virer change vraiment de direction.
            float grip = std::min(1.0f, 2.0f * ship.travelLevel * delta);
            if (air > 0.0f) {
                grip = std::max(grip, std::min(1.0f, ship.airGrip * std::sqrt(air) * delta));
            }

            const float previousCruise = ship.cruiseSpeed;
            // Vitesse voulue, dans les axes du vaisseau. Boost et mode voyage foncent droit devant.
            if (input.brake || ship.grounded) {
                ship.cruiseSpeed = 0.0f;
            } else if (boosting) {
                ship.cruiseSpeed = std::min(std::max(ship.cruiseSpeed, 0.0f) + acceleration * delta, maxSpeed * boost);
            } else if (ship.travel) {
                ship.cruiseSpeed = std::min(std::max(ship.cruiseSpeed, 0.0f) + acceleration * delta, maxSpeed);
            } else {
                // S vers l'arrière ou Z en marche arrière : la vitesse de croisière baisse au rythme des rétrofusées.
                const bool retro = input.thrust * ship.cruiseSpeed < 0.0f;
                ship.cruiseSpeed = std::clamp(ship.cruiseSpeed + input.thrust * acceleration * (retro ? RetroFactor : 1.0f) * delta,
                                              -maxSpeed * 0.25f, maxSpeed);
            }
            // Un vaisseau sans glissement (strafeSpeed nul) n'en gagne pas.
            const float agile = !ship.grounded && ship.strafeSpeed > 0.0f ? std::clamp(input.agile, 0.0f, 1.0f) : 0.0f;
            const float strafeSpeed = std::lerp(ship.strafeSpeed, std::max(ship.strafeSpeed, ship.maxSpeed * ship.agileStrafe), agile);
            Math::Vector3f wanted{input.strafe * strafeSpeed, input.lift * strafeSpeed, -ship.cruiseSpeed};
            if (input.brake) {
                wanted = {};
            } else if (ship.grounded) {
                wanted = {0.0f, wanted.y, 0.0f}; // seulement décoller (ou appuyer sur le sol)
            }
            // Propulseurs, plus l'air qui rattrape une part de l'écart à chaque image.
            const float step = acceleration * delta;
            // Glissement vif : ne s'ajoute pas au boost ni au mode voyage, qui poussent déjà plus fort sur tous les axes.
            const float sideStep = std::max(step, ship.acceleration * std::lerp(1.0f, ship.agileThrust, agile) * delta);
            approach(ship.velocity.x, wanted.x, sideStep + std::abs(wanted.x - ship.velocity.x) * grip);
            approach(ship.velocity.y, wanted.y, sideStep + std::abs(wanted.y - ship.velocity.y) * grip);
            // Ralentir (S, frein) pousse plus fort qu'accélérer : les rétrofusées arrêtent le vaisseau en un tiers du
            // temps qu'il a mis à prendre sa vitesse.
            const bool slowing = std::abs(wanted.z) < std::abs(ship.velocity.z) && wanted.z * ship.velocity.z >= 0.0f;
            // Moteurs principaux (flammes des réacteurs) : à fond en boost et en mode voyage, forts pour prendre de la
            // vitesse vers l'avant, et en croisière d'autant plus que la vitesse est grande (on s'attend à voir
            // brûler un vaisseau qui file, même sans frottement à vaincre dans l'espace). Coupés pour ralentir, en
            // marche arrière et posé.
            float throttle = 0.0f;
            if (boosting || ship.travelLevel > 0.0f) {
                throttle = 1.0f;
            } else if (!ship.grounded && !input.brake && !slowing && ship.cruiseSpeed > 0.0f) {
                // Il accélère quand la vitesse voulue monte, ou qu'il est encore loin derrière elle. L'écart seul ne suffit
                // pas : la vitesse suit la consigne au même pas, 0,5 m/s par image au plus pour un Manta.
                const bool accelerating = ship.cruiseSpeed > previousCruise || wanted.z < ship.velocity.z - 0.5f;
                const float share = std::clamp(-ship.velocity.z / std::max(maxSpeed, 0.001f), 0.0f, 1.0f);
                throttle = accelerating ? std::lerp(StartThrottle, AccelerationThrottle, share) : CruiseThrottle * share;
            }
            approach(ship.throttle, throttle, ThrottleRate * delta);
            approach(ship.velocity.z, wanted.z, step * (slowing ? RetroFactor : 1.0f) + std::abs(wanted.z - ship.velocity.z) * grip);

            // Le mode voyage porte la vitesse au-delà de ce que tiennent les propulseurs : quand son régime retombe
            // (Tab, frein, entrée dans une atmosphère), l'excès fond de lui-même, en douceur dans l'espace (moitié en
            // 3,5 s), vite dans l'air (moitié en 1 s). Sinon les 1 000 m/s du voyage ne fondaient qu'à
            // ShipComponent::acceleration (une minute et demie) : entré trop vite dans l'atmosphère, le vaisseau filait
            // vers le sol sans répondre.
            const float normalSpeed = Math::Length(Math::Vector3f{strafeSpeed, strafeSpeed, ship.maxSpeed}) * std::max(ship.boost, 1.0f);
            if (const float speed = Math::Length(ship.velocity); speed > normalSpeed * travel) {
                const float slowdown = air > 0.0f ? AirSlowdownTime : SpaceSlowdownTime;
                const float limit = normalSpeed * travel + (speed - normalSpeed * travel) * std::exp(-delta / slowdown);
                ship.velocity = ship.velocity * (limit / speed);
            }
            // Vers une planète, il ne s'approche de sa limite pas plus vite que sa distance en ApproachTime secondes :
            // il ralentit à mesure qu'il arrive et y entre à sa vitesse normale ; dans l'air, c'est le mode voyage bridé
            // par la densité qui borne. Le long de la planète, rien ne change.
            if (Math::Length(input.planetUp) > 0.5f) {
                constexpr float ApproachTime = 3.0f;
                const Math::Vector3f up = rotation.Conjugate().Rotate(input.planetUp);
                const float closing = -Math::Dot(ship.velocity, up);
                const float allowed = std::max(air > 0.0f ? normalSpeed * travel : normalSpeed, std::max(input.planetDistance, 0.0f) / ApproachTime);
                if (closing > allowed) {
                    ship.velocity = ship.velocity + up * (closing - allowed);
                }
            }
        }
    }

    void Update(Scene& scene, std::span<const std::pair<Entity, ShipInput>> piloted, double deltaSeconds) {
        for (const auto& [entity, input] : piloted) {
            // Mené par le jeu (warp, pilote automatique) : sinon le pilote, sans gaz, le freinait plus fort que le
            // pilote automatique n'accélère (il sortait d'un hangar au pas).
            auto* ship = entity != NullEntity && scene.IsValid(entity) ? scene.TryGet<ShipComponent>(entity) : nullptr;
            if (ship && !ship->autopilot) {
                Pilot(*ship, scene.GetWorldRotation(entity), deltaSeconds, input);
            }
        }
        // Moteurs des vaisseaux que personne ne pilote : ils se coupent (flammes éteintes une fois arrêtés).
        const float step = ThrottleRate * static_cast<float>(std::max(deltaSeconds, 0.0));
        for (const auto [entity, ship] : scene.GetRegistry().view<ShipComponent>().each()) {
            if (!std::ranges::contains(piloted, entity, &std::pair<Entity, ShipInput>::first)) {
                ship.throttle = std::max(ship.throttle - step, 0.0f);
            }
        }
    }

    void Update(Scene& scene, Entity piloted, double deltaSeconds, const ShipInput& input) {
        const std::pair<Entity, ShipInput> ship{piloted, input};
        Update(scene, std::span(&ship, piloted != NullEntity ? 1 : 0), deltaSeconds);
    }

    float GetSurge(const ShipComponent& ship) {
        const float cruise = CruiseThrottle * std::clamp(-ship.velocity.z / std::max(ship.maxSpeed, 0.001f), 0.0f, 1.0f);
        return std::clamp((ship.throttle - cruise) / (AccelerationThrottle - CruiseThrottle), 0.0f, 1.0f);
    }

    Entity GetPilotedShip(const Scene& scene, Entity player) {
        const Entity seat = Seats::GetPilotSeat(scene, player);
        return seat != NullEntity ? scene.GetShip(seat) : NullEntity;
    }

    float GetLevelWeight(double boundary) {
        constexpr double Full = 2000.0;  // m au-dessus de la limite : aide entière en dessous
        constexpr double None = 10000.0; // plus d'aide au-dessus
        const float away = static_cast<float>(std::clamp((boundary - Full) / (None - Full), 0.0, 1.0));
        return 1.0f - away * away * (3.0f - 2.0f * away);
    }

    Math::Vector3f GetWorldVelocity(const Scene& scene, Entity entity) {
        const Entity ship = scene.TryGet<ShipComponent>(entity) ? entity : scene.GetShip(entity);
        const ShipComponent* component = ship != NullEntity ? scene.TryGet<ShipComponent>(ship) : nullptr;
        return component ? scene.GetWorldRotation(ship).Rotate(component->velocity) : Math::Vector3f{};
    }
}
