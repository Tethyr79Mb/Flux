#include "Flux/Input/InputActions.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <utility>

namespace Flux {
    namespace {
        using Json = nlohmann::ordered_json;

        constexpr std::string_view FormatName = "flux.input";
        constexpr int FormatVersion = 2; // 2 : bouton de la manette, réglages « manette »

        bool IsValidKey(Key key) {
            const auto scancode = static_cast<std::size_t>(key);
            return scancode > 0 && scancode < Input::KeyCount;
        }
    }

    InputActionId InputActions::Add(std::string name, std::string category, Key primary, Key secondary, Key gamepad) {
        const InputActionKeys defaults{primary, secondary, gamepad};
        const auto chosen = m_chosen.find(name);
        InputActionKeys keys = chosen != m_chosen.end() ? chosen->second : defaults;
        if (m_gamepadDefault.contains(name)) {
            keys[GamepadKeySlot] = gamepad;
        }
        if (InputAction* action = FindMutable(name)) {
            action->category = std::move(category);
            action->defaults = defaults;
            action->keys = keys;
            return action->id;
        }
        InputActionId id = GetId(name);
        if (id == NoInputAction) {
            if (!m_simulated) {
                id = m_ids.size() < MaxInputActions ? static_cast<InputActionId>(m_ids.size()) : NoInputAction;
            } else if (id = m_simulated->GetId(name); id == NoInputAction
                       && m_simulated->GetCount() + m_localCount < MaxInputActions) {
                id = static_cast<InputActionId>(MaxInputActions - 1 - m_localCount++);
            }
            if (id != NoInputAction) {
                m_ids.emplace(name, id);
            }
        }
        m_actions.push_back({std::move(name), std::move(category), keys, defaults, id});
        return id;
    }

    InputActionId InputActions::GetId(std::string_view name) const {
        const auto found = m_ids.find(name);
        return found != m_ids.end() ? found->second : NoInputAction;
    }

    void InputActions::ReadKeys(const Input& input, PlayerCommand& command, bool mouse) const {
        for (const InputAction& action : m_actions) {
            if (action.id == NoInputAction) {
                continue;
            }
            for (const Key key : action.keys) {
                if (IsValidKey(key) && (mouse || !Input::IsMouseKey(key))) {
                    command.held[action.id] = command.held[action.id] || input.IsKeyDown(key);
                    command.pressed[action.id] = command.pressed[action.id] || input.WasKeyPressed(key);
                }
            }
        }
    }

    void InputActions::Remove(std::string_view name) {
        std::erase_if(m_actions, [name](const InputAction& action) { return action.name == name; });
    }

    const InputAction* InputActions::Find(std::string_view name) const {
        const auto found = std::ranges::find(m_actions, name, &InputAction::name);
        return found == m_actions.end() ? nullptr : &*found;
    }

    InputAction* InputActions::FindMutable(std::string_view name) {
        return const_cast<InputAction*>(std::as_const(*this).Find(name));
    }

    bool InputActions::IsDown(const Input& input, std::string_view name) const {
        const InputAction* action = Find(name);
        return action && std::ranges::any_of(action->keys, [&](Key key) { return IsValidKey(key) && input.IsKeyDown(key); });
    }

    bool InputActions::WasPressed(const Input& input, std::string_view name) const {
        const InputAction* action = Find(name);
        return action && std::ranges::any_of(action->keys, [&](Key key) { return IsValidKey(key) && input.WasKeyPressed(key); });
    }

    float InputActions::GetAxis(const Input& input, std::string_view positive, std::string_view negative) const {
        return (IsDown(input, positive) ? 1.0f : 0.0f) - (IsDown(input, negative) ? 1.0f : 0.0f);
    }

    bool InputActions::SetKey(std::string_view name, std::size_t slot, Key key) {
        InputAction* action = FindMutable(name);
        if (!action || slot >= InputActionKeyCount) {
            return false;
        }
        action->keys[slot] = key;
        if (const auto legacy = m_gamepadDefault.find(name); legacy != m_gamepadDefault.end()) {
            m_gamepadDefault.erase(legacy); // ses touches sont maintenant toutes écrites
        }
        if (action->keys == action->defaults) {
            if (const auto found = m_chosen.find(name); found != m_chosen.end()) {
                m_chosen.erase(found);
            }
        } else {
            m_chosen.insert_or_assign(action->name, action->keys);
        }
        return true;
    }

    void InputActions::ResetToDefaults() {
        for (InputAction& action : m_actions) {
            for (std::size_t slot = 0; slot < GamepadKeySlot; ++slot) {
                SetKey(action.name, slot, action.defaults[slot]);
            }
        }
    }

    void InputActions::ResetGamepadToDefaults() {
        for (InputAction& action : m_actions) {
            SetKey(action.name, GamepadKeySlot, action.defaults[GamepadKeySlot]);
        }
        m_gamepad = {};
    }

    void InputActions::SetGamepadSettings(const GamepadSettings& settings) {
        m_gamepad = settings;
        m_gamepad.leftDeadZone = std::clamp(m_gamepad.leftDeadZone, 0.0f, MaxGamepadDeadZone);
        m_gamepad.rightDeadZone = std::clamp(m_gamepad.rightDeadZone, 0.0f, MaxGamepadDeadZone);
        m_gamepad.rightExponent = std::clamp(m_gamepad.rightExponent, GamepadCurves.front(), GamepadCurves.back());
        m_gamepad.rightSensitivity = std::clamp(m_gamepad.rightSensitivity, MinGamepadSensitivity, MaxGamepadSensitivity);
    }

    std::string InputActions::GetGamepadText(std::string_view name) const {
        const InputAction* action = Find(name);
        if (!action || action->keys[GamepadKeySlot] == Key::Unknown) {
            return "(aucun)";
        }
        const Key key = action->keys[GamepadKeySlot];
        return m_namer ? m_namer(key) : GetKeyName(key);
    }

    std::string InputActions::GetKeysText(std::string_view name) const {
        const InputAction* action = Find(name);
        std::string text;
        if (action) {
            for (std::size_t slot = 0; slot < GamepadKeySlot; ++slot) {
                const Key key = action->keys[slot];
                if (key == Key::Unknown) {
                    continue;
                }
                if (!text.empty()) {
                    text += " / ";
                }
                text += m_namer ? m_namer(key) : GetKeyName(key);
            }
        }
        return text.empty() ? "(aucune)" : text;
    }

    std::string InputActions::SaveToString() const {
        Json actions = Json::object();
        for (const auto& [name, keys] : m_chosen) {
            Json list = Json::array();
            for (const Key key : keys) {
                list.push_back(static_cast<int>(key)); // scancode : la même touche physique dans toutes les dispositions
            }
            actions[name] = std::move(list);
        }
        Json json{{"format", FormatName}, {"version", FormatVersion}, {"actions", actions}};
        if (m_gamepad != GamepadSettings{}) {
            json["manette"] = Json{{"leftDeadZone", m_gamepad.leftDeadZone}, {"rightDeadZone", m_gamepad.rightDeadZone},
                                   {"rightExponent", m_gamepad.rightExponent},
                                   {"rightSensitivity", m_gamepad.rightSensitivity},
                                   {"invertVertical", m_gamepad.invertVertical}};
        }
        return json.dump(2);
    }

    std::expected<void, std::string> InputActions::LoadFromString(std::string_view text) {
        std::map<std::string, InputActionKeys, std::less<>> chosen;
        std::set<std::string, std::less<>> gamepadDefault;
        GamepadSettings gamepad;
        try {
            const Json json = Json::parse(text);
            if (json.value("format", std::string{}) != FormatName) {
                return std::unexpected("ce n'est pas un fichier de touches (format « flux.input » attendu)");
            }
            if (json.value("version", 0) > FormatVersion) {
                return std::unexpected("fichier de touches d'une version plus récente du moteur");
            }
            for (const auto& [name, list] : json.at("actions").items()) {
                if (!list.is_array()) {
                    return std::unexpected("touches de « " + name + " » : liste attendue");
                }
                InputActionKeys keys{};
                for (std::size_t slot = 0; slot < InputActionKeyCount && slot < list.size(); ++slot) {
                    const int scancode = list[slot].get<int>();
                    keys[slot] = scancode > 0 && scancode < static_cast<int>(Input::KeyCount) ? static_cast<Key>(scancode)
                                                                                                : Key::Unknown;
                }
                if (list.size() <= GamepadKeySlot) {
                    gamepadDefault.insert(name); // écrit avant la manette : son bouton reste celui par défaut
                }
                chosen.insert_or_assign(name, keys);
            }
            if (const auto found = json.find("manette"); found != json.end() && found->is_object()) {
                gamepad.leftDeadZone = found->value("leftDeadZone", gamepad.leftDeadZone);
                gamepad.rightDeadZone = found->value("rightDeadZone", gamepad.rightDeadZone);
                gamepad.rightExponent = found->value("rightExponent", gamepad.rightExponent);
                gamepad.rightSensitivity = found->value("rightSensitivity", gamepad.rightSensitivity);
                gamepad.invertVertical = found->value("invertVertical", gamepad.invertVertical);
            }
        } catch (const std::exception& error) {
            return std::unexpected(std::string("fichier de touches illisible : ") + error.what());
        }
        m_chosen = std::move(chosen);
        m_gamepadDefault = std::move(gamepadDefault);
        SetGamepadSettings(gamepad);
        for (InputAction& action : m_actions) {
            const auto found = m_chosen.find(action.name);
            action.keys = found != m_chosen.end() ? found->second : action.defaults;
            if (m_gamepadDefault.contains(action.name)) {
                action.keys[GamepadKeySlot] = action.defaults[GamepadKeySlot];
            }
        }
        return {};
    }
}
