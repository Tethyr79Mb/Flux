#pragma once

#include "Flux/Export.hpp"
#include "Flux/Input/Gamepad.hpp"
#include "Flux/Platform/Input.hpp"
#include "Flux/Scene/PlayerCommand.hpp"

#include <array>
#include <expected>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Actions d'entrée : le jeu demande « Sauter » plutôt que la touche Espace, et le joueur choisit ses touches.
// Chaque action a deux touches du clavier ou de la souris (principale et secondaire), un bouton de la manette, et des
// touches par défaut. Les touches choisies par le
// joueur sont gardées par nom d'action, même pour une action pas encore déclarée (module de jeu rechargé).
namespace Flux {
    inline constexpr std::size_t InputActionKeyCount = 3;
    inline constexpr std::size_t GamepadKeySlot = 2; // le bouton de la manette ; 0 et 1 : clavier et souris
    using InputActionKeys = std::array<Key, InputActionKeyCount>;

    struct InputAction
    {
        std::string name;     // « Avancer » : ce que le code demande, et ce que le joueur lit
        std::string category; // « Déplacement », « Vaisseau » : pour ranger l'écran des touches
        InputActionKeys keys{};
        InputActionKeys defaults{};
        InputActionId id = NoInputAction; // son bit dans PlayerCommand
    };

    class FLUX_API InputActions {
        public:
        // simulated : actions de la simulation, qui donnent leur bit aux actions du même nom ; les autres (vue,
        // sauvegarde rapide : le client seul) prennent les bits du haut, pour ne jamais décaler ceux de la simulation.
        // Sans elles (tests), les bits sont donnés dans l'ordre de déclaration.
        explicit InputActions(const CommandActions* simulated = nullptr) : m_simulated(simulated) {}

        // Déclare une action, ou change ses touches par défaut si elle existe (les touches du joueur restent). Rend son
        // identifiant, le même à chaque déclaration du même nom (NoInputAction au-delà de MaxInputActions noms).
        InputActionId Add(std::string name, std::string category, Key primary, Key secondary = Key::Unknown,
                          Key gamepad = Key::Unknown);
        void Remove(std::string_view name);
        const InputAction* Find(std::string_view name) const;
        InputActionId GetId(std::string_view name) const;
        const std::vector<InputAction>& GetActions() const { return m_actions; }

        // Une des touches de l'action est enfoncée, ou vient de l'être (false pour une action inconnue).
        bool IsDown(const Input& input, std::string_view name) const;
        bool WasPressed(const Input& input, std::string_view name) const;
        // +1 si positive est tenue, -1 si negative l'est, 0 pour les deux ou aucune.
        float GetAxis(const Input& input, std::string_view positive, std::string_view negative) const;
        // Bits des actions tenues et enfoncées (PlayerCommand::held, pressed), pour toutes les actions déclarées ;
        // mouse faux : sans les boutons de la souris.
        void ReadKeys(const Input& input, PlayerCommand& command, bool mouse = true) const;

        // Touche choisie par le joueur (slot 0 : principale, 1 : secondaire, GamepadKeySlot : manette ; Key::Unknown
        // l'efface).
        bool SetKey(std::string_view name, std::size_t slot, Key key);
        // Clavier et souris par défaut ; la manette (boutons et réglages) garde ce que le joueur a choisi.
        void ResetToDefaults();
        void ResetGamepadToDefaults();
        // Touches du clavier et de la souris de l'action, lisibles : « Z / Haut » ; « (aucune) » sans touche.
        std::string GetKeysText(std::string_view name) const;
        // Bouton de la manette : « Manette A » ; « (aucun) » sans bouton.
        std::string GetGamepadText(std::string_view name) const;

        // Réglages de la manette, enregistrés avec les touches.
        const GamepadSettings& GetGamepadSettings() const { return m_gamepad; }
        void SetGamepadSettings(const GamepadSettings& settings);

        // Fichier des touches choisies par le joueur (JSON « flux.input »), seulement celles qui diffèrent des défauts, et
        // des réglages de la manette.
        std::string SaveToString() const;
        std::expected<void, std::string> LoadFromString(std::string_view text);

        // Nom des touches (GetKeyName par défaut ; les tests en donnent un sans Windows).
        void SetKeyNamer(std::function<std::string(Key)> namer) { m_namer = std::move(namer); }

        private:
        InputAction* FindMutable(std::string_view name);

        std::vector<InputAction> m_actions; // dans l'ordre de déclaration
        std::map<std::string, InputActionKeys, std::less<>> m_chosen; // touches du joueur, par nom d'action
        // Touches choisies avant la manette (fichier de version 1) : leur bouton de manette reste celui par défaut.
        std::set<std::string, std::less<>> m_gamepadDefault;
        GamepadSettings m_gamepad;
        std::map<std::string, InputActionId, std::less<>> m_ids;      // jamais retirés : un nom garde son bit
        const CommandActions* m_simulated = nullptr;
        std::size_t m_localCount = 0; // bits du haut déjà donnés aux actions du client seul
        std::function<std::string(Key)> m_namer;
    };
}
