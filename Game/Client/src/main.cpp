#include <Flux/Core/Diagnostics.hpp>
#include <Flux/Core/GameStartup.hpp>
#include <Flux/Core/Version.hpp>
#include <Flux/Platform/Console.hpp>

#include <string>

#if FLUX_MONOLITHIC
    #include "Game.hpp"
#endif

// Le moteur fait tout (réglages, projet, module du jeu, boucle) : voir Flux::GameStartup. Le jeu est chargé depuis sa
// DLL (nom donné par CMake) ou, dans le build monolithique, lié dans l'exe.
int main() {
    Flux::Platform::UseUtf8Console();
    Flux::StartDiagnostics({.program = "Ars Solaris", .version = std::string(Flux::GetFullVersion()), .showMessage = true, .directory = {}});
#if FLUX_MONOLITHIC
    return Flux::GameStartup(Flux::GameEntryPoints{&Game::Register, &Game::Unregister}).Run();
#else
    return Flux::GameStartup(FLUX_GAME_MODULE_FILE).Run();
#endif
}
