#pragma once

// Parties sauvegardées, à côté de l'exécutable (dossier Sauvegardes) : une par emplacement nommé (« rapide » pour
// F8 / F9, F7 l'efface ; le jeu choisit les autres : « partie », « auto »...). La scène est un fichier de scène
// ordinaire (on peut l'ouvrir dans l'éditeur) ; à côté, ce qu'elle ne garde pas : le siège où est assis le joueur,
// l'état des systèmes du jeu (Engine::AddGameSaveData) et la scène d'où la partie était partie, telle qu'elle était
// (fusion avec la scène modifiée depuis dans l'éditeur, voir SceneMerge). Sauvegarde et chargement demandés pendant
// l'image sont faits par le moteur à la fin (la scène change entre deux images).
//     engine.GetGameSaves().RequestSave("partie");
//     if (GameSaves::Exists("partie")) { engine.GetGameSaves().RequestLoad("partie"); }

#include "Flux/Core/Engine.hpp"
#include "Flux/Export.hpp"

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Flux {
    class FLUX_API GameSaves {
        public:
        // Emplacement de la sauvegarde rapide (F8 / F9 / F7, reprise au lancement : GameStartup).
        static constexpr std::string_view QuickSlot = "rapide";

        // Nom utilisable : lettres, chiffres, espace, « - » et « _ », 64 caractères au plus (un nom de fichier, jamais
        // un chemin).
        static bool IsValidSlot(std::string_view slot);
        static bool Exists(std::string_view slot);
        // false s'il n'y avait pas de sauvegarde.
        static bool Delete(std::string_view slot);
        // Emplacements sauvegardés, le plus récent d'abord.
        static std::vector<std::string> List();

        // Ce qu'un système du jeu a mis dans une sauvegarde (Engine::AddGameSaveData), sans la charger : de quoi la décrire
        // dans un menu. Lit un fichier : à garder, pas à demander à chaque image. Vide si elle n'en a pas.
        static std::optional<std::string> ReadData(std::string_view slot, std::string_view name);

        // Faits à la fin de l'image ; un nom invalide est refusé (message à l'écran). Le moteur l'annonce (« Partie
        // sauvegardée ») ; un chargement remplace la scène, comme Engine::RequestScene.
        void RequestSave(std::string slot);
        void RequestLoad(std::string slot);

        private:
        friend class Engine;

        void AddData(std::string name, Engine::SaveFunction save, Engine::LoadFunction load);
        void RemoveData(std::string_view name);
        void ClearData() { m_data.clear(); }

        struct Requests
        {
            std::optional<std::string> save;
            std::optional<std::string> load;
            bool resumes = false; // chargement demandé par Engine::ResumeQuickSave : son propre message
        };
        void RequestResume();
        Requests TakeRequests() { return std::exchange(m_requests, {}); }

        static std::filesystem::path GetSceneFile(std::string_view slot);
        // Copie de la scène d'où la partie était partie (SetScene), à fusionner avec sa version actuelle.
        static std::filesystem::path GetBaseSceneFile(std::string_view slot);

        // Fichier de la scène chargée (Engine::LoadScene) : son texte est gardé tel qu'au chargement, pour la fusion
        // si l'éditeur la modifie ensuite. Vide : scène jamais enregistrée, pas de fusion.
        void SetScene(std::filesystem::path path, std::string text);
        void SetScene(const std::filesystem::path& path);
        // Scène d'où partait la partie sauvegardée, si la sauvegarde le dit et que sa copie est lisible : son fichier,
        // son texte d'alors, et si le fichier a changé depuis.
        struct Source
        {
            std::filesystem::path path;
            std::string text;
            bool changed = false;
        };
        static std::optional<Source> ReadSource(std::string_view slot, const Project* project);

        // Scène, siège du joueur, systèmes du jeu ; l'erreur en texte.
        std::expected<void, std::string> Write(std::string_view slot, Engine& engine, Entity player) const;
        // Après le chargement de la scène sauvegardée : joueur remis sur son siège, systèmes du jeu repris.
        void Restore(std::string_view slot, Engine& engine, Entity player) const;

        struct Data
        {
            std::string name;
            Engine::SaveFunction save;
            Engine::LoadFunction load;
        };
        std::vector<Data> m_data;
        Requests m_requests;
        std::filesystem::path m_scenePath;
        std::string m_sceneText;
    };
}
