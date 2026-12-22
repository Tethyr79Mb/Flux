#include "Core/InterfaceBindings.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Input/InputActions.hpp"

#include <cmath>
#include <format>

namespace Flux {
    namespace {
        // Liaison d'un texte ou d'un bouton aux touches d'une action d'entrée : « Touche : Avancer ».
        constexpr std::string_view KeyBindingPrefix = "Touche : ";
        // ... et à son bouton de manette : « Manette : Avancer ».
        constexpr std::string_view GamepadBindingPrefix = "Manette : ";
    }

    void InterfaceBindings::SetEngineValue(std::string name, std::string_view category, Value value) {
        value.category = category;
        m_engineValues.insert_or_assign(std::move(name), std::move(value));
    }

    void InterfaceBindings::BindValue(std::string name, Value value) {
        value.category = value.draw ? "Dessins du jeu" : "Jeu";
        m_gameValues.insert_or_assign(std::move(name), std::move(value));
    }

    void InterfaceBindings::UnbindValue(std::string_view name) {
        if (const auto found = m_gameValues.find(name); found != m_gameValues.end()) {
            m_gameValues.erase(found);
        }
    }

    std::vector<Engine::InterfaceValueInfo> InterfaceBindings::GetValues(const InputActions& actions) const {
        std::vector<Engine::InterfaceValueInfo> values;
        for (const auto& [name, value] : m_engineValues) {
            if (!m_gameValues.contains(name)) {
                values.push_back({name, value.category, value.options});
            }
        }
        for (const auto& [name, value] : m_gameValues) {
            values.push_back({name, value.category, value.options});
        }
        for (const InputAction& action : actions.GetActions()) {
            values.push_back({std::string(KeyBindingPrefix) + action.name, "Touches", {}});
            values.push_back({std::string(GamepadBindingPrefix) + action.name, "Manette", {}});
        }
        return values;
    }

    void InterfaceBindings::RegisterFunction(std::string name, Engine::InterfaceFunction function) {
        m_functions.insert_or_assign(std::move(name), std::move(function));
    }

    void InterfaceBindings::UnregisterFunction(std::string_view name) {
        if (const auto found = m_functions.find(name); found != m_functions.end()) {
            m_functions.erase(found);
        }
    }

    void InterfaceBindings::ClearGame() {
        m_functions.clear();
        m_actions.clear();
        m_gameValues.clear();
    }

    const InterfaceBindings::Value* InterfaceBindings::Find(std::string_view name) const {
        if (const auto found = m_gameValues.find(name); found != m_gameValues.end()) {
            return &found->second; // celles du jeu d'abord : elles peuvent remplacer celles du moteur
        }
        const auto found = m_engineValues.find(name);
        return found != m_engineValues.end() ? &found->second : nullptr;
    }

    void InterfaceBindings::Sync(std::vector<Interface::Element>& elements, std::uint32_t changed, const InputActions& actions,
                                 std::string_view rebinding, bool rebindingGamepad) const {
        for (Interface::Element& element : elements) {
            if (element.binding.starts_with(KeyBindingPrefix)) {
                // « Touche : Avancer » : les touches de l'action, sur un texte ou un bouton.
                const std::string_view action = std::string_view(element.binding).substr(KeyBindingPrefix.size());
                element.boundText = rebinding == action && !rebindingGamepad ? std::string("Appuyez sur une touche...")
                                                                             : actions.GetKeysText(action);
            } else if (element.binding.starts_with(GamepadBindingPrefix)) {
                const std::string_view action = std::string_view(element.binding).substr(GamepadBindingPrefix.size());
                element.boundText = rebinding == action && rebindingGamepad ? std::string("Appuyez sur un bouton...")
                                                                            : actions.GetGamepadText(action);
            } else if (!element.binding.empty()) {
                if (const Value* value = Find(element.binding)) {
                    const bool touched = element.id == changed && value->set;
                    switch (element.type) {
                        case Interface::ElementType::Checkbox:
                            if (touched) {
                                value->set(element.checked ? 1.0 : 0.0);
                            } else if (value->get) {
                                element.checked = value->get() >= 0.5;
                            }
                            break;
                        case Interface::ElementType::Slider:
                            if (touched) {
                                value->set(element.value);
                            } else if (value->get) {
                                element.value = static_cast<float>(value->get());
                            }
                            break;
                        case Interface::ElementType::Dropdown:
                            // Les choix de la valeur, s'il y en a (copiés seulement quand ils diffèrent : pas à chaque image).
                            if (!value->options.empty() && element.options != value->options) {
                                element.options = value->options;
                            }
                            if (touched) {
                                value->set(static_cast<double>(Interface::GetDropdownChoice(element)));
                            } else if (value->get) {
                                element.value = static_cast<float>(value->get());
                            }
                            break;
                        case Interface::ElementType::TextField:
                            if (element.id == changed && value->setText) {
                                value->setText(element.text);
                            } else if (value->getText) {
                                // Recopié seulement quand il diffère.
                                if (std::string text = value->getText(); text != element.text) {
                                    element.text = std::move(text);
                                }
                            }
                            break;
                        case Interface::ElementType::ProgressBar:
                            if (value->get) {
                                element.value = static_cast<float>(value->get());
                            }
                            break;
                        case Interface::ElementType::Text:
                        case Interface::ElementType::Button:
                            if (value->getText) {
                                element.boundText = value->getText();
                            } else if (value->get) {
                                // Entier sans décimales (images/s, munitions), sinon deux décimales.
                                const double number = value->get();
                                element.boundText = number == std::round(number) ? std::format("{:.0f}", number)
                                                                                 : std::format("{:.2f}", number);
                            }
                            break;
                        default:
                            break;
                    }
                }
            }
            Sync(element.children, changed, actions, rebinding, rebindingGamepad);
        }
    }

    void InterfaceBindings::Paint(std::string_view name, UI::DrawList& list, const Interface::Rect& rect, float scale) const {
        if (const Value* value = Find(name); value && value->draw) {
            value->draw(list, rect.min, rect.max, scale);
        }
    }

    void InterfaceBindings::RunActions(Engine& engine, const Engine::InterfaceFunction& quit) {
        std::vector<std::pair<Interface::ButtonAction, std::string>> actions = std::exchange(m_actions, {});
        for (auto& [action, target] : actions) {
            if (engine.GetGameState() == GameState::Stopped) {
                return; // « Quitter » a arrêté le jeu (éditeur) : la suite visait le jeu
            }
            switch (action) {
                case Interface::ButtonAction::ChangeScene:
                    if (!target.empty()) {
                        engine.RequestScene(std::move(target));
                    }
                    break;
                case Interface::ButtonAction::Quit:
                    if (quit) {
                        quit(engine);
                    } else {
                        engine.RequestQuit();
                    }
                    break;
                case Interface::ButtonAction::OpenWindow:
                case Interface::ButtonAction::CloseWindow:
                    engine.SetInterfaceWindowOpen(target, action == Interface::ButtonAction::OpenWindow);
                    break;
                case Interface::ButtonAction::ToggleWindow:
                    if (const Interface::Element* window = engine.FindInterfaceElement(target)) {
                        engine.SetInterfaceWindowOpen(target, !window->visible);
                    }
                    break;
                case Interface::ButtonAction::RebindKey:
                    engine.StartKeyRebinding(std::move(target));
                    break;
                case Interface::ButtonAction::ResetKeys:
                    engine.ResetInputActions();
                    break;
                case Interface::ButtonAction::RebindGamepad:
                    engine.StartKeyRebinding(std::move(target), true);
                    break;
                case Interface::ButtonAction::ResetGamepad:
                    engine.ResetGamepad();
                    break;
                case Interface::ButtonAction::CallFunction:
                    if (const auto found = m_functions.find(target); found != m_functions.end()) {
                        // Copie : la fonction peut s'enregistrer à nouveau ou se retirer pendant l'appel.
                        const Engine::InterfaceFunction function = found->second;
                        function(engine);
                    } else {
                        Log::Warning("bouton d'interface : aucune fonction « {} » enregistrée par le jeu", target);
                    }
                    break;
                default:
                    break;
            }
        }
    }
}
