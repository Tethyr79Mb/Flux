#pragma once

#include "Flux/Scene/Components/Core.hpp"
#include "Flux/SimExport.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Math/WorldPosition.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace Flux {
    class PhysicsContext;
    class Scene;

    // Commandes d'un personnage : celles du joueur pour le sien (CharacterComponent::player), ou celles qu'un système
    // du jeu donne à un personnage non joueur (IA à pied, Simulation::AddCharacterInput).
    struct CharacterInput
    {
        Math::Vector3f move; // direction voulue dans le plan du sol (repère du monde), longueur 0 à 1
        bool run = false;
        bool jump = false;
        // Direction à regarder quand il ne marche pas (repère du monde, ramenée dans le plan du sol) : un tireur à
        // l'arrêt se tourne vers sa cible. Nulle : il garde son cap.
        Math::Vector3f face;
    };

    // Monde physique (Jolt) d'une scène : les entités avec ColliderComponent et CharacterComponent y ont
    // un corps, créé par Prepare (au chargement de la scène) ou à leur première mise à jour. Aucun type Jolt ici.
    //
    // Échelle galaxie : les places sont en double, dans une ou plusieurs régions : un monde physique autour de chaque
    // groupe de joueurs (à moins de 1 000 km les uns des autres), qui les suit. Le reste va dans la région du joueur le
    // plus proche. En solo, une seule région. Chaque vaisseau ou station (ShipComponent) a son
    // propre monde, dans son repère, pour ses descendants : on y marche pendant qu'il vole ou tourne. Une entité
    // change de monde quand elle change de parent (sortir d'un vaisseau : la détacher de lui). Un personnage le fait
    // de lui-même : il passe à bord en montant sur le décor d'un vaisseau (rampe, pont), et en sort quand il quitte
    // ce décor au-dessus du sol du dehors ; il devient alors enfant du vaisseau, ou de ce qui l'entoure.
    //
    // Planètes (PlanetComponent) : leur sol est fait autour de ce qui peut le toucher, et elles attirent vers leur
    // centre (les personnages se tiennent debout selon elles). Une région est recentrée quand ses joueurs s'éloignent.
    class FLUX_SIM_API PhysicsWorld {
        public:
        // context : celui du moteur, partagé par tous ses mondes (voir PhysicsContext) ; vide : le monde a le sien.
        explicit PhysicsWorld(std::shared_ptr<PhysicsContext> context = nullptr);
        ~PhysicsWorld();

        PhysicsWorld(const PhysicsWorld&) = delete;
        PhysicsWorld& operator=(const PhysicsWorld&) = delete;

        // Crée les corps de toutes les entités de la scène et l'enveloppe des vaisseaux, sans avancer la simulation :
        // à appeler au chargement de la scène, pour que la première image de jeu n'ait rien à construire.
        void Prepare(Scene& scene);

        // Crée les corps des nouvelles entités et retire ceux des entités détruites (ou sans collision),
        // avance la simulation par pas fixes de 1/60 s, puis reporte positions et rotations dans la scène
        // (corps dynamiques et personnages). Les réglages d'une forme ou d'un corps modifiés après sa création
        // sont ignorés jusqu'au prochain monde.
        // inputs : commande de chaque personnage qui en a une (joué ou mené par le jeu) ; sans commande, il s'arrête.
        void UpdatePlayers(Scene& scene, double deltaSeconds, std::span<const std::pair<Entity, CharacterInput>> inputs);
        // Un seul joueur : la commande de GetPlayer().
        void Update(Scene& scene, double deltaSeconds, const CharacterInput& input);

        // Oublie le corps du personnage : il est refait à la prochaine mise à jour, là où le place sa
        // TransformComponent (le jeu le déplace d'un coup : évacué vers la station).
        void ResetCharacter(Entity character);

        // Dossier des assets de son contexte (voir PhysicsContext::SetAssetsDirectory).
        void SetAssetsDirectory(const std::filesystem::path& directory);

        // « Bas » de ce monde : (0, -9.81, 0) par défaut, remplacé par celui d'un WorldComponent dans la scène.
        void SetGravity(const Math::Vector3f& gravity);
        Math::Vector3f GetGravity() const;

        // « Haut » là où se trouve une entité (unitaire, repère du monde) : contre la gravité de son vaisseau, de la
        // planète qui l'attire, ou du monde. La caméra qui suit le joueur garde l'horizon droit selon lui.
        Math::Vector3f GetUp(const Scene& scene, Entity entity) const;
        // Gravité du dehors là où se trouve une entité (m/s², repère du monde) : celle des planètes ou du monde,
        // sans celle des vaisseaux. Nulle dans l'espace (aide au pilotage, ShipComponent::levelAssist). Sauf pour un
        // vaisseau garé dans un autre (enfant d'une station) : son dehors est le hangar, avec la gravité de son pont.
        Math::Vector3f GetOutsideGravity(const Scene& scene, Entity entity) const;
        // Densité de l'air du dehors là où se trouve une entité (1 : au sol sur Terre) : celle de l'atmosphère des
        // planètes ou du monde (WorldComponent::air). Le vaisseau y est porté (ShipComponent::airGrip).
        float GetOutsideAir(const Scene& scene, Entity entity) const;
        // Personnage dirigé par le joueur (le premier trouvé), NullEntity s'il n'y en a pas : la caméra le suit.
        Entity GetPlayer() const;
        // Distance libre (0 à `distance`) pour une sphère de rayon `radius` partant de `from` dans `direction`
        // (unitaire) : où poser la caméra qui suit `player` sans qu'elle entre dans un mur. Seuls les décors
        // immobiles et les coques l'arrêtent : ni les objets simulés, ni les personnages, ni la coque du vaisseau
        // où se trouve le joueur. ignoredShip : vaisseau entier ignoré (coque, décor de bord), pour la caméra qui le
        // suit de l'extérieur quand le joueur le pilote.
        float CastCamera(const Scene& scene, Entity player, const Math::WorldPosition& from, const Math::Vector3f& direction,
                         float distance, float radius, Entity ignoredShip = NullEntity) const;
        // Premier corps touché par le segment `from` -> `from + segment` (un projectile pendant une image), dans tous
        // les mondes : entité du corps (pour une coque vue du dehors, le vaisseau) et part du segment parcourue.
        // ignoredShip : vaisseau qui a tiré, jamais touché (sa coque, son décor de bord, ses copies au dehors).
        struct RayHit
        {
            Entity entity = NullEntity;
            float fraction = 1.0f;
        };
        std::optional<RayHit> CastRay(const Scene& scene, const Math::WorldPosition& from, const Math::Vector3f& segment,
                                      Entity ignoredShip = NullEntity) const;
        // Même rayon dans le seul monde d'un vaisseau, points dans le repère du vaisseau : ce qu'il a lui-même devant
        // une de ses pièces (une tourelle et sa coque). ignored : entité jamais touchée (la pièce elle-même).
        std::optional<RayHit> CastShipRay(Entity ship, const Math::Vector3d& from, const Math::Vector3f& segment,
                                          Entity ignored = NullEntity) const;
        // Nombre de corps (hors personnages), pour les tests et le panneau Moteur.
        int GetBodyCount() const;
        // Régions du dehors (groupes de joueurs éloignés), pour les tests.
        int GetRegionCount() const;
        // Tuiles du sol des planètes déjà faites, pour les tests.
        int GetGroundTileCount() const;
        // Troncs d'arbres des planètes déjà dans le monde, pour les tests.
        int GetGroundTreeCount() const;

        private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
