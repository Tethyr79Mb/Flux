#include "Hud.hpp"

#include "Combat/GroundCombat.hpp"
#include "Combat/HandWeapons.hpp"

#include <Flux/Audio/AudioSystem.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/PlayerCamera.hpp>
#include <Flux/Scene/Scene.hpp>

#include <numbers>
#include <random>
#include <utility>

// Ce qu'un coup de feu à pied fait à l'écran : son, et recul de la vue de celui qui tire. La simulation compte les
// coups (unheardShots), l'affichage les joue à l'image suivante.
namespace Game {
    namespace {
        using namespace Flux;

        constexpr const char* GunshotSystem = "Coups de feu : son et recul";

        void PlayGunshots(Engine& engine, std::minstd_rand& random) {
            Scene& scene = engine.GetScene();
            AudioSystem& audio = engine.GetAudio();
            const auto draw = [&random](float amplitude) { return std::uniform_real_distribution<float>(-amplitude, amplitude)(random); };
            // Hauteur un peu différente à chaque coup : le même fichier répété à l'identique sonne comme une machine.
            const auto pitch = [&draw] { return 1.0f + draw(0.04f); };
            for (const auto [entity, weapon] : scene.GetRegistry().view<HandWeaponComponent>().each()) {
                if (std::exchange(weapon.unheardShots, 0u) == 0) {
                    continue;
                }
                if (scene.GetParent(entity) != engine.GetPlayer()) {
                    audio.PlayOnce(weapon.sound, scene.GetWorldPosition(entity), 1.0f, pitch());
                    continue;
                }
                // Le sien : à plein volume, où que soit la caméra derrière lui.
                audio.PlayOnce(weapon.sound, 1.0f, pitch());
                const float recoil = weapon.recoil * std::numbers::pi_v<float> / 180.0f;
                engine.GetPlayerCamera().Kick(recoil, draw(0.25f) * recoil);
            }
            for (const auto [entity, raider] : scene.GetRegistry().view<RaiderComponent>().each()) {
                if (std::exchange(raider.unheardShots, 0u) > 0) {
                    audio.PlayOnce(raider.sound, scene.GetWorldPosition(entity), 1.0f, pitch());
                }
            }
        }
    }

    void RegisterGunshots(Engine& engine) {
        engine.AddGameSystem(Engine::GameStage::Frame, GunshotSystem,
                             [random = std::minstd_rand{}](Engine& e, double) mutable { PlayGunshots(e, random); });
    }

    void UnregisterGunshots(Engine& engine) {
        engine.RemoveGameSystem(GunshotSystem);
    }
}
