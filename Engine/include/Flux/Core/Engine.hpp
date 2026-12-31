#pragma once

#include "Flux/Core/EditorExtensions.hpp"
#include "Flux/Core/HudScale.hpp"
#include "Flux/Core/Project.hpp"
#include "Flux/Core/Simulation.hpp"
#include "Flux/Core/SimulationClock.hpp"
#include "Flux/Export.hpp"
#include "Flux/Graphics/Camera.hpp"
#include "Flux/Graphics/FlyCameraController.hpp"
#include "Flux/Math/Box3.hpp"
#include "Flux/Math/Vector2.hpp"
#include "Flux/Planetology/CloudQuality.hpp"
#include "Flux/Planetology/GroundDetail.hpp"
#include "Flux/Planetology/VegetationDistance.hpp"
#include "Flux/Renderer/AmbientOcclusion.hpp"
#include "Flux/Renderer/ContactShadows.hpp"
#include "Flux/Renderer/ModelDetail.hpp"
#include "Flux/Renderer/Upscaling.hpp"
#include "Flux/Scene/ComponentRegistry.hpp"
#include "Flux/Scene/PlayerCommand.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/Scene/SceneSerializer.hpp"
#include "Flux/Scene/ScreenUi.hpp"
#include "Flux/Scene/Projectiles.hpp"
#include "Flux/Scene/Ships.hpp"
#include "Flux/UI/DrawList.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <span>
#include <vector>
#include <string_view>

namespace Flux {
    class AudioSystem;
    class DebugDraw;
    class Notice;
    class InputActions;
    struct GamepadSettings;
    class InterfaceBindings;
    class InterfaceLibrary;
    class JobSystem;
    class LoadingScreen;
    class PhysicsWorld;
    class FrameStats;
    class Input;
    class PlayerCamera;
    struct InjectedCommand;
    class GameSaves;
    class Renderer;
    class TransformInterpolation;
    class Window;

    namespace UI {
        class Context;
    }

    namespace Interface {
        struct Document;
        struct Element;
        enum class ButtonAction : std::uint8_t;
    }

    struct EngineConfig {
        std::string title = "Flux";
        Math::Vector2i windowSize{1280, 720}; // taille de la fenêtre restaurée si maximized
        bool maximized = false;
        bool fullscreen = false; // plein écran sans bordure ; Alt+Entrée ou F11 bascule
        bool showDebugOverlay = true; // panneau « Moteur » : fps, GPU, V-Sync, caméra (le jeu ; l'éditeur a les siens)
        // Interface de la scène (textes à l'écran) sur toute la fenêtre. L'éditeur la dessine lui-même, dans sa vue.
        bool drawScreenUi = true;
        // Écran de chargement après chaque scène chargée en jeu : la scène reste cachée et le jeu arrêté tant que le
        // sol des planètes et ses textures ne sont pas prêts. L'éditeur a déjà sa scène affichée : il s'en passe.
        bool loadingScreen = true;
        // Caméra vol libre (ZQSD + clic droit) quand aucun personnage n'est dirigé par le joueur : l'éditeur seulement.
        // Le jeu arrive directement sur le personnage ; sans personnage (écran titre), la caméra ne bouge pas.
        bool freeCamera = true;
        // Police de l'interface, dans assets/fonts : FluxUI et textes à l'écran sans police choisie (Arimo si absente).
        std::string uiFont = "Arimo.ttf";
        bool vsync = true;
        std::uint32_t swapchainImages = 3; // Renderer::SetSwapchainImages
        bool temporalAA = true; // anticrénelage temporel (TAA), en Natif
        Upscaling upscaling = DefaultUpscaling;
        float sharpness = DefaultSharpness;
        float fieldOfView = DefaultFieldOfView; // degrés, voir Engine::SetFieldOfView
        float hudScale = DefaultHudScale; // voir Engine::SetHudScale
        GroundDetail groundDetail = DefaultGroundDetail;
        CloudQuality cloudQuality = DefaultCloudQuality;
        VegetationDistance vegetationDistance = DefaultVegetationDistance;
        ModelDetail modelDetail = DefaultModelDetail;
        AmbientOcclusionQuality ambientOcclusion = DefaultAmbientOcclusionQuality;
        ContactShadowQuality contactShadows = DefaultContactShadowQuality;
        bool bloom = true; // à Renderer::DefaultBloom, sinon coupé
        float volume = 1.0f; // volume général, 0 à 1
    };

    // État du jeu : l'éditeur démarre à l'arrêt (on édite la scène), Ars Solaris.exe démarre en cours.
    enum class GameState {
        Stopped, // mise à jour du jeu non appelée : ni animation, ni panneaux du jeu
        Running,
        Paused,  // mise à jour appelée avec un temps écoulé nul : le jeu est figé mais ses panneaux restent
    };

    // Rectangle de l'écran, en pixels de la fenêtre, où le jeu est montré.
    struct HudView {
        Math::Vector2f min;
        Math::Vector2f max;
        float scale = DefaultHudScale; // Engine::SetHudScale : à multiplier aux tailles des affichages
        Math::Vector2f GetSize() const { return max - min; }
        Math::Vector2f GetCenter() const { return (min + max) * 0.5f; }
    };

    class FLUX_API Engine {
        public:
        // Fonction du jeu ou de l'éditeur ; quand elle est appelée (chaque image ou chaque pas) : voir SetGameUpdate,
        // AddGameSystem, SetEditorUpdate.
        using UpdateFunction = std::function<void(Engine& engine, double deltaSeconds)>;
        // Demande de fermeture de la fenêtre : retourne false pour l'annuler (modifications à enregistrer...).
        using CloseFunction = std::function<bool(Engine& engine)>;
        // Fonction C++ appelée par un bouton d'interface (action « Fonction C++ »), ou à la place de « Quitter le jeu ».
        using InterfaceFunction = std::function<void(Engine& engine)>;

        explicit Engine(const EngineConfig& config = {});
        ~Engine();

        Engine(const Engine&) = delete;
        Engine& operator=(const Engine&) = delete;

        // Boucle principale ; retourne le code de sortie du programme.
        int Run();
        void RequestQuit();

        Window& GetWindow();
        Renderer& GetRenderer();
        // Cadence et temps du GPU par image, en moyenne sur une demi-seconde, mesurés même panneau Moteur fermé (temps du
        // GPU négatif : inconnu).
        double GetFps() const { return m_fps; }
        double GetGpuMilliseconds() const;
        // Mesures du panneau Moteur (cadence, temps du CPU et du GPU, exposition, scène, mémoire), en JSON : outils
        // (serveur MCP de l'éditeur). Les temps du GPU passe par passe n'y sont que si Renderer::RequestDetailedTimings
        // a été demandé pendant la dernière demi-seconde.
        std::string GetStatsJson() const;
        // Interface FluxUI de la frame en cours (panneaux décrits dans la fonction de mise à jour du jeu).
        UI::Context& GetUi();
        Camera& GetCamera() { return m_camera; }
        // Champ de vision du joueur (degrés, horizontal en 16:9, borné à MinFieldOfView..MaxFieldOfView) : la caméra
        // le prend tout de suite, et le pilote l'élargit un peu en accélérant (PlayerCamera).
        void SetFieldOfView(float degrees);
        float GetFieldOfView() const { return m_fieldOfView; }
        // Taille du HUD (x la taille d'origine), donnée aux affichages du jeu par HudView::scale.
        void SetHudScale(float scale);
        float GetHudScale() const { return m_hudScale; }
        // Le même en angle vertical (radians), celui de Camera::verticalFov hors accélération.
        float GetBaseVerticalFov() const { return m_baseVerticalFov; }
        FlyCameraController& GetCameraController() { return m_cameraController; }
        // Le monde simulé (scène, physique, projectiles, pas fixe), sans ce qui s'affiche.
        Simulation& GetSimulation() { return m_simulation; }
        Scene& GetScene() { return m_simulation.GetScene(); }
        // Types de composants sauvegardés et affichés dans l'inspecteur : ceux du moteur, puis ceux du jeu
        // (à enregistrer dans FluxRegisterGame, avant de charger une scène qui les utilise).
        ComponentRegistry& GetComponents() { return m_simulation.GetComponents(); }
        // Ce que le jeu ajoute à l'éditeur (objets du panneau Placer) : l'éditeur ne connaît pas les composants du jeu.
        EditorExtensions& GetEditorExtensions() { return m_editorExtensions; }

        // Projet ouvert (nullptr sans projet) : dossier des assets, scène de démarrage.
        void SetProject(Project project);
        const Project* GetProject() const { return m_simulation.GetProject(); }
        Project* GetProject() { return m_simulation.GetProject(); }
        // Lecture des prefabs du projet (assets), pour charger et enregistrer les scènes qui en ont ; sans projet,
        // aucun prefab n'est lisible. Une seule pour tout le projet : les textes lus y restent tant que les fichiers
        // ne changent pas.
        const SceneSerializer::PrefabReader& GetPrefabReader() const { return m_simulation.GetPrefabReader(); }

        // Image du projet (chemin relatif au dossier des assets, « textures/logo.png ») chargée pour l'overlay :
        // voir Renderer::LoadTexture. nullopt sans projet, ou si le fichier est absent ou illisible.
        std::optional<UI::TextureInfo> LoadAssetTexture(std::string_view relativePath);
        // Police du projet (chemin relatif au dossier des assets, « Polices/Orbitron.ttf ») : voir Renderer::LoadFont.
        std::optional<UI::FontRef> LoadAssetFont(std::string_view relativePath);
        // Interface du projet (fichier .fluxui, chemin relatif au dossier des assets), relue quand le fichier change :
        // l'éditeur d'interface enregistre, le jeu se met à jour. nullptr sans projet, ou si le fichier est absent ou
        // illisible (l'erreur va dans la console).
        const Interface::Document* LoadInterface(std::string_view relativePath);
        // Réglages de ScreenUi::Draw pour la scène : images, polices et interfaces du projet. Pendant le jeu, les interfaces
        // réagissent à la souris (cases, curseurs, boutons, fenêtres déplacées).
        ScreenUi::DrawOptions GetScreenUiOptions();
        // Vrai si la souris était sur une interface du jeu à l'image précédente : ses clics ne vont pas au jeu.
        bool InterfaceWantsMouse() const { return m_interfaceWantsMouse; }
        // Le jeu montre une fenêtre qui demande la souris (menu, inventaire) : à rappeler à chaque image tant qu'elle est
        // ouverte, depuis l'étape Hud. À l'image suivante, le curseur est libre même aux commandes d'un vaisseau, les clics
        // ne sont plus des actions (tirer, viser) et Échap n'ouvre ni ne ferme les interfaces de la scène : il est au jeu.
        // Le clavier et la manette continuent de jouer. mouseOver : la souris est sur ce que le jeu dessine lui-même hors de
        // FluxUI, son clic ne vise pas la scène (InterfaceWantsMouse).
        void HoldCursor(bool mouseOver = false);
        bool IsCursorHeld() const { return m_cursorHeld; }
        // Éditeur : false fige la caméra en vol libre (la souris et le clavier servent à l'éditeur d'interface).
        void SetCameraInputEnabled(bool enabled) { m_cameraInputEnabled = enabled; }

        // Fonction appelée par les boutons dont l'action est « Fonction C++ » et la cible ce nom (remplace celle du
        // même nom). Appelée à la fin de la frame, hors du dessin : elle peut changer la scène. Le moteur les retire
        // toutes quand le module de jeu est déchargé (leur code est dans sa DLL).
        void RegisterInterfaceFunction(std::string name, InterfaceFunction function);
        void UnregisterInterfaceFunction(std::string_view name);
        void ClearInterfaceFunctions();
        // Ce que fait un bouton « Quitter le jeu », demandé par le jeu : à la fin de la frame, le mode Jouer de l'éditeur s'arrête,
        // ou la fenêtre du jeu se ferme.
        void RequestGameQuit();
        // Remplace la fermeture de la fenêtre pour l'action « Quitter le jeu » (l'éditeur arrête le mode Jouer).
        void SetGameQuitHandler(InterfaceFunction handler) { m_gameQuitHandler = std::move(handler); }
        // Interfaces en jeu (une copie par entité, créée quand elle est dessinée la première fois) : ouvre ou ferme
        // l'élément de ce nom dans toutes ; false si aucune n'en a.
        bool SetInterfaceWindowOpen(std::string_view name, bool open);
        // Liaisons des interfaces (champ « Liaison » d'une case, d'un curseur, d'une liste déroulante, d'une barre de
        // progression ou d'un texte) : une valeur nommée, lue à chaque image pour l'afficher, et changée par set quand
        // le joueur touche la case (0 ou 1), le curseur ou la liste (numéro du choix ; sans set : en lecture seule). Le moteur fournit les siennes (« V-Sync »,
        // « Volume général », « Images par seconde ») ; celles du jeu remplacent une valeur du même nom et sont
        // retirées avec ses fonctions quand le module de jeu est déchargé.
        //     engine.BindInterfaceValue("Vie", [] { return g_vie; });
        //     engine.BindInterfaceValue("Sensibilité", [] { return g_sensibilite; }, [](double v) { g_sensibilite = v; });
        //     engine.BindInterfaceText("Nom du vaisseau", [] { return g_nom; });
        //     engine.BindInterfaceText("Nom du joueur", [] { return g_nom; }, [](std::string nom) { g_nom = std::move(nom); });
        void BindInterfaceValue(std::string name, std::function<double()> get, std::function<void(double)> set = {});
        // set : un champ de texte lié y envoie ce que le joueur écrit (sans set : en lecture seule).
        void BindInterfaceText(std::string name, std::function<std::string()> get, std::function<void(std::string)> set = {});
        // Valeur à choix (numéro, 0 le premier) : une liste déroulante liée montre ces choix-là.
        //     engine.BindInterfaceChoice("Difficulté", {"Facile", "Normale", "Difficile"}, [] { return g_niveau; },
        //                                [](double v) { g_niveau = static_cast<int>(v); });
        void BindInterfaceChoice(std::string name, std::vector<std::string> options, std::function<double()> get,
                                 std::function<void(double)> set);
        // Dessin du jeu dans un cadre d'une interface (champ « Liaison » du cadre) : ce que les éléments ne savent pas
        // faire (horizon artificiel, carte, cadran). Appelé à chaque image où le cadre est visible, sous ses enfants ;
        // min et max : le cadre, en pixels ; scale : pixels par pixel de référence. Retiré comme une valeur.
        //     engine.BindInterfaceDrawing("Radar", [](UI::DrawList& list, Math::Vector2f min, Math::Vector2f max, float scale) { ... });
        using InterfaceDrawing = std::function<void(UI::DrawList& list, Math::Vector2f min, Math::Vector2f max, float scale)>;
        void BindInterfaceDrawing(std::string name, InterfaceDrawing draw);
        void UnbindInterfaceValue(std::string_view name);
        // Valeur liable, pour l'éditeur : son nom, sa catégorie (« Graphismes », « Son », « Informations », « Jeu »
        // pour celles du jeu, « Touches » pour les touches des actions) et ses choix (valeur à choix seulement).
        struct InterfaceValueInfo
        {
            std::string name;
            std::string_view category;
            std::vector<std::string> options;
        };
        // Celles du moteur puis du jeu, puis les touches.
        std::vector<InterfaceValueInfo> GetInterfaceValues() const;
        // Premier élément de ce nom dans les interfaces en jeu (lire une case, un curseur ; changer un texte) ;
        // nullptr hors du jeu ou si aucune n'en a. Valable jusqu'à la fin de la frame.
        Interface::Element* FindInterfaceElement(std::string_view name);
        // Une fenêtre ouverte « Met le jeu en pause » à l'image précédente : le jeu reçoit un temps écoulé nul.
        bool IsInterfacePausing() const { return m_interfacePaused; }

        // Boîte englobante du maillage d'une entité, dans son repère (avant sa transformation) : le cube unité pour
        // un cube (MeshRendererComponent) ou un modèle sans fichier lisible, celle du modèle sinon (chargé au besoin) ;
        // à défaut, celle de sa capsule de personnage ou de sa forme de collision. nullopt si l'entité n'a rien de
        // tout cela. Sert à la sélection dans la vue et à son contour.
        std::optional<Math::Box3f> GetMeshBounds(Entity entity);
        // Noms des animations du modèle 3D de l'entité (ModelComponent) ; vide sans modèle ou sans animation.
        std::vector<std::string> GetAnimationNames(Entity entity);
        // Noms des matériaux du modèle 3D de l'entité (ModelComponent), dans l'ordre du fichier ; vide sans modèle ou
        // tant qu'il n'est pas chargé.
        std::vector<std::string> GetMaterialNames(Entity entity);
        // Noms des formes (morph targets) du modèle 3D de l'entité, dans l'ordre du fichier ; vide sans forme ou tant
        // que le modèle n'est pas chargé.
        std::vector<std::string> GetMorphNames(Entity entity);
        // Aperçu d'un matériau multicouche (.fluxmat) ou de la liste des matériaux d'un modèle, réglés dans l'éditeur
        // sans être enregistrés : `text` remplace le fichier pour le rendu ; vide : le fichier de nouveau.
        void PreviewMaterial(const std::filesystem::path& file, std::string text);

        // Remplace la scène par celle du fichier (chemin relatif au dossier des assets, « scenes/Demo.scene.json »)
        // à la fin de la frame en cours : ce qui se passe pendant la frame voit encore l'ancienne scène.
        // Utilisé par SceneChangeComponent, et par le code du jeu. Sans effet si le jeu est arrêté (éditeur hors du
        // mode Jouer) ; en cas d'échec (fichier absent...), la scène actuelle reste et l'erreur va dans la console.
        void RequestScene(std::string relativePath);
        // Charge tout de suite la scène du fichier (scène de démarrage du jeu) ; pendant le jeu, son monde physique
        // est préparé aussitôt (voir PhysicsWorld::Prepare). En cas d'échec, la scène actuelle reste.
        std::expected<void, std::string> LoadScene(const std::filesystem::path& path);
        // Fichier de la scène chargée en dernier (LoadScene, changement de scène, reprise), vide sinon.
        const std::filesystem::path& GetScenePath() const { return m_scenePath; }
        // Sauvegarde rapide (F8) : reprise à la fin de l'image (si le jeu la demande), joueur remis sur son siège ; false
        // sans sauvegarde. Si la scène a été modifiée dans l'éditeur depuis, c'est sa version actuelle qui est chargée,
        // avec ce que la partie y avait changé (vaisseaux, joueur ; voir SceneMerge). Effacée par DeleteQuickSave (F7).
        bool ResumeQuickSave();
        void DeleteQuickSave();
        // Parties sauvegardées par emplacement nommé (la sauvegarde rapide en est un) : voir GameSaves.
        GameSaves& GetGameSaves() { return *m_gameSaves; }
        // Mode Jouer de l'éditeur, après SetGameState : fichier de la scène éditée et son texte au lancement (format
        // d'un fichier de scène). Une sauvegarde rapide faite pendant ce jeu, reprise plus tard par le jeu, prend alors
        // les modifications faites depuis dans l'éditeur. Chemin vide (scène jamais enregistrée) : pas de fusion.
        void SetPlayedScene(std::filesystem::path path, std::string text);

        // Monde physique du jeu en cours, préparé au lancement du jeu et à chaque changement de scène ; nullptr à
        // l'arrêt. Tous partagent le contexte physique du moteur, créé avec lui. Voir PhysicsWorld, PhysicsContext.
        PhysicsWorld* GetPhysics() { return m_simulation.GetPhysics(); }
        // Son : volume général, sons lancés par le jeu. Voir AudioSystem.
        AudioSystem& GetAudio() { return *m_audio; }
        // Caméra du joueur pendant le jeu (suivi du personnage, cockpit, vue extérieure, manche du pilote) : le
        // moteur l'appelle à chaque image (HandleInput, Place), le jeu peut la lire et la régler. Voir PlayerCamera.
        PlayerCamera& GetPlayerCamera() { return *m_playerCamera; }
        // Message court en haut de l'écran (« Partie sauvegardée »), quelques secondes. Voir Notice.
        Notice& GetNotice() { return *m_notice; }
        // Traits de débogage dans la scène (lignes, flèches, boîtes, sphères), pour cette image ou quelques secondes ;
        // vidés au changement de scène et au déchargement du jeu. Voir DebugDraw.
        DebugDraw& GetDebugDraw() { return *m_debugDraw; }

        // Actions d'entrée (« Avancer », « Sauter »...) : le moteur déclare les siennes, le jeu ajoute les siennes
        // (et les retire au déchargement). Les touches choisies par le joueur sont gardées dans Touches.json, à côté
        // de l'exécutable.
        InputActions& GetInputActions() { return *m_inputActions; }
        // Action tenue, ou enfoncée à cette image ; false pendant la saisie dans un champ et pendant qu'une touche
        // est en cours de réassignation. Pour l'affichage et les menus seulement : pendant un pas de simulation, le
        // jeu lit GetPlayerCommand (refusé en Debug), pour que la même simulation tourne demain sur un serveur.
        bool IsActionDown(std::string_view name) const;
        bool WasActionPressed(std::string_view name) const;
        // Réassignation de la touche principale d'une action (bouton d'interface « Changer une touche ») : la
        // prochaine touche enfoncée la remplace, Échap annule. gamepad : son bouton de manette (« Changer un bouton de
        // manette »), seuls les boutons de la manette comptent, Échap ou Menu annulent.
        void StartKeyRebinding(std::string action, bool gamepad = false);
        const std::string& GetKeyRebinding() const { return m_rebindingAction; }
        bool IsGamepadRebinding() const { return m_rebindingGamepad; }
        // Clavier et souris par défaut ; la manette garde les siens.
        void ResetInputActions();
        // Boutons et réglages de la manette par défaut.
        void ResetGamepad();

        // Mise à jour du jeu, à chaque pas de simulation (deltaSeconds = SimulationClock::StepSeconds, jamais en
        // pause) ; un module de jeu doit la retirer (nullptr) avant d'être déchargé.
        void SetGameUpdate(UpdateFunction update);
        // Systèmes du jeu (missions...) : fonctions du module de jeu appelées pendant le jeu à une étape précise,
        // dans l'ordre d'ajout. Interaction, BeforePhysics et AfterPhysics tournent à chaque pas de simulation (pas
        // fixe, 0 à 4 par image) et y lisent les touches retenues depuis le pas précédent ; Hud, à chaque image. Le moteur garde les briques (composants, projectiles, vol...), le jeu
        // décide de leur usage. Retirés tous quand le module de jeu est déchargé (leur code est dans sa DLL).
        enum class GameStage {
            Interaction, // avant les sièges, hors pause : peut prendre la touche Interagir (Simulation::ConsumeInteraction)
            BeforePhysics, // après le vol des vaisseaux : pilote automatique, warp, IA (mener des vaisseaux)
            AfterPhysics,  // après les projectiles, avant l'animation : tout est à sa place, les tirs partent
            Hud,         // indications à l'écran, après la scène et les infos de vol (jeu en cours, joueur présent)
            Reset,       // scène chargée ou jeu arrêté : oublier ce qui tenait à l'ancienne scène (deltaSeconds = 0)
            Replication, // monde répliqué (Simulation::SetReplicated) : seule étape d'un pas, l'état du serveur arrive
            // À chaque image pendant le jeu (deltaSeconds = durée de l'image, 0 en pause), après les pas et la caméra du
            // joueur, avant le son et le rendu : ce qui suit l'affichage et non la simulation (caméra réglée par le jeu,
            // effets, traits de débogage). Avec ou sans personnage du joueur, pas pendant l'écran de chargement.
            Frame,
        };
        // Remplace le système du même nom.
        void AddGameSystem(GameStage stage, std::string name, UpdateFunction function);
        void RemoveGameSystem(std::string_view name);
        // Retire aussi les données de sauvegarde (AddGameSaveData).
        void ClearGameSystems();
        // Sauvegardes (GameSaves) : l'état propre d'un système du jeu (mission en cours...), que la scène ne garde pas. save
        // le donne en texte (son format ; vide : rien à garder), load le reçoit au chargement, après la scène et
        // l'étape Reset (ses entités sont là, retrouvées par Scene::FindById). Remplace celles du même nom.
        using SaveFunction = std::function<std::string(Engine& engine)>;
        using LoadFunction = std::function<void(Engine& engine, std::string_view data)>;
        void AddGameSaveData(std::string name, SaveFunction save, LoadFunction load);
        void RemoveGameSaveData(std::string_view name);
        // Personnage du joueur pendant le jeu, NullEntity sinon.
        Entity GetPlayer() const { return GetFollowedPlayer(); }
        // Commande du joueur qui dirige ce personnage pour le pas en cours (touches, manche, vue) ; vide pour un
        // personnage sans joueur. Pour l'instant, seul le joueur de cet écran (GetPlayer) en a une, et il l'a aussi
        // sans personnage (GetPlayer() == NullEntity : vol libre de l'éditeur).
        const PlayerCommand& GetPlayerCommand(Entity player) const;
        // Éditeur (outil « input » de Claude) : actions ajoutées à celles du clavier pendant seconds, puis relâchées
        // seules. held : tenues tout du long ; pressed : un seul appui (mode voyage, interagir) ; stick : manche du
        // pilote (lacet, tangage, de -1 à 1) à la place de celui de la souris. Remplace la commande ajoutée d'avant ;
        // oubliée à l'arrêt du jeu.
        void InjectCommand(std::span<const InputActionId> held, std::span<const InputActionId> pressed,
                           std::optional<Math::Vector2f> stick, double seconds);
        void ClearInjectedCommand();
        // Projectiles en vol : ceux que le jeu y ajoute (ses armes) avancent, touchent et sont dessinés par le moteur.
        std::vector<Projectile>& GetProjectiles() { return m_simulation.GetProjectiles(); }
        // Projectiles arrivés sur un corps à cette image (l'éclat d'impact est déjà montré) : au jeu d'en retirer
        // les dégâts, à l'étape AfterPhysics.
        std::span<const ProjectileHit> GetProjectileHits() const { return m_simulation.GetProjectileHits(); }
        // Pointeur virtuel du pilote (le manche de la souris), pour l'afficher : -1 à 1 au bord de son cercle, x vers
        // la droite, y vers le bas ; nul quand le joueur ne pilote pas ou que la souris est libérée (Alt, menu).
        Math::Vector2f GetSteerPointer() const;
        // Zone de l'écran où le jeu est montré, pour y placer ses affichages (HUD) : la fenêtre entière, ou la vue de
        // la scène dans l'éditeur.
        HudView GetHudView() const;
        // Éditeur, à chaque image du mode Jouer : sa vue de la scène. Le HUD du jeu s'y dessine alors, comme dans le jeu.
        void SetHudView(Math::Vector2f viewMin, Math::Vector2f viewMax) { m_hudView = HudView{viewMin, viewMax, m_hudScale}; }
        // Planète la plus proche du vaisseau, altitude, air (aide au pilotage, infos de vol du jeu). Recrée le relief
        // seulement quand la planète change.
        FlightState GetFlightState(Entity ship);
        // Arrêter le jeu efface aussi son monde physique : il sera recréé d'après la scène au prochain lancement.
        void SetGameState(GameState state);
        GameState GetGameState() const { return m_gameState; }
        // Pas de simulation : leur nombre depuis le lancement du jeu, et où l'image dessinée tombe entre les deux
        // derniers (GetAlpha).
        const SimulationClock& GetSimulationClock() const { return m_simulation.GetClock(); }
        // Écran de chargement affiché (EngineConfig::loadingScreen) : le jeu (physique, module du jeu) attend.
        bool IsLoading() const;
        // Outils (panneaux de l'éditeur), appelés après le jeu : ils voient la scène telle que le jeu l'a laissée.
        void SetEditorUpdate(UpdateFunction update);
        // Appelée quand l'utilisateur ferme la fenêtre ; sans fonction, la fenêtre se ferme toujours.
        void SetCloseRequestHandler(CloseFunction handler);

        private:
        std::unique_ptr<Window> m_window;
        // Fils de travail du moteur (enregistrement du rendu) : avant le Renderer, détruits après lui.
        std::unique_ptr<JobSystem> m_jobs;
        std::unique_ptr<Renderer> m_renderer;
        std::unique_ptr<UI::Context> m_ui;
        // Scène, composants, physique, projectiles et pas fixe : ce qu'un serveur ferait tourner sans affichage.
        Simulation m_simulation;
        EditorExtensions m_editorExtensions;
        UpdateFunction m_gameUpdate;
        struct GameSystem
        {
            GameStage stage;
            std::string name;
            UpdateFunction function;
        };
        std::vector<GameSystem> m_frameSystems; // étapes Hud et Frame ; les autres tournent dans la simulation
        GameState m_gameState = GameState::Running;
        UpdateFunction m_editorUpdate;
        CloseFunction m_closeRequestHandler;
        // Provisoire : la caméra et son pilotage iront dans le viewport de l'éditeur.
        Camera m_camera;
        float m_fieldOfView = DefaultFieldOfView;
        float m_hudScale = DefaultHudScale;
        float m_baseVerticalFov = VerticalFovFromFieldOfView(DefaultFieldOfView);
        FlyCameraController m_cameraController;
        bool m_quitRequested = false;
        bool m_showDebugOverlay = true;
        bool m_drawScreenUi = true;
        std::optional<HudView> m_hudView; // donnée par l'éditeur pour cette image
        bool m_freeCamera = true;
        bool m_cameraFollowedPlayer = false; // la caméra suivait le joueur à l'image d'avant (roulis remis à 0 en vol libre)
        std::optional<std::string> m_requestedScene;
        std::filesystem::path m_scenePath;
        std::unique_ptr<AudioSystem> m_audio;
        std::unique_ptr<InterfaceLibrary> m_interfaces;
        std::unique_ptr<InputActions> m_inputActions;
        // Services du moteur, publics (PlayerCamera, Notice, GameSaves) ou privés (src/Core) : derrière un pointeur,
        // leur détail ne recompile pas tout ce qui inclut Engine.hpp.
        std::unique_ptr<InterfaceBindings> m_interfaceBindings; // valeurs, fonctions et actions des interfaces
        std::unique_ptr<PlayerCamera> m_playerCamera;           // caméra qui suit le joueur, cockpit, vue extérieure
        std::unique_ptr<Notice> m_notice;                       // message court en haut de l'écran
        std::unique_ptr<LoadingScreen> m_loadingScreen;
        std::unique_ptr<GameSaves> m_gameSaves;                 // F7 / F8 / F9 et parties nommées
        std::unique_ptr<DebugDraw> m_debugDraw;                 // traits de débogage
        std::unique_ptr<FrameStats> m_frameStats;               // temps moyens du panneau Moteur
        std::unique_ptr<InjectedCommand> m_injected; // commande ajoutée par l'éditeur (InjectCommand)
        std::unique_ptr<Input> m_stepInput; // touches retenues pour le prochain pas (Input::Accumulate)
        bool m_inStep = false;              // pendant un pas : le jeu lit GetPlayerCommand, pas le clavier
        // Actions lues par le moteur, par leur bit dans PlayerCommand : la marche (SampleLocalCommand) et celles du client.
        struct EngineActions
        {
            InputActionId forward, back, left, right, changeView, quickSave, quickLoad, deleteSave;
        } m_actions{};
        std::unique_ptr<TransformInterpolation> m_interpolation; // places dessinées entre deux pas
        std::uint64_t m_frame = 0;
        bool m_interfaceWantsMouse = false; // à l'image précédente
        bool m_interfaceMouseNow = false;   // à l'image en cours, d'après les interfaces déjà dessinées
        bool m_interfaceWantsKeyboard = false; // un champ de texte avait le clavier à l'image précédente
        bool m_interfaceKeyboardNow = false;
        bool m_cursorHeld = false;    // HoldCursor, à l'image précédente
        bool m_cursorHeldNow = false; // à l'image en cours
        bool m_mouseMuted = false;    // clics retenus : jusqu'à ce que le bouton qui a fermé la fenêtre soit relâché
        bool m_cameraInputEnabled = true;
        bool m_interfacePaused = false;    // à l'image précédente
        bool m_interfacePausedNow = false; // à l'image en cours
        bool m_interfaceCovered = false;   // une fenêtre opaque cachait la scène à l'image précédente
        bool m_interfaceCoversNow = false; // une fenêtre opaque cache la scène à l'image en cours
        // Dernière interface dessinée dont une fenêtre opaque cache tout, à l'image précédente puis en cours : celles
        // dessinées avant elle sont dessous, elles ne reçoivent pas la souris.
        Entity m_coveringInterface = NullEntity;
        Entity m_coveringInterfaceNow = NullEntity;
        bool m_escapeUsed = false;         // Échap a déjà servi à une interface dans cette image
        double m_fps = 0.0; // moyenne de la dernière demi-seconde (« Images par seconde »)
        std::string m_rebindingAction; // action dont on attend la nouvelle touche
        bool m_rebindingGamepad = false; // ... ou le nouveau bouton de manette
        bool m_inputActionsDirty = false; // réglage de la manette changé : Touches.json à écrire, curseur lâché
        bool m_keyCaptured = false;    // une touche a servi à la réassignation à cette image : le jeu ne la voit pas
        void CaptureKeyRebinding();
        void SaveInputActions() const;
        // Réglages de la manette (onglet Manette des options) : enregistrés avec les touches, donnés à la fenêtre.
        void SetGamepadSettings(const GamepadSettings& settings);
        InterfaceFunction m_gameQuitHandler;
        std::vector<Impact> m_impacts; // éclats des projectiles arrivés (GetProjectileHits), à dessiner

        // Un pas : changement de scène, sauvegarde rapide et vue du joueur, puis la simulation (Simulation::Step).
        void UpdateGameSystems(double deltaSeconds);
        // Entrées que voit le jeu : celles retenues pour le pas pendant un pas, sinon celles de l'image.
        const Input& GetCurrentInput() const;
        bool IsKeyboardFree() const; // ni saisie dans un champ, ni touche en cours de réassignation
        // Avant chaque pas : commande du joueur de cet écran d'après les touches retenues, la souris et la caméra.
        void SampleLocalCommand();
        void LoadRequestedScene();
        // Sauvegarde et chargement demandés pendant l'image (F8 / F9, GameSaves), faits à la fin.
        void RunGameSaves();
        // Recharge une sauvegarde, joueur remis sur son siège s'il y était.
        void LoadGameSave(const std::string& slot, bool resumes);
        // Scène modifiée depuis la sauvegarde : sa version actuelle fusionnée avec la partie (scène en cours intacte
        // en cas d'erreur).
        std::expected<void, std::string> LoadMergedSave(std::string_view slot, const std::filesystem::path& scenePath);
        // Nouvelle scène en place : ancien monde physique, projectiles et état du jeu oubliés, nouveau monde préparé.
        void SceneLoaded();
        // Personnage suivi par la caméra (celui du joueur), NullEntity sans jeu en cours ou sans personnage.
        Entity GetFollowedPlayer() const;
        void RunFrameSystems(GameStage stage, double deltaSeconds);
        std::optional<std::pair<Math::Vector2f, Math::Vector2f>> DrawInterface(const ScreenUi::InterfaceRequest& request);
        // owner : l'entité dont c'est l'interface, ou NullEntity pour le menu du projet (sa copie en jeu). inScene :
        // sur un écran de la scène (WorldScreenComponent), ni souris ni clavier, et sans effet sur la vue (pause, menu
        // couvrant).
        std::optional<std::pair<Math::Vector2f, Math::Vector2f>> DrawInterfaceFile(Entity owner, const std::string& file,
                                                                                    UI::DrawList& list, Math::Vector2f viewMin,
                                                                                    Math::Vector2f viewMax, bool placeholders,
                                                                                    bool needsRect, bool inScene = false);
        // Interfaces des écrans de la scène dans leurs textures (Renderer::BeginWorldScreen).
        void DrawWorldScreens();
    };
}
