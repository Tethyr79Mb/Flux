#include "Player/PlayerProfile.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Platform/Filesystem.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

namespace Game {
    namespace {
        std::filesystem::path ProfileFile() {
            return Flux::Platform::GetExecutableDirectory() / "Joueur.json";
        }
    }

    PlayerProfile LoadPlayerProfile() {
        PlayerProfile profile;
        std::ifstream file(ProfileFile());
        if (!file) {
            return profile; // premier lancement
        }
        try {
            const nlohmann::json json = nlohmann::json::parse(file);
            profile.name = json.value("nom", std::string{});
            profile.address = json.value("serveur", std::string{});
            profile.appearance = json.value("apparence", std::string{});
            profile.equipment = json.value("equipement", std::string{});
        } catch (const nlohmann::json::exception& error) {
            Flux::Log::Warning("Joueur.json : {}", error.what());
        }
        return profile;
    }

    void SavePlayerProfile(const PlayerProfile& profile) {
        std::ofstream file(ProfileFile());
        file << nlohmann::json{{"nom", profile.name}, {"serveur", profile.address}, {"apparence", profile.appearance},
                                {"equipement", profile.equipment}}.dump(2) << '\n';
        if (!file) {
            Flux::Log::Warning("Joueur.json : impossible d'écrire {}", Flux::Platform::ToGenericUtf8(ProfileFile()));
        }
    }
}
