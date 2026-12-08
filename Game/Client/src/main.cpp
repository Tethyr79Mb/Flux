#include <Flux/Core/GameStartup.hpp>

#if FLUX_MONOLITHIC
    #include "Game.hpp"
#endif

// Le moteur fait tout (réglages, projet, module du jeu, boucle) : voir Flux::GameStartup. Le jeu est chargé depuis sa
// DLL (nom donné par CMake) ou, dans le build monolithique, lié dans l'exe.
int main() {
#if FLUX_MONOLITHIC
    return Flux::GameStartup(Flux::GameEntryPoints{&Game::Register, &Game::Unregister}).Run();
#else
    return Flux::GameStartup(FLUX_GAME_MODULE_FILE).Run();
#endif
}
