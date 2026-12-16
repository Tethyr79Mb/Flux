// Tests des emplacements de sauvegarde (GameSaves) : un nom choisi par le jeu devient un nom de fichier, jamais un
// chemin.
#include "Check.hpp"

#include "Flux/Core/GameSaves.hpp"

#include <algorithm>

using namespace Flux;

bool RunGameSavesTests() {
    CHECK(GameSaves::IsValidSlot(GameSaves::QuickSlot));
    CHECK(GameSaves::IsValidSlot("partie"));
    CHECK(GameSaves::IsValidSlot("Partie 2_auto-1"));
    CHECK(!GameSaves::IsValidSlot(""));
    CHECK(!GameSaves::IsValidSlot(".."));
    CHECK(!GameSaves::IsValidSlot("../Touches"));
    CHECK(!GameSaves::IsValidSlot("a/b"));
    CHECK(!GameSaves::IsValidSlot("a\\b"));
    CHECK(!GameSaves::IsValidSlot("C:"));
    CHECK(!GameSaves::IsValidSlot(" partie"));
    CHECK(!GameSaves::IsValidSlot("partie "));
    CHECK(!GameSaves::IsValidSlot("é"));
    CHECK(!GameSaves::IsValidSlot(std::string(65, 'a')));
    CHECK(GameSaves::IsValidSlot(std::string(64, 'a')));
    // Un nom refusé n'existe jamais et ne s'efface pas (rien hors du dossier des sauvegardes).
    CHECK(!GameSaves::Exists("../Touches"));
    CHECK(!GameSaves::Delete("../Touches"));
    CHECK(std::ranges::all_of(GameSaves::List(), [](const std::string& slot) { return GameSaves::IsValidSlot(slot); }));
    return true;
}
