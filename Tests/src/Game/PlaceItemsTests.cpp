// Objets du jeu dans le panneau Placer (Game/Module/src/PlaceItems.cpp) : le jeu les déclare, l'éditeur les construit
// sans connaître leurs composants.
#include "../Check.hpp"

#include "Navigation/Docking.hpp"
#include "Ship/LandingGear.hpp"
#include "Ship/Lift.hpp"
#include "Missions/MissionGiver.hpp"
#include "Combat/Turrets.hpp"
#include "Navigation/Warp.hpp"
#include "PlaceItems.hpp"
#include "Combat/Weapons.hpp"

#include "Flux/Core/EditorExtensions.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Interface.hpp"
#include "Flux/Scene/Components/Physics.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Scene.hpp"

#include <cstddef>
#include <iterator>
#include <string_view>

using namespace Flux;
using Game::HardpointComponent;
using Game::HealthComponent;
using Game::WeaponComponent;

namespace {
    template<typename T>
    std::size_t Count(const Scene& scene) {
        const auto view = scene.GetRegistry().view<const T>();
        return static_cast<std::size_t>(std::ranges::distance(view.begin(), view.end()));
    }

    // Construit l'objet comme l'éditeur : une entité à son nom, que build remplit.
    bool Build(const EditorExtensions& extensions, std::string_view label, Scene& scene, Entity& entity) {
        const PlaceItem* item = extensions.FindPlaceItem(label);
        CHECK(item != nullptr && item->build);
        entity = scene.CreateEntity(item->name);
        item->build(scene, entity);
        return true;
    }
}

bool RunPlaceItemsTests() {
    EditorExtensions extensions;
    Game::RegisterPlaceItems(extensions);
    CHECK(extensions.GetPlaceItems().size() == 9);
    CHECK(extensions.FindPlaceItem("Rien de tel") == nullptr);

    {
        Scene scene;
        Entity fighter = NullEntity;
        CHECK(Build(extensions, "Chasseur", scene, fighter));
        CHECK(scene.Get<ShipComponent>(fighter).turnRate.z == 130.0f);
        CHECK(scene.Get<HealthComponent>(fighter).health == 500.0f);
        CHECK(scene.TryGet<Game::WarpDriveComponent>(fighter) != nullptr);
        CHECK(Count<HardpointComponent>(scene) > 0 && Count<WeaponComponent>(scene) == Count<HardpointComponent>(scene));
        CHECK(Count<SeatComponent>(scene) == 1);
    }
    {
        // Second chasseur (aile volante) : deux canons fixes, un siège, train et verrière en entités enfants.
        Scene scene;
        Entity manta = NullEntity;
        CHECK(Build(extensions, "Chasseur Manta", scene, manta));
        CHECK(scene.Get<ShipComponent>(manta).turnRate.z == 130.0f);
        CHECK(scene.Get<HealthComponent>(manta).health == 400.0f);
        CHECK(scene.TryGet<Game::WarpDriveComponent>(manta) != nullptr);
        CHECK(Count<HardpointComponent>(scene) == 2 && Count<WeaponComponent>(scene) == 2);
        CHECK(Count<SeatComponent>(scene) == 1);
    }
    {
        // Maquette de station : immobile, quatre quais et un donneur de missions, placée à l'horizontale.
        Scene scene;
        Entity station = NullEntity;
        CHECK(Build(extensions, "Station (maquette)", scene, station));
        CHECK(!scene.Get<ShipComponent>(station).fallsWithoutPilot && !scene.TryGet<Game::WarpDriveComponent>(station));
        CHECK(Count<Game::DockComponent>(scene) == 4);
        CHECK(Count<Game::MissionGiverComponent>(scene) == 1);
        CHECK(extensions.FindPlaceItem("Station (maquette)")->level);
    }
    {
        Scene scene;
        Entity manta = NullEntity;
        CHECK(Build(extensions, "Chasseur Manta MK 7", scene, manta));
        CHECK(scene.TryGet<ShipComponent>(manta) && scene.TryGet<HealthComponent>(manta));
        CHECK(Count<SeatComponent>(scene) == 1 && Count<HardpointComponent>(scene) == 2 && Count<ThrusterComponent>(scene) == 2);
        // Train rentrant : ses roues sont ses enfants, le levier du cockpit le suit.
        CHECK(Count<Game::LandingGearComponent>(scene) == 1 && Count<Game::LandingGearLeverComponent>(scene) == 1);
        int wheels = 0;
        for (const Entity gear : scene.GetRegistry().view<const Game::LandingGearComponent>()) {
            CHECK(scene.GetParent(gear) == manta && scene.TryGet<AnimatorComponent>(gear));
            scene.ForEachChild(gear, [&](Entity wheel) { wheels += scene.TryGet<ColliderComponent>(wheel) ? 1 : 0; });
        }
        CHECK(wheels == 3);
        // Trois écrans, chacun tourné vers les yeux du pilote.
        CHECK(Count<WorldScreenComponent>(scene) == 3);
        const auto seats = scene.GetRegistry().view<const SeatComponent>();
        const Math::Vector3f eye = scene.Get<SeatComponent>(*seats.begin()).eye;
        for (const Entity entity : scene.GetRegistry().view<const WorldScreenComponent>()) {
            const TransformComponent& screen = scene.Get<TransformComponent>(entity);
            const Math::Vector3f toEye = Math::Normalize(eye - Math::Vector3f(screen.position));
            CHECK(Math::Dot(toEye, screen.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f})) > 0.85f); // à moins de 32°
        }
    }
    {
        // Frégate : plus lourde qu'un chasseur, deux sièges dont un seul pilote, quatre tourelles doubles, trois réacteurs.
        Scene scene;
        Entity frigate = NullEntity;
        CHECK(Build(extensions, "Frégate Bulwark", scene, frigate));
        CHECK(scene.Get<ShipComponent>(frigate).turnRate.z < 130.0f && scene.Get<HealthComponent>(frigate).health == 2000.0f);
        CHECK(scene.TryGet<Game::WarpDriveComponent>(frigate) != nullptr);
        CHECK(Count<HardpointComponent>(scene) == 4 && Count<WeaponComponent>(scene) == 8 && Count<ThrusterComponent>(scene) == 3);
        CHECK(Count<Game::TurretComponent>(scene) == 4);
        CHECK(Count<SeatComponent>(scene) == 2 && Count<InteriorComponent>(scene) == 2);
        int pilots = 0;
        for (const auto [entity, seat] : scene.GetRegistry().view<const SeatComponent>().each()) {
            pilots += seat.pilot ? 1 : 0;
            CHECK(seat.reach < 3.0f); // on ne s'assoit pas à travers la coque : on monte par l'ascenseur
        }
        CHECK(pilots == 1);
        CHECK(Count<Game::LiftComponent>(scene) == 1 && Count<Game::LiftHatchComponent>(scene) == 2);
        // Posée sur ses patins dès la première fois, avant l'arrivée de ses modèles.
        CHECK(extensions.FindPlaceItem("Frégate Bulwark")->foot > 5.0);
    }
    {
        // Cargo : sans siège (extérieur seulement), huit conteneurs, quatre de chaque côté. Un tir sur un conteneur abîme le cargo.
        Scene scene;
        Entity freighter = NullEntity;
        CHECK(Build(extensions, "Cargo Drover", scene, freighter));
        CHECK(scene.Get<ShipComponent>(freighter).fallsWithoutPilot && scene.TryGet<Game::WarpDriveComponent>(freighter));
        CHECK(Count<Game::LiftComponent>(scene) == 1 && Game::LandingGear::Find(scene, freighter));
        CHECK(Count<SeatComponent>(scene) == 0 && Count<ThrusterComponent>(scene) == 10 && Count<Game::TurretComponent>(scene) == 4);
        int port = 0;
        int starboard = 0;
        CHECK(Count<HealthComponent>(scene) == 1);
        for (const auto [entity, name] : scene.GetRegistry().view<const NameComponent>().each()) {
            if (!name.name.starts_with("Conteneur")) {
                continue;
            }
            CHECK(scene.GetParent(entity) == freighter && scene.TryGet<ColliderComponent>(entity) && scene.TryGet<ModelComponent>(entity));
            CHECK(Game::Weapons::FindTarget(scene, entity) == freighter);
            (scene.Get<TransformComponent>(entity).position.x < 0.0 ? port : starboard) += 1;
        }
        CHECK(port == 16 && starboard == 16);
    }
    {
        Scene scene;
        Entity station = NullEntity;
        CHECK(Build(extensions, "Station orbitale", scene, station));
        CHECK(Count<Game::DockComponent>(scene) > 0);
        CHECK(!extensions.FindPlaceItem("Station orbitale")->dropToGround);
        CHECK(extensions.FindPlaceItem("Station orbitale")->category == "Espace");
    }

    {
        // Tourelle seule, à poser sur n'importe quel vaisseau : l'emport est bien sous son socle.
        Scene scene;
        Entity turret = NullEntity;
        CHECK(Build(extensions, "Tourelle double", scene, turret));
        const Entity hardpoint = scene.FindByName("Canons");
        CHECK(hardpoint != NullEntity && Game::Turrets::Find(scene, hardpoint) == scene.TryGet<Game::TurretComponent>(turret));
        CHECK(Count<WeaponComponent>(scene) == 2);
    }

    extensions.Clear(); // déchargement du jeu
    CHECK(extensions.GetPlaceItems().empty());
    return true;
}
