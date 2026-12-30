#include "Missions/MissionMap.hpp"

#include "Missions/MissionGiver.hpp"
#include "Missions/Missions.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Scene/Components/Planet.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/HudText.hpp>

#include <chrono>
#include <limits>
#include <string>
#include <utility>

namespace Game {
    using namespace Flux;
    using Math::Vector3d;

    namespace {
        constexpr int PlanetImageSize = 512;
        constexpr double PlanetReach = 5.0; // rayons : plus loin, la station n'est plus « autour » de la planète

        // Planète autour de laquelle se trouve ce point.
        Entity FindPlanetAround(const Scene& scene, const Math::WorldPosition& point) {
            Entity nearest = NullEntity;
            double best = std::numeric_limits<double>::max();
            for (const auto [entity, planet] : scene.GetRegistry().view<const PlanetComponent>().each()) {
                const double distance = Math::Length(Math::Delta(scene.GetWorldPosition(entity), point));
                if (distance < best && distance < PlanetReach * static_cast<double>(planet.radius)) {
                    best = distance;
                    nearest = entity;
                }
            }
            return nearest;
        }

        std::string NameOf(const Scene& scene, Entity entity) {
            const auto* name = scene.TryGet<NameComponent>(entity);
            return name ? name->name : std::string{};
        }

        Entity FindEnemy(const Scene& scene, const ActiveMission& mission) {
            for (const MissionGroup& group : mission.groups) {
                for (const Entity member : group.members) {
                    if (scene.IsValid(member)) {
                        return member;
                    }
                }
            }
            return NullEntity;
        }
    }

    void MissionMap::PollPlanet(Renderer& renderer) {
        if (!m_drawing.valid() || m_drawing.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        const ImageData image = m_drawing.get();
        if (std::exchange(m_outdated, false)) {
            return;
        }
        // La même texture sert toujours : elles sont gardées jusqu'à la fermeture du jeu.
        if (!m_texture) {
            m_texture = renderer.CreateTexture(image);
            m_ready = m_texture.has_value();
        } else {
            m_ready = renderer.UpdateTexture(m_texture->id, image);
        }
    }

    void MissionMap::Draw(Engine& engine, UI::DrawList& list, const UI::Rect& area, const UI::Style& style, const ActiveMission& mission,
                          Entity station, ModelHolograms& holograms, double seconds) {
        const Scene& scene = engine.GetScene();
        if (!scene.IsValid(station)) {
            return;
        }
        const Math::WorldPosition stationPlace = scene.GetWorldPosition(station);
        Subject subject{.mission = mission.id, .station = station, .planet = FindPlanetAround(scene, stationPlace), .steps = {}};
        const Math::WorldPosition origin = subject.planet != NullEntity ? scene.GetWorldPosition(subject.planet) : stationPlace;
        const Math::WorldPosition eye = engine.GetCamera().position;

        MapPicture picture;
        std::vector<Vector3d> places; // des buts, depuis origin
        for (std::size_t i = 0; i < mission.steps.size(); ++i) {
            const MissionStepState& state = mission.steps[i];
            if (state.status != MissionStepState::Status::Active) {
                continue;
            }
            std::optional<MissionObjective> objective = mission.graph->steps[i].node->Describe(scene, mission, state, eye);
            if (!objective || !objective->marker) {
                continue;
            }
            subject.steps.push_back(i);
            places.push_back(Math::Delta(origin, *objective->marker));
            // Les phrases de l'objectif sont dans la liste à côté ; la carte n'a de place que pour un nom.
            picture.marks.push_back({.position = {}, .label = objective->enemy ? "Ennemis" : "Objectif",
                                     .value = FormatDistance(objective->distance), .enemy = objective->enemy});
        }

        const Vector3d fromCenter = Math::Delta(origin, stationPlace);
        if (subject != m_subject) {
            m_subject = std::move(subject);
            m_view = MakeHologramView(fromCenter, places.empty() ? fromCenter : places.front());
            m_ready = false;
            m_outdated = m_drawing.valid();
        }
        PollPlanet(engine.GetRenderer());
        if (m_subject.planet != NullEntity) {
            const PlanetComponent& planet = scene.Get<PlanetComponent>(m_subject.planet);
            if (!m_ready && !m_drawing.valid()) {
                const auto* craters = scene.TryGet<CraterComponent>(m_subject.planet);
                m_drawing = std::async(std::launch::async,
                                       [planet, craters = craters ? std::optional(*craters) : std::nullopt,
                                        rotation = scene.GetWorldRotation(m_subject.planet), view = m_view] {
                    return DrawPlanetHologram(planet, craters ? &*craters : nullptr, rotation, view, PlanetImageSize);
                });
            }
            picture.planetRadius = planet.radius;
            picture.planetName = NameOf(scene, m_subject.planet);
            if (m_ready) {
                picture.planetImage = m_texture;
            }
        }
        for (std::size_t i = 0; i < places.size(); ++i) {
            picture.marks[i].position = m_view.Project(places[i]);
        }
        picture.stationName = NameOf(scene, station);
        picture.station = m_view.Project(fromCenter);
        picture.player = m_view.Project(Math::Delta(origin, eye));
        picture.stationImage = holograms.Get(engine, station, ModelHolograms::Framing::Whole);
        if (const Entity enemy = FindEnemy(scene, mission); enemy != NullEntity) {
            picture.enemyImage = holograms.Get(engine, enemy, ModelHolograms::Framing::Whole);
        }
        DrawMissionMap(list, area, style, picture, seconds);
    }
}
