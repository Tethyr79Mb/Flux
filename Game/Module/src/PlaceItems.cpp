// Objets du jeu dans le panneau Placer de l'éditeur : chasseurs armés (Chasseur et Manta), cible, stations à quais et donneur de missions.
// Ils utilisent des composants du jeu (emports, armes, quais, missions), que l'éditeur ne connaît pas.
#include "PlaceItems.hpp"

#include "Navigation/Docking.hpp"
#include "Ship/LandingGear.hpp"
#include "Ship/Lift.hpp"
#include "Missions/MissionGiver.hpp"
#include "Combat/Turrets.hpp"
#include "Navigation/Warp.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Core/EditorExtensions.hpp>
#include <Flux/Scene/Components/Audio.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Interface.hpp>
#include <Flux/Scene/Components/Physics.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Scene.hpp>

#include <cstdint>
#include <numbers>
#include <string>
#include <string_view>

namespace Game {
    using namespace Flux;

    namespace {
        constexpr double FighterDistance = 32.0; // m de la caméra : le chasseur fait 20 m de long et 15 m d'envergure
        constexpr double FrigateDistance = 60.0; // la frégate fait 36 m de long et 28 m de large
        constexpr double FrigateFoot = 5.17;     // de ses patins au plancher du cockpit
        constexpr double FreighterDistance = 170.0; // le cargo fait 134 m de long
        constexpr double FreighterFoot = 16.0;      // de ses patins à son origine
        constexpr double StationDistance = 250.0; // la station fait 142 x 31 x 119 m
        constexpr double OrbitalStationDistance = 600.0; // de la porte du hangar du joueur ; la tour fait 4 km de haut

        // Tourelle double (modèle du projet, dans Modeles/Tourelles), pour tous les vaisseaux : 2,7 m de large, origine
        // sur la coque, +y vers l'extérieur, canons vers -z au repos. Le socle tourne, les canons montent et descendent.
        void AddTwinTurret(Scene& scene, Entity mount, std::int32_t group) {
            scene.Add<TurretComponent>(mount);
            // Une boule, la même quel que soit l'azimut.
            ColliderComponent& collider = scene.Add<ColliderComponent>(mount);
            collider.shape = ColliderShape::Sphere;
            collider.radius = 1.2f;
            collider.center = {0.0f, 0.4f, 0.0f};
            const Entity base = scene.CreateEntity("Socle", mount);
            scene.Add<ModelComponent>(base).model = "Modeles/Tourelles/Tourelle-double-socle.glb";
            const Entity hardpoint = scene.CreateEntity("Canons", base);
            scene.Get<TransformComponent>(hardpoint).position = {0.0, 0.92, -0.05}; // axe des tourillons
            scene.Add<ModelComponent>(hardpoint).model = "Modeles/Tourelles/Tourelle-double-canons.glb";
            scene.Add<HardpointComponent>(hardpoint, HardpointComponent{.kind = WeaponKind::Gun, .size = 2});
            // Une arme par canon : les balles partent des deux bouches.
            for (const double x : {-0.92, 0.92}) {
                const Entity weapon = scene.CreateEntity("Canon", hardpoint);
                scene.Get<TransformComponent>(weapon).position.x = x;
                WeaponComponent& arms = scene.Add<WeaponComponent>(weapon);
                arms.kind = WeaponKind::Gun;
                arms.size = 2;
                arms.group = group;
                arms.muzzle = 4.1f;
                arms.fireRate = 4.0f;
                arms.damage = 12.5f;
                // Plus large qu'un canon fixe (10°) : en vue extérieure, la caméra plonge de 11° et une cible droit
                // devant ne se verrouillait pas.
                arms.lockAngle = 20.0f;
            }
        }

        // Chasseur monoplace (modèle du projet, dans Modeles/Chasseur) : coque affichée et collision en maillage
        // simplifié, verrière solide (personnages et caméra s'y arrêtent), poste de pilotage. Origine du vaisseau :
        // le plancher du cockpit, l'avant vers -z ; les roues touchent le sol 2,3 m plus bas. Pas de soute : F à moins
        // de 10 m du siège met directement aux commandes ; en se relevant, le pilote se retrouve au sol, devant l'aile
        // gauche.
        void AddFighter(Scene& scene, Entity ship) {
            const Entity hull = scene.CreateEntity("Coque", ship);
            scene.Add<ModelComponent>(hull).model = "Modeles/Chasseur/Chasseur.glb";
            ColliderComponent& collider = scene.Add<ColliderComponent>(hull);
            collider.shape = ColliderShape::Mesh;
            collider.mesh = "Modeles/Chasseur/Chasseur-collision.glb";
            // Liseré bleu froid sur les bords de la silhouette, qui la détache du fond spatial.
            RimLightComponent& rim = scene.Add<RimLightComponent>(hull);
            rim.intensity = 0.8f;
            rim.sharpness = 4.0f;
            // La verrière arrête aussi les personnages (pas seulement la caméra) : on ne tombe pas dans le cockpit
            // depuis le nez, et on n'en sort pas en sautant. Le pilote n'y touche pas : assis, il est hors physique.
            const Entity glass = scene.CreateEntity("Verrière", ship);
            ColliderComponent& glassCollider = scene.Add<ColliderComponent>(glass);
            glassCollider.shape = ColliderShape::Mesh;
            glassCollider.mesh = "Modeles/Chasseur/Chasseur-verriere.glb";
            // Train d'atterrissage : la collision simplifiée s'arrête au ventre (1,97 m sous l'origine), les roues
            // descendent à 2,3 m. Une boîte par jambe, pour qu'il se pose sur ses roues.
            struct Gear { const char* name; Math::Vector3f center; Math::Vector3f size; };
            for (const Gear& gear : {Gear{"Train avant", {0.0f, -2.1f, 1.6f}, {0.3f, 0.4f, 0.6f}},
                                     Gear{"Train gauche", {-2.4f, -2.1f, 10.0f}, {0.7f, 0.4f, 0.6f}},
                                     Gear{"Train droit", {2.4f, -2.1f, 10.0f}, {0.7f, 0.4f, 0.6f}}}) {
                const Entity leg = scene.CreateEntity(gear.name, ship);
                scene.Get<TransformComponent>(leg).position = {gear.center.x, gear.center.y, gear.center.z};
                scene.Add<ColliderComponent>(leg).size = gear.size;
            }
            // Levier du train, au bout gauche du tableau de bord : pièce à part (origine sur le pivot, axe x local),
            // posée en bas (train sorti) ; le jeu le relèvera en le tournant autour de son x quand le train rentrera.
            const Entity lever = scene.CreateEntity("Levier du train", ship);
            TransformComponent& leverTransform = scene.Get<TransformComponent>(lever);
            leverTransform.position = {-0.8786, 0.5627, -0.305};
            leverTransform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, 68.0f * std::numbers::pi_v<float> / 180.0f);
            scene.Add<ModelComponent>(lever).model = "Modeles/Raie/Raie-levier-train.glb";
            const Entity seat = scene.CreateEntity("Poste de pilotage", ship);
            // Le cockpit est tout à l'avant (3,6 m derrière le nez) et l'origine est sous les hanches du pilote.
            SeatComponent& component = scene.Add<SeatComponent>(seat);
            component.pilot = true;
            component.reach = 10.0f;
            component.exit = {-3.5f, -2.3f, 1.4f};
            // Tête du pilote calée contre l'appui-tête incliné : assez haut et en arrière pour voir le tableau de bord
            // (1 à 1,5 m devant, sous la ligne des yeux) et le nez par la verrière.
            component.eye = {0.0f, 1.15f, 0.2f};
            // Bruit des moteurs, à l'arrière (tuyères) : plus fort et plus aigu avec la vitesse.
            const Entity engines = scene.CreateEntity("Moteurs", ship);
            scene.Get<TransformComponent>(engines).position = {0.0, 1.2, 15.0};
            SoundComponent& sound = scene.Add<SoundComponent>(engines);
            sound.file = "Sons/Reacteur.wav";
            sound.loop = true;
            sound.followShipSpeed = true;
            sound.minDistance = 6.0f;
            sound.maxDistance = 150.0f;
            // Flamme de la tuyère (rectangle bleu au bout du bloc moteur, sa face arrière à z 16,12) ; suit la poussée.
            const Entity thruster = scene.CreateEntity("Réacteur", ship);
            scene.Get<TransformComponent>(thruster).position = {0.0, 1.695, 16.13};
            ThrusterComponent& flame = scene.Add<ThrusterComponent>(thruster);
            flame.width = 2.3f;
            flame.height = 0.75f;
            // Armes, chacune sur son emport et avec son modèle (pièces sorties de Chasseur.glb par armes.py, origine
            // sur le pivot) : le Gatling sous le nez (centre de la boule), les autocanons sous les racines d'aile
            // (milieu de la culasse) et deux lance-missiles sous les ailes.
            struct Mount
            {
                const char* name;
                const char* weapon;
                const char* model;
                Math::Vector3d position;
                WeaponKind kind;
                std::int32_t size;
                float cone;
                float muzzle;
                std::int32_t group; // touche de tir
            };
            constexpr const char* Gatling = "Modeles/Chasseur/Gatling-MK1.glb";
            constexpr const char* Autocanon = "Modeles/Chasseur/Autocanon-MK1.glb";
            constexpr const char* Missiles = "Modeles/Chasseur/Lance-missiles.glb";
            for (const Mount& mount :
                 {Mount{"Emport du nez", "Gatling MK1", Gatling, {0.0, -1.55, -1.2}, WeaponKind::Gun, 2, 30.0f, 3.05f, 1},
                  Mount{"Emport ventral gauche", "Autocanon MK1", Autocanon, {-1.5, -1.06, 7.2}, WeaponKind::Gun, 1, 5.0f, 1.61f, 2},
                  Mount{"Emport ventral droit", "Autocanon MK1", Autocanon, {1.5, -1.06, 7.2}, WeaponKind::Gun, 1, 5.0f, 1.61f, 2},
                  Mount{"Emport d'aile gauche", "Lance-missiles", Missiles, {-5.0, -1.3, 9.5}, WeaponKind::Missile, 2, 0.0f, 0.85f, 3},
                  Mount{"Emport d'aile droit", "Lance-missiles", Missiles, {5.0, -1.3, 9.5}, WeaponKind::Missile, 2, 0.0f, 0.85f, 3}}) {
                const Entity hardpoint = scene.CreateEntity(mount.name, ship);
                scene.Get<TransformComponent>(hardpoint).position = mount.position;
                scene.Add<HardpointComponent>(hardpoint, HardpointComponent{.kind = mount.kind, .size = mount.size});
                const Entity weapon = scene.CreateEntity(mount.weapon, hardpoint);
                scene.Add<ModelComponent>(weapon).model = mount.model;
                WeaponComponent& arms = scene.Add<WeaponComponent>(weapon);
                arms.kind = mount.kind;
                arms.size = mount.size;
                arms.cone = mount.cone;
                arms.muzzle = mount.muzzle;
                arms.group = mount.group;
                if (mount.size >= 2 && mount.kind == WeaponKind::Gun) {
                    arms.fireRate = 12.0f; // Gatling à six tubes
                }
                if (mount.kind == WeaponKind::Missile) {
                    // Quatre tubes ; plus lent qu'un obus mais guidé, deux missiles détruisent une Cible.
                    arms.ammo = 4;
                    arms.fireRate = 1.0f;
                    arms.projectileSpeed = 400.0f;
                    arms.range = 4000.0f;
                    arms.damage = 60.0f;
                    arms.color = {1.0f, 0.85f, 0.6f};
                }
            }
        }

        // Chasseur « Manta » (nom de code Raie ; modèle du projet, dans Modeles/Raie ; scripts Blender dans Modeles/Chasseur2 et Modeles/Raie-tuyeres des fichiers
        // du projet) : aile volante de 14 m de long et 18,8 m d'envergure, sans dérive. Origine : le siège du pilote,
        // l'avant vers -z ; les roues touchent le sol 1,66 m plus bas. Train et verrière sont des modèles à part pour
        // pouvoir les animer : le train (squelette, animation « Rentrer ») rentre et sort avec G, la verrière a son origine sur sa charnière arrière (elle s'ouvrira en tournant autour de x).
        // « version » : ce qui change d'un Manta à l'autre ; train, siège, canons et roues sont communs.
        struct MantaVersion
        {
            std::string_view files; // début du chemin des modèles : + ".glb", "-loin.glb", "-collision.glb"…
            Math::Vector3d nozzle;  // sortie de la tuyère droite ; la gauche est en face
            float flameWidth;
            float flameHeight;
            float flameYaw; // degrés, vers l'extérieur : une sortie coupée en biais, comme son carénage
            Math::Vector3d lever; // pivot du levier du train, contre la paroi du tableau de bord
            float leverYaw;       // degrés
        };
        // Deux tuyères rondes à volets (sortie de 0,84 m de diamètre à z 11,2).
        constexpr MantaVersion Manta{.files = "Modeles/Raie/Raie", .nozzle = {0.92, 0.04, 11.21}, .flameWidth = 0.8f, .flameHeight = 0.8f, .flameYaw = 0.0f,
                                     .lever = {-0.8786, 0.5627, -0.305}, .leverYaw = 68.0f};
        // MK 7, variante de Bruno (2026-12-22) : tuyères rectangulaires, plus écartées, et tableau de bord à trois écrans.
        constexpr MantaVersion MantaMk7{.files = "Modeles/Raie-MkVII/Raie-MkVII", .nozzle = {1.38, 0.04, 11.1}, .flameWidth = 1.65f,
                                        .flameHeight = 0.52f, .flameYaw = 12.7f, .lever = {-0.742, 0.628, -0.158}, .leverYaw = 73.2f};

        void AddManta(Scene& scene, Entity ship, const MantaVersion& version) {
            const auto file = [&](std::string_view end) { return std::string(version.files).append(end); };
            const Entity hull = scene.CreateEntity("Coque", ship);
            ModelComponent& model = scene.Add<ModelComponent>(hull);
            model.model = file(".glb");
            model.farModel = file("-loin.glb"); // 5 000 à 6 000 triangles, au lieu de 65 000 à 100 000 avec les volets
            model.farDistance = 1500.0f;
            ColliderComponent& collider = scene.Add<ColliderComponent>(hull);
            collider.shape = ColliderShape::Mesh;
            collider.mesh = file("-collision.glb");
            RimLightComponent& rim = scene.Add<RimLightComponent>(hull);
            rim.intensity = 0.8f;
            rim.sharpness = 4.0f;
            const Entity glass = scene.CreateEntity("Verrière", ship);
            scene.Get<TransformComponent>(glass).position = {0.0, 1.5605, 2.48}; // charnière, derrière la vitre
            scene.Add<ModelComponent>(glass).model = file("-verriere-mobile.glb");
            // Collision de la verrière fermée, dans le repère du vaisseau (comme pour le Chasseur).
            const Entity glassStop = scene.CreateEntity("Verrière (collision)", ship);
            ColliderComponent& glassCollider = scene.Add<ColliderComponent>(glassStop);
            glassCollider.shape = ColliderShape::Mesh;
            glassCollider.mesh = file("-verriere.glb");
            // Volets des tuyères : modèle animé à part (clip « Ouvrir », 0 s fermés, 1 s ouverts) pour que la coque reste
            // un modèle fixe (paquets, LOD, reflets en ray tracing). Posés fermés ; le jeu les ouvrira avec la poussée.
            const Entity nozzles = scene.CreateEntity("Volets des tuyères", ship);
            scene.Add<ModelComponent>(nozzles).model = file("-tuyeres.glb");
            const Entity gear = scene.CreateEntity("Train d'atterrissage", ship);
            scene.Add<ModelComponent>(gear).model = "Modeles/Raie/Raie-train.glb";
            // Rentre et sort avec G (LandingGear), qui mène l'animation : elle n'avance pas seule.
            AnimatorComponent& gearAnimator = scene.Add<AnimatorComponent>(gear);
            gearAnimator.animation = "Rentrer";
            gearAnimator.loop = false;
            gearAnimator.speed = 0.0f;
            scene.Add<LandingGearComponent>(gear);
            // Une boîte par roue (roulette avant sous le nez, jambes principales sous l'aile), pour se poser dessus ;
            // enfants du train : sans collision quand il est rentré.
            struct Wheel { const char* name; Math::Vector3f center; Math::Vector3f size; };
            for (const Wheel& wheel : {Wheel{"Roue avant", {0.0f, -1.46f, -1.0f}, {0.3f, 0.4f, 0.6f}},
                                       Wheel{"Roue gauche", {-2.4f, -1.46f, 5.9f}, {0.5f, 0.4f, 0.7f}},
                                       Wheel{"Roue droite", {2.4f, -1.46f, 5.9f}, {0.5f, 0.4f, 0.7f}}}) {
                const Entity leg = scene.CreateEntity(wheel.name, gear);
                scene.Get<TransformComponent>(leg).position = {wheel.center.x, wheel.center.y, wheel.center.z};
                scene.Add<ColliderComponent>(leg).size = wheel.size;
            }
            // Levier du train, au bout gauche du tableau de bord : pièce à part (origine sur le pivot, axe x local),
            // posée en bas (train sorti) ; tourné autour de son x quand le train rentre.
            const Entity lever = scene.CreateEntity("Levier du train", ship);
            TransformComponent& leverTransform = scene.Get<TransformComponent>(lever);
            leverTransform.position = version.lever;
            leverTransform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, version.leverYaw * std::numbers::pi_v<float> / 180.0f);
            scene.Add<ModelComponent>(lever).model = "Modeles/Raie/Raie-levier-train.glb";
            scene.Add<LandingGearLeverComponent>(lever);
            const Entity seat = scene.CreateEntity("Poste de pilotage", ship);
            SeatComponent& component = scene.Add<SeatComponent>(seat);
            component.pilot = true;
            component.reach = 10.0f;
            // En se relevant, le pilote se retrouve au sol devant le nez, côté gauche (sous l'aile, il n'y a que 1,3 m).
            component.exit = {-1.0f, -1.66f, -4.5f};
            // Œil sur les yeux du personnage assis (pose « Assis ») : vue 15° sous l'horizon au centre, 20° sur les côtés ;
            // les écrans du tableau de bord, plus bas, se voient en baissant la tête.
            component.eye = {0.0f, 1.21f, -0.15f};
            const Entity engines = scene.CreateEntity("Moteurs", ship);
            scene.Get<TransformComponent>(engines).position = {0.0, 0.1, 9.5};
            SoundComponent& sound = scene.Add<SoundComponent>(engines);
            sound.file = "Sons/Reacteur.wav";
            sound.loop = true;
            sound.followShipSpeed = true;
            sound.minDistance = 6.0f;
            sound.maxDistance = 150.0f;
            for (const double x : {-version.nozzle.x, version.nozzle.x}) {
                const Entity thruster = scene.CreateEntity(x < 0.0 ? "Réacteur gauche" : "Réacteur droit", ship);
                TransformComponent& exit = scene.Get<TransformComponent>(thruster);
                exit.position = {x, version.nozzle.y, version.nozzle.z};
                const float yaw = (x < 0.0 ? -version.flameYaw : version.flameYaw) * std::numbers::pi_v<float> / 180.0f;
                exit.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, yaw);
                ThrusterComponent& flame = scene.Add<ThrusterComponent>(thruster);
                flame.width = version.flameWidth;
                flame.height = version.flameHeight;
            }
            // Deux canons fixes dans les emplantures (pas de modèle d'arme : le tube fait partie de la coque) ; l'emport
            // est sur la bouche du tube.
            for (const double x : {-1.9, 1.9}) {
                const Entity hardpoint = scene.CreateEntity(x < 0.0 ? "Canon gauche" : "Canon droit", ship);
                scene.Get<TransformComponent>(hardpoint).position = {x, 0.021, -1.81};
                scene.Add<HardpointComponent>(hardpoint, HardpointComponent{.kind = WeaponKind::Gun, .size = 1});
                const Entity weapon = scene.CreateEntity("Canon de 20 mm", hardpoint);
                WeaponComponent& arms = scene.Add<WeaponComponent>(weapon);
                arms.kind = WeaponKind::Gun;
                arms.size = 1;
                arms.cone = 0.0f;
                arms.muzzle = 0.0f;
                arms.group = 1;
            }
        }

        // Les trois écrans du tableau de bord du MK 7, 3 mm devant leur dalle de verre (éteinte dans le modèle).
        void AddMantaScreens(Scene& scene, Entity ship) {
            struct Screen { const char* name; const char* file; Math::Vector3d center; float yaw; float tilt; float width; float height; };
            constexpr float Radians = std::numbers::pi_v<float> / 180.0f;
            for (const Screen& screen :
                 {Screen{"Écran de navigation", "Interfaces/Cockpit/MantaNavigation.fluxui", {-0.4067, 0.6757, -0.595}, 17.5f, -22.8f, 0.244f, 0.272f},
                  Screen{"Écran de vol", "Interfaces/Cockpit/MantaVol.fluxui", {0.0, 0.6757, -0.6465}, 0.0f, -23.75f, 0.426f, 0.275f},
                  Screen{"Écran des systèmes", "Interfaces/Cockpit/MantaMoteurs.fluxui", {0.4067, 0.6757, -0.595}, -17.5f, -22.8f, 0.244f, 0.272f}}) {
                const Entity entity = scene.CreateEntity(screen.name, ship);
                TransformComponent& transform = scene.Get<TransformComponent>(entity);
                transform.position = screen.center;
                transform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, screen.yaw * Radians)
                                     * Math::Quaternionf::FromAxisAngle({1.0f, 0.0f, 0.0f}, screen.tilt * Radians);
                WorldScreenComponent& component = scene.Add<WorldScreenComponent>(entity);
                component.file = screen.file;
                component.width = screen.width;
                component.height = screen.height;
                component.resolution = 768;
            }
        }

        // Ascenseur du sas : la seule entrée. Plateforme de 2,2 m sur quatre câbles, deux trappes sous le ventre, 5 m de
        // course jusqu'au sol. On y entre par l'avant ou par l'arrière, entre ses garde-corps.
        void AddBulwarkLift(Scene& scene, Entity frigate) {
            const Entity lift = scene.CreateEntity("Ascenseur", frigate);
            scene.Get<TransformComponent>(lift).position = {0.0, 0.0, 19.1};
            LiftComponent& component = scene.Add<LiftComponent>(lift);
            component.travel = static_cast<float>(FrigateFoot);
            component.width = 2.18f;
            component.depth = 2.18f;
            component.thickness = 0.14f;
            component.reach = 4.0f;
            const Entity platform = scene.CreateEntity("Plateforme", lift);
            scene.Add<ModelComponent>(platform).model = "Modeles/Bulwark/Bulwark-plateforme.glb";
            ColliderComponent& deck = scene.Add<ColliderComponent>(platform);
            deck.size = {2.18f, 0.14f, 2.18f};
            deck.center = {0.0f, -0.07f, 0.0f};
            deck.movable = true;
            for (const double x : {-1.0, 1.0}) {
                const Entity rail = scene.CreateEntity("Garde-corps", platform);
                scene.Get<TransformComponent>(rail).position = {x, 0.52, 0.0};
                ColliderComponent& bar = scene.Add<ColliderComponent>(rail);
                bar.size = {0.05f, 1.04f, 1.8f};
                bar.movable = true;
            }
            // Le puits : sans lui, le ciel l'éclairait en bleu à travers la coque. Un peu au-dessus du sol du sas, dont le
            // volume prend la suite ; fondu en bas, trappes ouvertes sur le jour.
            const Entity well = scene.CreateEntity("Volume du puits", lift);
            scene.Get<TransformComponent>(well).position = {0.0, -1.3, 0.0};
            InteriorComponent& shade = scene.Add<InteriorComponent>(well);
            shade.size = {2.8f, 3.1f, 2.8f};
            shade.luminance = 60.0f;
            shade.fade = 0.25f;
            shade.maxEv100 = 14.0f; // comme le sas
            const Entity cables = scene.CreateEntity("Câbles", lift);
            scene.Add<ModelComponent>(cables).model = "Modeles/Bulwark/Bulwark-cables.glb";
            scene.Add<LiftCableComponent>(cables);
            struct Hatch { const char* name; const char* model; double hinge; float angle; };
            for (const Hatch& hatch : {Hatch{"Trappe gauche", "Modeles/Bulwark/Bulwark-trappe-gauche.glb", -1.1, -98.0f},
                                       Hatch{"Trappe droite", "Modeles/Bulwark/Bulwark-trappe-droite.glb", 1.1, 98.0f}}) {
                const Entity panel = scene.CreateEntity(hatch.name, lift);
                scene.Get<TransformComponent>(panel).position = {hatch.hinge, -2.901, 0.0};
                scene.Add<ModelComponent>(panel).model = hatch.model;
                scene.Add<LiftHatchComponent>(panel).angle = hatch.angle;
                ColliderComponent& collider = scene.Add<ColliderComponent>(panel);
                collider.size = {1.08f, 0.1f, 2.18f};
                collider.center = {hatch.hinge < 0.0 ? 0.55f : -0.55f, 0.0f, 0.0f};
                collider.movable = true;
            }
        }

        // Frégate « Bulwark » (modèle du projet, dans Modeles/Bulwark ; scripts Blender dans Modeles/Bulwark/modele des
        // fichiers du projet) : 36 x 28 m, pilote et équipier côte à côte, puis atelier, cabine et sas de plain-pied.
        // Origine : le plancher du cockpit entre les deux sièges, l'avant vers -z ; les patins touchent le sol 5,17 m
        // plus bas. Pattes sorties, immobiles pour l'instant. On monte à bord et on en descend par l'ascenseur du sas, à
        // l'arrière (AddBulwarkLift).
        void AddBulwark(Scene& scene, Entity frigate) {
            // La coque et l'intérieur sont deux modèles : dehors, l'intérieur n'est qu'un petit supplément derrière la
            // verrière, simplifié avec la distance ; au loin, une version de 11 000 triangles remplace le tout.
            const Entity hull = scene.CreateEntity("Coque", frigate);
            ModelComponent& model = scene.Add<ModelComponent>(hull);
            model.model = "Modeles/Bulwark/Bulwark.glb";
            model.farModel = "Modeles/Bulwark/Bulwark-loin.glb";
            model.farDistance = 1500.0f;
            // Un seul maillage pour la coque, les cloisons, la verrière, les pattes et les meubles : on marche à bord.
            ColliderComponent& collider = scene.Add<ColliderComponent>(hull);
            collider.shape = ColliderShape::Mesh;
            collider.mesh = "Modeles/Bulwark/Bulwark-collision.glb";
            RimLightComponent& rim = scene.Add<RimLightComponent>(hull);
            rim.intensity = 0.6f;
            rim.sharpness = 4.0f;
            const Entity rooms = scene.CreateEntity("Intérieur", frigate);
            scene.Add<ModelComponent>(rooms).model = "Modeles/Bulwark/Bulwark-interieur.glb";

            // Pièces fermées : la lumière du ciel n'y entre pas (le cockpit, sous sa verrière, la garde).
            const Entity volume = scene.CreateEntity("Volume intérieur", frigate);
            scene.Get<TransformComponent>(volume).position = {0.0, 1.15, 11.9};
            InteriorComponent& interior = scene.Add<InteriorComponent>(volume);
            interior.size = {4.6f, 2.4f, 18.6f}; // dès l'arrière de la cloison du cockpit, sinon elle reste éclairée par le ciel
            // Bien plus éclairé qu'une vraie cabine : de jour, la verrière au bout de l'allée ne doit pas l'assombrir.
            interior.luminance = 150.0f;
            interior.fade = 0.05f; // l'épaisseur de la cloison, pas plus : le cockpit reste au ciel
            // Depuis l'atelier, on voit le cockpit en plein jour par la porte : l'œil doit pouvoir s'y habituer, sinon
            // (7 par défaut, pour une pièce fermée) il est presque blanc.
            interior.maxEv100 = 14.0f;
            // Huit lampes seulement, pour 19 dans le modèle : chacune compte pour chaque pixel éclairé. Portées courtes,
            // car elles traversent les cloisons.
            struct Lamp { const char* name; Math::Vector3d position; Math::LinearColor color; float lumens; float range; };
            for (const Lamp& lamp : {Lamp{"Lampe du cockpit", {0.0, 2.3, 1.6}, {1.0f, 0.84f, 0.66f}, 2500.0f, 4.0f},
                                     Lamp{"Lampe de l'atelier", {0.0, 2.05, 4.75}, {1.0f, 0.96f, 0.9f}, 67500.0f, 5.0f},
                                     Lamp{"Lampe de l'établi", {-1.6, 1.7, 4.6}, {1.0f, 0.95f, 0.88f}, 18750.0f, 2.5f},
                                     Lamp{"Lampe de la cuisine", {0.0, 2.0, 8.9}, {1.0f, 0.88f, 0.72f}, 37500.0f, 5.0f},
                                     Lamp{"Lampe du repas", {-1.5, 1.75, 12.4}, {1.0f, 0.8f, 0.56f}, 30000.0f, 4.0f},
                                     Lamp{"Lampe des couchettes", {0.0, 2.0, 15.4}, {1.0f, 0.82f, 0.62f}, 26250.0f, 4.5f},
                                     Lamp{"Lampe du sas", {0.0, 1.9, 18.9}, {0.92f, 0.96f, 1.0f}, 52500.0f, 5.0f},
                                     Lamp{"Lampe du vestiaire", {1.2, 1.9, 19.1}, {0.55f, 0.78f, 1.0f}, 11250.0f, 2.5f}}) {
                const Entity entity = scene.CreateEntity(lamp.name, frigate);
                scene.Get<TransformComponent>(entity).position = lamp.position;
                LightComponent& light = scene.Add<LightComponent>(entity);
                light.color = lamp.color;
                light.lumens = lamp.lumens;
                light.range = lamp.range;
            }

            // Sièges : l'assise est à 1,05 m du plancher (assis, les fesses sont 0,43 m au-dessus de l'origine du siège).
            const Math::Vector3f eye{0.0f, 1.21f, -0.15f}; // comme le Manta : sur les yeux du personnage assis
            const Entity pilot = scene.CreateEntity("Poste de pilotage", frigate);
            scene.Get<TransformComponent>(pilot).position = {-0.95, 0.62, 0.05};
            SeatComponent& pilotSeat = scene.Add<SeatComponent>(pilot);
            pilotSeat.pilot = true;
            pilotSeat.reach = 2.2f; // du cockpit seulement : on monte à bord par l'ascenseur
            pilotSeat.eye = eye;
            // Debout derrière les sièges, devant la porte de l'atelier, du côté du sien : F y rassoit au même poste.
            pilotSeat.exit = {0.6f, -0.6f, 1.85f};
            const Entity crew = scene.CreateEntity("Siège de l'équipier", frigate);
            scene.Get<TransformComponent>(crew).position = {0.95, 0.62, 0.05};
            SeatComponent& crewSeat = scene.Add<SeatComponent>(crew);
            crewSeat.reach = 2.2f;
            crewSeat.eye = eye;
            crewSeat.exit = {-0.6f, -0.6f, 1.85f};
            AddBulwarkLift(scene, frigate);

            const Entity engines = scene.CreateEntity("Moteurs", frigate);
            scene.Get<TransformComponent>(engines).position = {0.0, 0.5, 23.0};
            SoundComponent& sound = scene.Add<SoundComponent>(engines);
            sound.file = "Sons/Reacteur.wav";
            sound.pitch = 0.75f; // plus grave qu'un chasseur
            sound.loop = true;
            sound.followShipSpeed = true;
            sound.minDistance = 10.0f;
            sound.maxDistance = 250.0f;
            struct Engine { const char* name; Math::Vector3d nozzle; float diameter; }; // diamètre intérieur de la sortie
            for (const Engine& engine : {Engine{"Réacteur central", {0.0, -0.27, 26.2}, 2.9f},
                                         Engine{"Réacteur gauche", {-6.4, 1.98, 25.0}, 2.25f},
                                         Engine{"Réacteur droit", {6.4, 1.98, 25.0}, 2.25f}}) {
                const Entity thruster = scene.CreateEntity(engine.name, frigate);
                scene.Get<TransformComponent>(thruster).position = engine.nozzle;
                ThrusterComponent& flame = scene.Add<ThrusterComponent>(thruster);
                flame.width = engine.diameter;
                flame.height = engine.diameter;
                // Sans lumière jetée autour : elle n'a pas d'ombre et traverserait la coque jusqu'à la cabine.
                flame.lightLumens = 0.0f;
            }

            // Quatre tourelles doubles : deux sur les joues, deux sur les flancs, couchées (leur +y sort de la coque).
            constexpr float Quarter = std::numbers::pi_v<float> / 2.0f;
            struct Turret { const char* name; Math::Vector3d position; float roll; std::int32_t group; };
            for (const Turret& turret : {Turret{"Tourelle du dessus gauche", {-6.0, 1.283, 4.1}, 0.0f, 1},
                                         Turret{"Tourelle du dessus droite", {6.0, 1.283, 4.1}, 0.0f, 1},
                                         Turret{"Tourelle du flanc gauche", {-12.55, -0.62, 8.6}, Quarter, 2},
                                         Turret{"Tourelle du flanc droit", {12.55, -0.62, 8.6}, -Quarter, 2}}) {
                const Entity mount = scene.CreateEntity(turret.name, frigate);
                TransformComponent& transform = scene.Get<TransformComponent>(mount);
                transform.position = turret.position;
                transform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, turret.roll);
                AddTwinTurret(scene, mount, turret.group);
            }
        }

        // Ascenseur du Drover : du sol au pont du cockpit, 14,4 m. Il arrive dans un sas ouvert sur le couloir.
        void AddDroverLift(Scene& scene, Entity freighter) {
            const Entity lift = scene.CreateEntity("Ascenseur", freighter);
            scene.Get<TransformComponent>(lift).position = {0.0, -1.6, -39.5};
            LiftComponent& component = scene.Add<LiftComponent>(lift);
            component.travel = 14.4f;
            component.speed = 2.0f;
            component.width = 3.2f;
            component.depth = 3.2f;
            component.thickness = 0.33f; // lampes de dessous comprises
            component.reach = 5.0f;
            const Entity platform = scene.CreateEntity("Plateforme", lift);
            scene.Add<ModelComponent>(platform).model = "Modeles/Cargo/Drover-plateforme.glb";
            ColliderComponent& deck = scene.Add<ColliderComponent>(platform);
            deck.size = {3.2f, 0.3f, 3.2f};
            deck.center = {0.0f, -0.15f, 0.0f};
            deck.movable = true;
            // Garde-corps sur trois côtés : on entre par l'avant.
            struct Rail { Math::Vector3d position; Math::Vector3f size; };
            for (const Rail& rail : {Rail{{-1.5, 0.5, 0.0}, {0.09f, 1.05f, 2.9f}}, Rail{{1.5, 0.5, 0.0}, {0.09f, 1.05f, 2.9f}},
                                     Rail{{0.0, 0.5, 1.45}, {3.0f, 1.05f, 0.09f}}}) {
                const Entity bar = scene.CreateEntity("Garde-corps", platform);
                scene.Get<TransformComponent>(bar).position = rail.position;
                ColliderComponent& collider = scene.Add<ColliderComponent>(bar);
                collider.size = rail.size;
                collider.movable = true;
            }
            const Entity cables = scene.CreateEntity("Câbles", lift);
            scene.Add<ModelComponent>(cables).model = "Modeles/Cargo/Drover-cables.glb";
            scene.Add<LiftCableComponent>(cables);
            // Le puits et le sas : fermés, le ciel ne les éclaire pas.
            const Entity well = scene.CreateEntity("Volume du sas", lift);
            scene.Get<TransformComponent>(well).position = {0.0, -1.0, 0.0};
            InteriorComponent& shade = scene.Add<InteriorComponent>(well);
            shade.size = {3.5f, 7.3f, 3.5f};
            shade.luminance = 60.0f;
            shade.fade = 0.25f;
            shade.maxEv100 = 14.0f;
            const Entity lamp = scene.CreateEntity("Lampe du sas", lift);
            scene.Get<TransformComponent>(lamp).position = {0.0, 2.3, 0.0};
            LightComponent& light = scene.Add<LightComponent>(lamp);
            light.color = {1.0f, 0.9f, 0.76f};
            light.lumens = 40000.0f;
            light.range = 6.0f;
        }

        // Intérieur du Drover, du sas au nez : couloir, cabine et douche à bâbord, local technique et vestiaire à tribord,
        // puis le cockpit, 1,35 m au-dessus du pont pour que l'œil du pilote soit à la hauteur des vitres.
        void AddDroverInterior(Scene& scene, Entity freighter) {
            const Entity rooms = scene.CreateEntity("Intérieur", freighter);
            scene.Add<ModelComponent>(rooms).model = "Modeles/Cargo/Drover-interieur.glb";
            ColliderComponent& walls = scene.Add<ColliderComponent>(rooms);
            walls.shape = ColliderShape::Mesh;
            walls.mesh = "Modeles/Cargo/Drover-interieur-collision.glb";

            // Le nez se resserre : deux volumes pour le cockpit, sans dépasser de la coque, que le ciel doit éclairer.
            struct Volume { const char* name; Math::Vector3d position; Math::Vector3f size; float luminance; float fade; };
            for (const Volume& volume : {Volume{"Volume du couloir", {0.0, -0.3, -48.5}, {2.8f, 2.7f, 14.5f}, 90.0f, 0.1f},
                                         Volume{"Volume des pièces", {0.0, -0.3, -47.1}, {7.7f, 2.7f, 7.8f}, 90.0f, 0.1f},
                                         Volume{"Volume du cockpit", {0.0, 0.9, -58.7}, {5.4f, 5.0f, 5.9f}, 110.0f, 0.3f},
                                         Volume{"Volume du nez", {0.0, 0.6, -63.9}, {3.4f, 2.6f, 4.5f}, 110.0f, 0.3f}}) {
                const Entity entity = scene.CreateEntity(volume.name, freighter);
                scene.Get<TransformComponent>(entity).position = volume.position;
                InteriorComponent& interior = scene.Add<InteriorComponent>(entity);
                interior.size = volume.size;
                interior.luminance = volume.luminance;
                interior.fade = volume.fade;
                interior.maxEv100 = 14.0f; // on voit dehors par les vitres : l'œil doit pouvoir s'y habituer
            }
            // Neuf lampes, portées courtes : elles traversent les cloisons et chacune compte pour chaque pixel éclairé.
            struct Lamp { const char* name; Math::Vector3d position; float lumens; float range; };
            for (const Lamp& lamp : {Lamp{"Lampe du couloir, près du sas", {0.0, 0.75, -43.6}, 30000.0f, 4.5f},
                                     Lamp{"Lampe du couloir, au milieu", {0.0, 0.75, -48.4}, 30000.0f, 4.5f},
                                     Lamp{"Lampe du couloir, près du cockpit", {0.0, 0.75, -53.2}, 30000.0f, 4.5f},
                                     Lamp{"Lampe de la cabine", {-2.2, 0.7, -45.8}, 32000.0f, 4.0f},
                                     Lamp{"Lampe de la douche", {-2.2, 0.7, -49.7}, 22000.0f, 3.0f},
                                     Lamp{"Lampe du local technique", {2.2, 0.7, -45.8}, 32000.0f, 4.0f},
                                     Lamp{"Lampe du vestiaire", {2.2, 0.7, -49.7}, 22000.0f, 3.0f},
                                     Lamp{"Lampe du cockpit", {0.0, 2.7, -59.6}, 45000.0f, 6.0f},
                                     Lamp{"Lampe des pilotes", {0.0, 2.1, -63.6}, 9000.0f, 4.0f}}) {
                const Entity entity = scene.CreateEntity(lamp.name, freighter);
                scene.Get<TransformComponent>(entity).position = lamp.position;
                LightComponent& light = scene.Add<LightComponent>(entity);
                light.color = {1.0f, 0.93f, 0.84f};
                light.lumens = lamp.lumens;
                light.range = lamp.range;
            }

            // Assise à 52 cm du plancher (assis, les fesses sont 0,43 m au-dessus de l'origine du siège). On se relève dans
            // l'allée, derrière les pilotes et devant les postes de fret, tournés vers les flancs.
            constexpr float Quarter = std::numbers::pi_v<float> / 2.0f;
            struct Post { const char* name; Math::Vector3d position; float yaw; Math::Vector3f exit; bool pilot; };
            for (const Post& post : {Post{"Poste de pilotage", {-0.85, -0.16, -63.0}, 0.0f, {0.85f, -0.08f, 1.5f}, true},
                                     Post{"Siège du copilote", {0.85, -0.16, -63.0}, 0.0f, {-0.85f, -0.08f, 1.5f}, false},
                                     Post{"Poste de fret gauche", {-1.77, -0.16, -59.6}, Quarter, {0.0f, -0.08f, 1.5f}, false},
                                     Post{"Poste de fret droit", {1.77, -0.16, -59.6}, -Quarter, {0.0f, -0.08f, 1.5f}, false}}) {
                const Entity entity = scene.CreateEntity(post.name, freighter);
                TransformComponent& transform = scene.Get<TransformComponent>(entity);
                transform.position = post.position;
                transform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, post.yaw);
                SeatComponent& seat = scene.Add<SeatComponent>(entity);
                seat.pilot = post.pilot;
                seat.reach = 1.8f;
                seat.eye = {0.0f, 1.21f, -0.15f}; // comme le Manta : sur les yeux du personnage assis
                seat.exit = post.exit;
            }
        }

        // Cargo « Drover » (nom provisoire ; modèle du projet, dans Modeles/Cargo, scripts Blender dans
        // Modeles/Cargo/modele-v2 des fichiers du projet) : 134 x 53 m. Origine
        // entre les deux étages de conteneurs, l'avant vers -z ; les patins touchent le sol 16 m plus bas. Les 32
        // conteneurs sont des entités à part (à décharger à quai), sans points de vie : un tir sur eux abîme le cargo, la
        // cargaison n'est perdue qu'avec lui (choix de Bruno).
        void AddDrover(Scene& scene, Entity freighter) {
            constexpr float Half = std::numbers::pi_v<float>;
            const Entity hull = scene.CreateEntity("Coque", freighter);
            ModelComponent& model = scene.Add<ModelComponent>(hull);
            model.model = "Modeles/Cargo/Drover.glb";
            model.farModel = "Modeles/Cargo/Drover-loin.glb";
            model.farDistance = 1500.0f;
            ColliderComponent& collider = scene.Add<ColliderComponent>(hull);
            collider.shape = ColliderShape::Mesh;
            collider.mesh = "Modeles/Cargo/Drover-collision.glb";
            RimLightComponent& rim = scene.Add<RimLightComponent>(hull);
            rim.intensity = 0.6f;
            rim.sharpness = 4.0f;

            // Quatre pieds qui sortent de leur soute, sous deux trappes. Rentrent et sortent avec G comme le train du Manta
            // (LandingGear), qui mène l'animation : elle n'avance pas seule.
            const Entity gear = scene.CreateEntity("Pieds", freighter);
            scene.Add<ModelComponent>(gear).model = "Modeles/Cargo/Drover-pieds.glb";
            AnimatorComponent& animator = scene.Add<AnimatorComponent>(gear);
            animator.animation = "Rentrer";
            animator.loop = false;
            animator.speed = 0.0f;
            scene.Add<LandingGearComponent>(gear).duration = 6.0f;
            // Une boîte pour la semelle et une pour les deux vérins, enfants des pieds : sans collision une fois rentrés.
            struct Foot { Math::Vector3d position; float length; float struts; };
            for (const Foot& foot : {Foot{{-7.95, -16.0, -29.5}, 8.7f, 4.8f}, Foot{{7.95, -16.0, -29.5}, 8.7f, 4.8f},
                                     Foot{{-5.35, -16.0, 42.6}, 5.9f, 3.3f}, Foot{{5.35, -16.0, 42.6}, 5.9f, 3.3f}}) {
                const Entity pad = scene.CreateEntity("Semelle", gear);
                scene.Get<TransformComponent>(pad).position = foot.position;
                ColliderComponent& sole = scene.Add<ColliderComponent>(pad);
                sole.size = {2.52f, 0.48f, foot.length};
                sole.center = {0.0f, 0.24f, 0.0f};
                const Entity legs = scene.CreateEntity("Vérins", gear);
                scene.Get<TransformComponent>(legs).position = foot.position;
                ColliderComponent& struts = scene.Add<ColliderComponent>(legs);
                struts.size = {1.2f, 5.8f, foot.struts};
                struts.center = {0.0f, 3.4f, 0.0f};
            }

            // Réacteurs pivotants, à la verticale (jet vers le bas) : une rotation de 90° autour de leur x donne la croisière.
            struct Pod { const char* name; Math::Vector3d pivot; float scale; };
            for (const Pod& pod : {Pod{"Réacteur pivotant avant gauche", {-19.4, -1.6, -28.9}, 1.0f},
                                   Pod{"Réacteur pivotant avant droit", {19.4, -1.6, -28.9}, 1.0f},
                                   Pod{"Réacteur pivotant arrière gauche", {-23.6, 2.0, 48.6}, 1.12f},
                                   Pod{"Réacteur pivotant arrière droit", {23.6, 2.0, 48.6}, 1.12f}}) {
                const Entity nacelle = scene.CreateEntity(pod.name, freighter);
                TransformComponent& transform = scene.Get<TransformComponent>(nacelle);
                transform.position = pod.pivot;
                transform.scale = {pod.scale, pod.scale, pod.scale};
                if (pod.pivot.x > 0.0) { // le modèle a son moyeu à bâbord
                    transform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, Half);
                }
                ModelComponent& pivot = scene.Add<ModelComponent>(nacelle);
                pivot.model = "Modeles/Cargo/Reacteur.glb";
                pivot.farModel = "Modeles/Cargo/Reacteur-loin.glb";
                pivot.farDistance = 600.0f;
                ColliderComponent& body = scene.Add<ColliderComponent>(nacelle);
                body.size = {5.8f, 14.0f, 8.0f};
                body.center = {0.0f, -0.6f, 0.0f};
            }

            // Deux étages de huit conteneurs par côté, numérotés de l'avant vers l'arrière, celui du haut d'abord. Un seul
            // modèle, retourné pour garder sa face peinte dehors et sa face travaillée en dessus ou en dessous.
            constexpr std::uint32_t Orange = 0b10010100'01001001'10100101'01010010; // un bit par conteneur
            for (int i = 0; i < 32; ++i) {
                const bool port = i < 16;
                const bool top = i % 16 < 8;
                const Entity container = scene.CreateEntity("Conteneur " + std::to_string(i + 1), freighter);
                TransformComponent& transform = scene.Get<TransformComponent>(container);
                transform.position = {port ? -6.65 : 6.65, top ? 3.15 : -3.15, -12.65 + 6.75 * (i % 8)};
                if (!port || !top) {
                    transform.rotation = Math::Quaternionf::FromAxisAngle(
                        {port ? 1.0f : 0.0f, !port && top ? 1.0f : 0.0f, !port && !top ? 1.0f : 0.0f}, Half);
                }
                const bool orange = (Orange >> i & 1u) != 0;
                ModelComponent& box = scene.Add<ModelComponent>(container);
                box.model = orange ? "Modeles/Cargo/Conteneur-orange.glb" : "Modeles/Cargo/Conteneur-gris.glb";
                box.farModel = orange ? "Modeles/Cargo/Conteneur-orange-loin.glb" : "Modeles/Cargo/Conteneur-gris-loin.glb";
                box.farDistance = 400.0f;
                scene.Add<ColliderComponent>(container).size = {6.5f, 6.05f, 6.35f};
            }
            AddDroverLift(scene, freighter);
            AddDroverInterior(scene, freighter);

            const Entity engines = scene.CreateEntity("Moteurs", freighter);
            scene.Get<TransformComponent>(engines).position = {0.0, 0.0, 60.0};
            SoundComponent& sound = scene.Add<SoundComponent>(engines);
            sound.file = "Sons/Reacteur.wav";
            sound.pitch = 0.55f; // plus grave que la frégate
            sound.loop = true;
            sound.followShipSpeed = true;
            sound.minDistance = 25.0f;
            sound.maxDistance = 500.0f;
            // Deux grosses tuyères au centre, deux par aileron.
            struct Engine { const char* name; Math::Vector3d nozzle; float diameter; }; // de droite ; diamètre intérieur de la sortie
            for (const Engine& engine : {Engine{"Réacteur central", {5.2, 0.0, 67.2}, 5.4f},
                                         Engine{"Réacteur du haut", {9.27, 9.69, 65.8}, 3.2f},
                                         Engine{"Réacteur du bout haut", {15.4, 16.27, 65.8}, 3.2f},
                                         Engine{"Réacteur du bas", {9.3, -6.94, 65.8}, 3.2f},
                                         Engine{"Réacteur du bout bas", {15.47, -10.65, 65.8}, 3.2f}}) {
                for (const double side : {-1.0, 1.0}) {
                    const Entity thruster = scene.CreateEntity(std::string(engine.name) + (side < 0.0 ? " gauche" : " droit"), freighter);
                    scene.Get<TransformComponent>(thruster).position = {side * engine.nozzle.x, engine.nozzle.y, engine.nozzle.z};
                    ThrusterComponent& flame = scene.Add<ThrusterComponent>(thruster);
                    flame.width = engine.diameter;
                    flame.height = engine.diameter;
                    flame.depth = 0.75f; // tuyères courtes : le fond est à trois quarts de diamètre
                    if (engine.diameter < 5.0f) {
                        flame.lightLumens = 0.0f; // les deux grosses éclairent pour les huit petites
                    }
                }
            }

            // Peu armé : une tourelle sur chaque épaule, une sur le dos, une sous le ventre (leur +y sort de la coque).
            struct Turret { const char* name; Math::Vector3d position; bool below; bool backward; };
            for (const Turret& turret : {Turret{"Tourelle de l'épaule gauche", {-9.4, 11.3, -26.3}, false, false},
                                         Turret{"Tourelle de l'épaule droite", {9.4, 11.3, -26.3}, false, false},
                                         Turret{"Tourelle du dos", {0.0, 12.95, 43.6}, false, true},
                                         Turret{"Tourelle du ventre", {0.0, -9.0, 10.0}, true, false}}) {
                const Entity mount = scene.CreateEntity(turret.name, freighter);
                TransformComponent& transform = scene.Get<TransformComponent>(mount);
                transform.position = turret.position;
                transform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, turret.below ? Half : 0.0f)
                                     * Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, turret.backward ? Half : 0.0f);
                AddTwinTurret(scene, mount, 1);
            }
        }

        // Station orbitale (modèle du projet, dans Modeles/Station), 4 km de haut. Son origine est le seuil de la porte
        // du hangar du joueur, qui regarde vers -z ; la tour est derrière, vers +z. Derrière le sas de cette porte et
        // son champ bleu (qui se traverse), le hangar du joueur est une pièce de la station, sans chargement (choix de
        // Bruno du 2026-10-27) ; sa plateforme est le quai du pilote automatique (P), qui y pose le vaisseau.
        // Chasseur : vire bien plus vite qu'un transport (30 °/s par défaut), roulis rapide, lacet plus lent que le
        // tangage comme un avion ; chaque axe prend sa vitesse en 0,8 s.
        void AddFighterAgility(ShipComponent& ship) {
            ship.turnRate = {70.0f, 55.0f, 130.0f};
            ship.turnAcceleration = ship.turnRate * 1.25f;
        }

        void AddOrbitalStation(Scene& scene, Entity station) {
            // Immobile (vaisseau sans moteur, comme la maquette) : ses quais servent au pilote automatique, ses enfants
            // (le hangar, ce qu'on y gare, qui y marche) sont à bord, dans sa gravité.
            ShipComponent& ship = scene.Add<ShipComponent>(station);
            ship.maxSpeed = 0.0f;
            ship.acceleration = 0.0f;
            ship.turnRate = {};
            ship.strafeSpeed = 0.0f;
            ship.levelAssist = false;
            ship.fallsWithoutPilot = false;

            // Hangar de 110 x 40 x 150 m, son entrée contre le fond du sas (z = 16 m), son sol à celui du sas.
            const Entity hangar = scene.CreateEntity("Hangar", station);
            scene.Get<TransformComponent>(hangar).position = {0.0, -0.5, 91.0};
            scene.Add<ModelComponent>(hangar).model = "Modeles/Station/Hangar.glb";
            ColliderComponent& hangarCollider = scene.Add<ColliderComponent>(hangar);
            hangarCollider.shape = ColliderShape::Mesh;
            hangarCollider.mesh = "Modeles/Station/Hangar-collision.glb";
            const Entity platform = scene.CreateEntity("Plateforme", hangar);
            scene.Get<TransformComponent>(platform).position = {0.0, 2.3, 0.0};
            DockComponent& dock = scene.Add<DockComponent>(platform);
            dock.approach = 250.0f;   // point d'approche à 160 m devant la porte
            dock.hover = 8.0f;
            dock.clearance = 2100.0f; // au-dessus de la tête de la tour, en arrivant de derrière
            const Entity inside = scene.CreateEntity("Intérieur du hangar", hangar);
            scene.Get<TransformComponent>(inside).position = {0.0, 20.0, 0.0};
            InteriorComponent& interior = scene.Add<InteriorComponent>(inside);
            interior.size = {110.0f, 40.0f, 150.0f};
            interior.luminance = 30.0f;
            interior.fade = 1.0f; // les murs ont 1 m : la coque, dehors, ne reçoit pas la lumière du hangar
            for (const double x : {-30.0, 30.0}) {
                for (const double z : {-55.0, -20.0, 20.0, 55.0}) {
                    const Entity light = scene.CreateEntity("Plafonnier", hangar);
                    scene.Get<TransformComponent>(light).position = {x, 36.0, z};
                    LightComponent& component = scene.Add<LightComponent>(light);
                    component.color = {1.0f, 0.95f, 0.88f};
                    component.lumens = 2.0e6f; // ~150 lux au sol, 36 m plus bas (un éclairage de hangar)
                    component.range = 70.0f;
                }
            }

            ModelComponent& model = scene.Add<ModelComponent>(station);
            model.model = "Modeles/Station/Station.glb";
            model.farModel = "Modeles/Station/Station-loin.glb"; // 110 000 triangles au lieu de 850 000
            model.farDistance = 2000.0f;
            ColliderComponent& collider = scene.Add<ColliderComponent>(station);
            collider.shape = ColliderShape::Mesh;
            collider.mesh = "Modeles/Station/Station-collision.glb";
            RimLightComponent& rim = scene.Add<RimLightComponent>(station);
            rim.intensity = 0.5f;
            rim.sharpness = 4.0f;
        }

        // Station en maquette de cubes, dans son repère (le sol du hangar à y = 0, l'entrée vers -z) : un hangar de
        // 140 x 30 x 100 m ouvert sur l'espace avec quatre quais, puis au fond un couloir qui dessert deux boutiques
        // de marchands et une salle des terminaux. Gravité à bord, immobile. De quoi marcher et essayer l'amarrage
        // avant le vrai modèle.
        void AddStation(Scene& scene, Entity station) {
            struct Box
            {
                const char* name;
                Math::Vector3d min;
                Math::Vector3d max;
                Math::LinearColor color;
                float luminance = 0.0f; // cd/m²
                bool solid = true; // marquages au sol et néons : seulement affichés
            };
            const auto grey = [](std::uint8_t level) { return Math::LinearColor::FromSrgb8(level, level, level + 8); };
            const auto addBox = [&](const Box& box, Entity parent) {
                const Entity entity = scene.CreateEntity(box.name, parent);
                TransformComponent& transform = scene.Get<TransformComponent>(entity);
                transform.position = (box.min + box.max) * 0.5;
                const Math::Vector3d size = box.max - box.min;
                transform.scale = {static_cast<float>(size.x), static_cast<float>(size.y), static_cast<float>(size.z)};
                MeshRendererComponent& mesh = scene.Add<MeshRendererComponent>(entity, MeshType::Cube, box.color);
                mesh.luminance = box.luminance;
                if (box.solid) {
                    scene.Add<ColliderComponent>(entity);
                }
                return entity;
            };
            const auto addLight = [&](const char* name, Math::Vector3d position, float lumens, float range) {
                const Entity entity = scene.CreateEntity(name, station);
                scene.Get<TransformComponent>(entity).position = position;
                LightComponent& light = scene.Add<LightComponent>(entity);
                light.color = {1.0f, 0.95f, 0.88f};
                light.lumens = lumens;
                light.range = range;
            };
            const auto addInterior = [&](const char* name, Math::Vector3d center, Math::Vector3f size, float luminance) {
                const Entity entity = scene.CreateEntity(name, station);
                scene.Get<TransformComponent>(entity).position = center;
                InteriorComponent& interior = scene.Add<InteriorComponent>(entity);
                interior.size = size;
                interior.luminance = luminance;
                interior.fade = 1.0f;
            };

            // Hangar : parois d'un mètre ; l'ouverture de l'avant (100 x 24 m) laisse passer un chasseur de 15 m
            // d'envergure avec de la marge. Le mur du fond, plus mince, a une porte de 3 m vers le couloir.
            const Entity hangar = scene.CreateEntity("Hangar", station);
            for (const Box& box : {Box{"Sol", {-71.0, -1.0, -51.0}, {71.0, 0.0, 50.4}, grey(80)},
                                   Box{"Plafond", {-71.0, 30.0, -51.0}, {71.0, 31.0, 51.0}, grey(110)},
                                   Box{"Paroi gauche", {-71.0, 0.0, -51.0}, {-70.0, 30.0, 51.0}, grey(140)},
                                   Box{"Paroi droite", {70.0, 0.0, -51.0}, {71.0, 30.0, 51.0}, grey(140)},
                                   Box{"Entrée gauche", {-70.0, 0.0, -51.0}, {-50.0, 30.0, -50.0}, grey(130)},
                                   Box{"Entrée droite", {50.0, 0.0, -51.0}, {70.0, 30.0, -50.0}, grey(130)},
                                   Box{"Linteau de l'entrée", {-50.0, 24.0, -51.0}, {50.0, 30.0, -50.0}, grey(130)},
                                   Box{"Fond gauche", {-70.0, 0.0, 50.0}, {-1.5, 30.0, 50.4}, grey(125)},
                                   Box{"Fond droit", {1.5, 0.0, 50.0}, {70.0, 30.0, 50.4}, grey(125)},
                                   Box{"Fond au-dessus de la porte", {-1.5, 3.0, 50.0}, {1.5, 30.0, 50.4}, grey(125)},
                                   // Balises de l'entrée : elle se repère de loin.
                                   Box{"Balise gauche", {-50.0, 0.0, -51.2}, {-49.6, 24.0, -50.8},
                                       Math::LinearColor{0.2f, 0.6f, 1.0f}, 8000.0f, false},
                                   Box{"Balise droite", {49.6, 0.0, -51.2}, {50.0, 24.0, -50.8},
                                       Math::LinearColor{0.2f, 0.6f, 1.0f}, 8000.0f, false}}) {
                addBox(box, hangar);
            }

            // Quatre quais de 24 x 28 m en ligne, au milieu du hangar. Chaque « Quai N » (DockComponent) est le point d'amarrage :
            // l'origine d'un chasseur posé (son plancher de cockpit, 2,3 m au-dessus de ses roues), le nez vers la
            // sortie (-z), prêt à repartir. Le marquage au sol est seulement peint (pas de marche à franchir).
            constexpr double DockX[] = {-51.0, -17.0, 17.0, 51.0};
            constexpr double DockZ = 10.0;
            constexpr double HalfWidth = 12.0;
            constexpr double HalfLength = 14.0;
            constexpr double Line = 0.4;
            const Math::LinearColor yellow{1.0f, 0.75f, 0.1f};
            for (int i = 0; i < 4; ++i) {
                const double x = DockX[i];
                const std::string name = "Quai " + std::to_string(i + 1);
                const Entity dock = scene.CreateEntity(name, station);
                scene.Get<TransformComponent>(dock).position = {x, 2.3, DockZ};
                // Point d'approche à 100 m devant (50 m hors de l'entrée), arrivée à 6 m de haut (sous le linteau, à
                // 24 m) ; par-dessus la station (31 m) à 150 m.
                scene.Add<DockComponent>(dock);
                const Entity marks = scene.CreateEntity("Marquage du " + name, hangar);
                const double x0 = x - HalfWidth, x1 = x + HalfWidth, z0 = DockZ - HalfLength, z1 = DockZ + HalfLength;
                // Les bandes sont posées sur la dalle et ne se chevauchent pas (les côtés vont d'un bord à l'autre) : deux
                // faces au même endroit, l'une passe devant l'autre au hasard d'une image à l'autre (scintillement).
                // Lueur modérée (une peinture luminescente) : une bande très lumineuse vue de loin, plus fine qu'un
                // pixel, clignote elle aussi.
                constexpr double Top = 0.02, Paint = 0.04;
                constexpr float Glow = 150.0f;
                for (const Box& box : {Box{"Dalle", {x0, 0.0, z0}, {x1, Top, z1}, grey(60), 0.0f, false},
                                       Box{"Bord avant", {x0, Top, z0}, {x1, Paint, z0 + Line}, yellow, Glow, false},
                                       Box{"Bord arrière", {x0, Top, z1 - Line}, {x1, Paint, z1}, yellow, Glow, false},
                                       Box{"Bord gauche", {x0, Top, z0 + Line}, {x0 + Line, Paint, z1 - Line}, yellow, Glow, false},
                                       Box{"Bord droit", {x1 - Line, Top, z0 + Line}, {x1, Paint, z1 - Line}, yellow, Glow, false},
                                       // Néon au plafond, au-dessus du quai.
                                       Box{"Plafonnier", {x - 4.0, 29.7, DockZ - 4.0}, {x + 4.0, 30.0, DockZ + 4.0},
                                           Math::LinearColor{1.0f, 0.95f, 0.88f}, 6000.0f, false}}) {
                    addBox(box, marks);
                }
                // Lumens réels : ~300 lux sur le quai, 26 m plus bas (en vrai, une rangée de projecteurs).
                addLight(("Lumière du " + name).c_str(), {x, 26.0, DockZ}, 2.5e6f, 45.0f);
            }
            addLight("Lumière de l'entrée", {0.0, 20.0, -35.0}, 1.5e6f, 40.0f);
            addLight("Lumière du fond", {0.0, 20.0, 35.0}, 4.0e5f, 35.0f);
            addInterior("Intérieur du hangar", {0.0, 15.0, 0.0}, {140.0f, 30.0f, 100.0f}, 30.0f);

            // Derrière le hangar : un couloir (z 50,4 à 54,4) puis trois pièces de 14 x 12,4 m, sous un même plafond
            // de 3,5 m. Les vides entre les pièces restent fermés.
            const Entity decks = scene.CreateEntity("Coursives", station);
            constexpr double Height = 3.5;
            constexpr double Rooms[] = {-29.0, 0.0, 29.0}; // centre de chaque pièce et de sa porte
            for (const Box& box : {Box{"Sol", {-40.4, -1.0, 50.4}, {40.4, 0.0, 67.6}, grey(95)},
                                   Box{"Plafond", {-40.4, Height, 50.4}, {40.4, Height + 0.4, 67.6}, grey(150)},
                                   Box{"Paroi gauche", {-40.4, 0.0, 50.4}, {-40.0, Height, 67.6}, grey(160)},
                                   Box{"Paroi droite", {40.0, 0.0, 50.4}, {40.4, Height, 67.6}, grey(160)},
                                   Box{"Paroi du fond", {-40.0, 0.0, 67.2}, {40.0, Height, 67.6}, grey(160)},
                                   // Mur côté pièces, portes de 2 x 2,5 m en face de chaque pièce.
                                   Box{"Mur du couloir 1", {-40.0, 0.0, 54.4}, {-30.0, Height, 54.8}, grey(170)},
                                   Box{"Mur du couloir 2", {-28.0, 0.0, 54.4}, {-1.0, Height, 54.8}, grey(170)},
                                   Box{"Mur du couloir 3", {1.0, 0.0, 54.4}, {28.0, Height, 54.8}, grey(170)},
                                   Box{"Mur du couloir 4", {30.0, 0.0, 54.4}, {40.0, Height, 54.8}, grey(170)},
                                   Box{"Linteau 1", {-30.0, 2.5, 54.4}, {-28.0, Height, 54.8}, grey(170)},
                                   Box{"Linteau 2", {-1.0, 2.5, 54.4}, {1.0, Height, 54.8}, grey(170)},
                                   Box{"Linteau 3", {28.0, 2.5, 54.4}, {30.0, Height, 54.8}, grey(170)},
                                   // Cloisons des pièces (7 m de part et d'autre de leur centre).
                                   Box{"Cloison 1", {-36.4, 0.0, 54.8}, {-36.0, Height, 67.2}, grey(165)},
                                   Box{"Cloison 2", {-22.0, 0.0, 54.8}, {-21.6, Height, 67.2}, grey(165)},
                                   Box{"Cloison 3", {-7.4, 0.0, 54.8}, {-7.0, Height, 67.2}, grey(165)},
                                   Box{"Cloison 4", {7.0, 0.0, 54.8}, {7.4, Height, 67.2}, grey(165)},
                                   Box{"Cloison 5", {21.6, 0.0, 54.8}, {22.0, Height, 67.2}, grey(165)},
                                   Box{"Cloison 6", {36.0, 0.0, 54.8}, {36.4, Height, 67.2}, grey(165)}}) {
                addBox(box, decks);
            }
            for (const double x : {-25.0, 0.0, 25.0}) {
                addLight("Lumière du couloir", {x, Height - 0.3, 52.4}, 5000.0f, 14.0f);
            }
            addInterior("Intérieur du couloir", {0.0, 0.5 * Height, 52.4}, {80.0f, static_cast<float>(Height), 4.0f}, 15.0f);

            // Boutiques : un comptoir, une étagère contre le mur du fond, et la place du marchand entre les deux.
            const Math::LinearColor wood = Math::LinearColor::FromSrgb8(120, 85, 55);
            for (int i = 0; i < 2; ++i) {
                const double x = Rooms[i];
                const std::string name = "Boutique " + std::to_string(i + 1);
                const Entity shop = scene.CreateEntity(name, station);
                for (const Box& box : {Box{"Comptoir", {x - 4.0, 0.0, 61.8}, {x + 4.0, 1.1, 62.6}, wood},
                                       Box{"Étagère", {x - 6.0, 0.0, 66.6}, {x + 6.0, 2.5, 67.2}, wood},
                                       Box{"Enseigne", {x - 2.0, 2.7, 67.1}, {x + 2.0, 3.2, 67.2},
                                           Math::LinearColor{1.0f, 0.5f, 0.15f}, 3000.0f, false}}) {
                    addBox(box, shop);
                }
                const Entity merchant = scene.CreateEntity("Place du marchand", shop);
                scene.Get<TransformComponent>(merchant).position = {x, 0.0, 64.5};
                addLight(("Lumière de la " + name).c_str(), {x, Height - 0.3, 61.0}, 20000.0f, 12.0f);
                addInterior(("Intérieur de la " + name).c_str(), {x, 0.5 * Height, 61.0}, {14.0f, static_cast<float>(Height), 12.4f}, 30.0f);
            }

            // Donneur de missions derrière le comptoir de la première boutique (à 1,8 m du client qui s'y accoude), tourné
            // vers la porte. Il prend le modèle du personnage du joueur s'il y en a un dans la scène, sinon un corps en
            // cube. Personnage : enfant direct de la station (sa gravité, son monde physique).
            const Entity agent = scene.CreateEntity("Donneur de missions", station);
            TransformComponent& agentTransform = scene.Get<TransformComponent>(agent);
            agentTransform.position = {Rooms[0], 0.0, 63.3};
            agentTransform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, std::numbers::pi_v<float>); // le modèle regarde vers son +z
            scene.Add<CharacterComponent>(agent).player = false;
            scene.Add<MissionGiverComponent>(agent);
            Entity body = NullEntity;
            for (const auto [entity, character, model] : scene.GetRegistry().view<const CharacterComponent, const ModelComponent>().each()) {
                if (entity != agent && !model.model.empty()) {
                    body = entity;
                    break;
                }
            }
            if (body != NullEntity) {
                scene.Add<ModelComponent>(agent).model = scene.Get<ModelComponent>(body).model;
                if (const auto* animator = scene.TryGet<AnimatorComponent>(body)) {
                    // Même graphe : immobile derrière son comptoir, il y prend l'état de repos.
                    scene.Add<AnimatorComponent>(agent, AnimatorComponent{.graph = animator->graph, .animation = animator->animation,
                                                                          .speed = animator->speed, .loop = animator->loop});
                }
            } else {
                const Entity cube = scene.CreateEntity("Corps", agent);
                scene.Get<TransformComponent>(cube).position = {0.0, 0.9, 0.0};
                scene.Get<TransformComponent>(cube).scale = {0.5f, 1.8f, 0.3f};
                scene.Add<MeshRendererComponent>(cube, MeshType::Cube, Math::LinearColor::FromSrgb8(60, 110, 170));
            }

            // Salle des terminaux : quatre bornes contre le mur du fond, écran allumé.
            const double terminals = Rooms[2];
            const Entity room = scene.CreateEntity("Salle des terminaux", station);
            for (int i = 0; i < 4; ++i) {
                const double x = terminals - 4.5 + 3.0 * i;
                const Entity terminal = scene.CreateEntity("Terminal " + std::to_string(i + 1), room);
                addBox({"Pied", {x - 0.35, 0.0, 66.6}, {x + 0.35, 1.0, 67.2}, grey(70)}, terminal);
                addBox({"Écran", {x - 0.45, 1.0, 66.75}, {x + 0.45, 1.6, 66.85}, Math::LinearColor{0.2f, 0.8f, 1.0f}, 300.0f}, terminal);
            }
            addLight("Lumière des terminaux", {terminals, Height - 0.3, 61.0}, 20000.0f, 12.0f);
            addInterior("Intérieur des terminaux", {terminals, 0.5 * Height, 61.0}, {14.0f, static_cast<float>(Height), 12.4f}, 25.0f);
        }
    }

    void RegisterPlaceItems(EditorExtensions& extensions) {
        // Même ordre qu'avant dans le panneau : à la suite du personnage et de la maquette de vaisseau de l'éditeur.
        extensions.AddPlaceItem({.category = "Physique (en mode Jouer)", .label = "Chasseur", .name = "Chasseur",
                                 .icon = UI::Icon::Ship, .distance = FighterDistance, .build = [](Scene& scene, Entity entity) {
                                     AddFighterAgility(scene.Add<ShipComponent>(entity));
                                     scene.Add<HealthComponent>(entity, HealthComponent{.health = 500.0f});
                                     scene.Add<WarpDriveComponent>(entity);
                                     AddFighter(scene, entity);
                                 }});
        extensions.AddPlaceItem({.category = "Physique (en mode Jouer)", .label = "Chasseur Manta", .name = "Manta",
                                 .icon = UI::Icon::Ship, .distance = FighterDistance, .build = [](Scene& scene, Entity entity) {
                                     AddFighterAgility(scene.Add<ShipComponent>(entity));
                                     scene.Add<HealthComponent>(entity, HealthComponent{.health = 400.0f});
                                     scene.Add<WarpDriveComponent>(entity);
                                     AddManta(scene, entity, Manta);
                                 }});
        extensions.AddPlaceItem({.category = "Physique (en mode Jouer)", .label = "Chasseur Manta MK 7", .name = "Manta MK 7",
                                 .icon = UI::Icon::Ship, .distance = FighterDistance, .build = [](Scene& scene, Entity entity) {
                                     AddFighterAgility(scene.Add<ShipComponent>(entity));
                                     scene.Add<HealthComponent>(entity, HealthComponent{.health = 400.0f});
                                     scene.Add<WarpDriveComponent>(entity);
                                     AddManta(scene, entity, MantaMk7);
                                     AddMantaScreens(scene, entity);
                                 }});
        extensions.AddPlaceItem({.category = "Physique (en mode Jouer)", .label = "Frégate Bulwark", .name = "Bulwark",
                                 .icon = UI::Icon::Ship, .distance = FrigateDistance, .level = true, .below = 3.0, .foot = FrigateFoot,
                                 .build = [](Scene& scene, Entity entity) {
                                     // Lourde : plus lente et plus longue à virer qu'un chasseur, mais bien plus solide.
                                     ShipComponent& ship = scene.Add<ShipComponent>(entity);
                                     ship.maxSpeed = 80.0f;
                                     ship.acceleration = 7.0f;
                                     ship.turnRate = {25.0f, 20.0f, 35.0f};
                                     ship.turnAcceleration = {25.0f, 20.0f, 35.0f};
                                     scene.Add<HealthComponent>(entity, HealthComponent{.health = 2000.0f});
                                     scene.Add<WarpDriveComponent>(entity);
                                     AddBulwark(scene, entity);
                                 }});
        extensions.AddPlaceItem({.category = "Physique (en mode Jouer)", .label = "Cargo Drover", .name = "Drover",
                                 .icon = UI::Icon::Ship, .distance = FreighterDistance, .level = true, .below = 10.0, .foot = FreighterFoot,
                                 .build = [](Scene& scene, Entity entity) {
                                     // Lent et très long à virer. Sans pilote, il se pose sur ses pieds, ou reste où il
                                     // est dans l'espace.
                                     ShipComponent& ship = scene.Add<ShipComponent>(entity);
                                     ship.maxSpeed = 50.0f;
                                     ship.acceleration = 2.5f;
                                     ship.turnRate = {6.0f, 6.0f, 8.0f};
                                     ship.turnAcceleration = {3.0f, 3.0f, 4.0f};
                                     scene.Add<HealthComponent>(entity, HealthComponent{.health = 8000.0f});
                                     scene.Add<WarpDriveComponent>(entity);
                                     AddDrover(scene, entity);
                                 }});
        // À glisser ensuite sous un vaisseau dans la hiérarchie.
        extensions.AddPlaceItem({.category = "Physique (en mode Jouer)", .label = "Tourelle double", .name = "Tourelle double",
                                 .icon = UI::Icon::Cube, .distance = 10.0,
                                 .build = [](Scene& scene, Entity entity) { AddTwinTurret(scene, entity, 1); }});
        extensions.AddPlaceItem({.category = "Physique (en mode Jouer)", .label = "Station (maquette)", .name = "Station",
                                 .icon = UI::Icon::Ship, .distance = StationDistance, .level = true, .below = 12.0,
                                 .build = [](Scene& scene, Entity entity) {
                                     // Immobile : ni moteurs, ni chute, ni warp ; sa gravité tient les personnages sur ses ponts.
                                     ShipComponent& ship = scene.Add<ShipComponent>(entity);
                                     ship.maxSpeed = 0.0f;
                                     ship.acceleration = 0.0f;
                                     ship.turnRate = {};
                                     ship.strafeSpeed = 0.0f;
                                     ship.levelAssist = false;
                                     ship.fallsWithoutPilot = false;
                                     AddStation(scene, entity);
                                 }});
        extensions.AddPlaceItem({.category = "Physique (en mode Jouer)", .label = "Cible", .name = "Cible", .icon = UI::Icon::Cube,
                                 .build = [](Scene& scene, Entity entity) {
                                     // Cube de 4 m à abattre : 100 points de vie, 10 obus du Gatling.
                                     scene.Get<TransformComponent>(entity).scale = {4.0f, 4.0f, 4.0f};
                                     scene.Add<MeshRendererComponent>(entity, MeshType::Cube, Math::LinearColor::FromSrgb8(200, 70, 50));
                                     scene.Add<ColliderComponent>(entity);
                                     scene.Add<HealthComponent>(entity);
                                 }});
        // Porte du hangar : 34 m de haut, à hauteur de la caméra.
        extensions.AddPlaceItem({.category = "Espace", .label = "Station orbitale", .name = "Station orbitale", .icon = UI::Icon::Ship,
                                 .distance = OrbitalStationDistance, .level = true, .below = 17.0, .dropToGround = false,
                                 .build = [](Scene& scene, Entity entity) { AddOrbitalStation(scene, entity); }});
    }

    void RegisterWeaponMount(EditorExtensions& extensions) {
        extensions.AddMountRule(MountRule{
            .title = "Emport",
            .isPart = [](const Scene& scene, Entity entity) { return scene.TryGet<WeaponComponent>(entity) != nullptr; },
            .isMount = [](const Scene& scene, Entity entity) { return scene.TryGet<HardpointComponent>(entity) != nullptr; },
            .refusal = [](const Scene& scene, Entity weapon, Entity hardpoint) -> std::string {
                const auto* component = scene.TryGet<WeaponComponent>(weapon);
                const auto* mount = scene.TryGet<HardpointComponent>(hardpoint);
                if (!component || !mount) {
                    return {};
                }
                if (std::string refusal = Weapons::GetRefusal(*mount, *component); !refusal.empty()) {
                    return refusal;
                }
                for (const Entity other : scene.GetRegistry().view<const WeaponComponent>()) {
                    if (other != weapon && scene.GetParent(other) == hardpoint) {
                        return "cet emport porte déjà une arme (« " + scene.Get<NameComponent>(other).name + " »)";
                    }
                }
                return {};
            },
        });
    }
}
