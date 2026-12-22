// Actions d'entrée (InputActions) : touches par défaut, touches du joueur, axes, sauvegarde ; manette (Gamepad).
#include "Check.hpp"

#include "Flux/Input/Gamepad.hpp"
#include "Flux/Input/InputActions.hpp"
#include "Flux/Platform/Input.hpp"

#include <cmath>
#include <cstdint>
#include <string>

using namespace Flux;

namespace {
    // Noms sans Windows, pour des résultats identiques partout.
    std::string TestKeyName(Key key) {
        switch (key) {
        case Key::W: return "W";
        case Key::S: return "S";
        case Key::Up: return "Haut";
        case Key::Space: return "Espace";
        case Key::GamepadA: return "Manette A";
        case Key::GamepadB: return "Manette B";
        default: return "?";
        }
    }

    void Press(Input& input, Key key) { input.SetKey(static_cast<std::uint16_t>(key), true); }

    // Manette sans manette branchée : lectures données à Gamepad::Apply.
    bool GamepadTests() {
        // Zone morte ronde : un stick presque lâché ne donne rien, le bout de la course donne 1, la direction reste.
        CHECK(Gamepad::ShapeStick({0.1f, 0.05f}, 0.15f, 1.0f) == Math::Vector2f{});
        CHECK(Gamepad::ShapeStick({std::nanf(""), 0.0f}, 0.15f, 1.0f) == Math::Vector2f{});
        const Math::Vector2f full = Gamepad::ShapeStick({0.0f, -1.0f}, 0.15f, 1.5f);
        CHECK(std::abs(full.x) < 1.0e-6f && std::abs(full.y + 1.0f) < 1.0e-6f);
        const Math::Vector2f half = Gamepad::ShapeStick({0.575f, 0.0f}, 0.15f, 1.0f); // à mi-chemin du bord au bout
        CHECK(std::abs(half.x - 0.5f) < 1.0e-5f && half.y == 0.0f);
        CHECK(Gamepad::ShapeStick({0.575f, 0.0f}, 0.15f, 1.5f).x < half.x); // courbe : plus fin au centre
        CHECK(Gamepad::ShapeTrigger(0.05f) == 0.0f && Gamepad::ShapeTrigger(1.0f) == 1.0f);

        // Boutons en touches, réassignables comme elles, à part du clavier ; sticks et gâchettes en axes.
        InputActions actions;
        actions.SetKeyNamer(TestKeyName);
        actions.Add("Monter", "Vaisseau", Key::Space, Key::Unknown, Key::GamepadA);
        CHECK(actions.GetKeysText("Monter") == "Espace" && actions.GetGamepadText("Monter") == "Manette A");
        Gamepad gamepad;
        Input input;
        input.BeginFrame();
        GamepadReading reading;
        reading.buttons = 1u << 0; // A
        reading.leftStick = {0.0f, 1.0f};
        reading.rightTrigger = 0.6f;
        gamepad.Apply(reading, input);
        CHECK(actions.IsDown(input, "Monter") && actions.WasPressed(input, "Monter"));
        CHECK(input.IsKeyDown(Key::GamepadRightTrigger) && !input.IsKeyDown(Key::GamepadLeftTrigger));
        CHECK(input.GetGamepad().leftStick.y == 1.0f && input.GetGamepad().rightTrigger > 0.5f);
        // Réassigner : un bouton de la manette pour sa case, jamais pour celle du clavier.
        CHECK(input.GetFirstPressedKey(true) == Key::GamepadA && input.GetFirstPressedKey() == Key::Unknown);

        // Gâchette : relâchée seulement sous le tiers (pas de rebonds autour de la moitié).
        reading.rightTrigger = 0.45f;
        gamepad.Apply(reading, input);
        CHECK(input.IsKeyDown(Key::GamepadRightTrigger));
        reading.rightTrigger = 0.3f;
        gamepad.Apply(reading, input);
        CHECK(!input.IsKeyDown(Key::GamepadRightTrigger));

        // Réglages : zone morte plus grande, sensibilité (bornée au bout de la course), axe vertical inversé.
        reading.rightStick = {0.0f, 0.2f};
        gamepad.Apply(reading, input);
        CHECK(input.GetGamepad().rightStick.y > 0.0f);
        gamepad.SetSettings({.rightDeadZone = 0.25f, .rightExponent = 1.0f});
        gamepad.Apply(reading, input);
        CHECK(input.GetGamepad().rightStick == Math::Vector2f{});
        reading.rightStick = {0.0f, 0.625f}; // mi-course après la zone morte
        gamepad.SetSettings({.rightDeadZone = 0.25f, .rightExponent = 1.0f, .rightSensitivity = 1.5f, .invertVertical = true});
        gamepad.Apply(reading, input);
        CHECK(std::abs(input.GetGamepad().rightStick.y + 0.75f) < 1.0e-5f);
        reading.rightStick = {0.0f, 1.0f};
        gamepad.Apply(reading, input);
        CHECK(std::abs(input.GetGamepad().rightStick.y + 1.0f) < 1.0e-5f);
        gamepad.SetSettings({});

        // Bouton et réglages du joueur enregistrés avec les touches ; « Touches par défaut » laisse la manette,
        // « Manette par défaut » le clavier.
        CHECK(actions.SetKey("Monter", GamepadKeySlot, Key::GamepadB));
        CHECK(actions.SetKey("Monter", 0, Key::W));
        actions.SetGamepadSettings({.leftDeadZone = 0.9f, .invertVertical = true}); // borné à MaxGamepadDeadZone
        CHECK(actions.GetGamepadSettings().leftDeadZone == MaxGamepadDeadZone);
        InputActions loaded;
        loaded.SetKeyNamer(TestKeyName);
        CHECK(loaded.LoadFromString(actions.SaveToString()).has_value());
        loaded.Add("Monter", "Vaisseau", Key::Space, Key::Unknown, Key::GamepadA);
        CHECK(loaded.GetGamepadText("Monter") == "Manette B" && loaded.GetGamepadSettings().invertVertical);
        loaded.ResetToDefaults();
        CHECK(loaded.GetKeysText("Monter") == "Espace" && loaded.GetGamepadText("Monter") == "Manette B");
        CHECK(loaded.SetKey("Monter", 0, Key::W));
        loaded.ResetGamepadToDefaults();
        CHECK(loaded.GetKeysText("Monter") == "W" && loaded.GetGamepadText("Monter") == "Manette A");
        CHECK(loaded.GetGamepadSettings() == GamepadSettings{});

        // Fichier d'avant la manette (deux touches par action) : le bouton par défaut reste.
        InputActions legacy;
        legacy.SetKeyNamer(TestKeyName);
        CHECK(legacy.LoadFromString(R"({"format":"flux.input","version":1,"actions":{"Monter":[17,0]}})").has_value());
        legacy.Add("Monter", "Vaisseau", Key::Space, Key::Unknown, Key::GamepadA);
        CHECK(legacy.GetKeysText("Monter") == "W" && legacy.GetGamepadText("Monter") == "Manette A");

        // Entrées des pas de simulation : les axes de la dernière image ; perte du focus : tout relâché.
        Input step;
        step.Accumulate(input);
        CHECK(step.GetGamepad().leftStick.y == 1.0f && step.IsKeyDown(Key::GamepadA));
        input.ReleaseAll();
        CHECK(input.GetGamepad().leftStick == Math::Vector2f{} && !input.IsKeyDown(Key::GamepadA));
        return true;
    }
}

bool RunInputTests() {
    InputActions actions;
    actions.SetKeyNamer(TestKeyName);
    actions.Add("Avancer", "Déplacement", Key::W, Key::Up);
    actions.Add("Reculer", "Déplacement", Key::S);
    actions.Add("Sauter", "Déplacement", Key::Space);

    CHECK(actions.GetActions().size() == 3);
    CHECK(actions.GetKeysText("Avancer") == "W / Haut");
    CHECK(actions.GetKeysText("Reculer") == "S");
    CHECK(actions.GetKeysText("Inconnue") == "(aucune)");

    // Touche secondaire et axe.
    Input input;
    input.BeginFrame();
    Press(input, Key::Up);
    CHECK(actions.IsDown(input, "Avancer"));
    CHECK(actions.WasPressed(input, "Avancer"));
    CHECK(!actions.IsDown(input, "Reculer"));
    CHECK(!actions.IsDown(input, "Inconnue"));
    CHECK(actions.GetAxis(input, "Avancer", "Reculer") == 1.0f);
    Press(input, Key::S);
    CHECK(actions.GetAxis(input, "Avancer", "Reculer") == 0.0f);

    // Touche du joueur : remplace la principale, et seule elle est sauvegardée.
    CHECK(actions.SetKey("Sauter", 0, Key::W));
    CHECK(!actions.SetKey("Inconnue", 0, Key::W));
    CHECK(actions.GetKeysText("Sauter") == "W");
    const std::string saved = actions.SaveToString();
    CHECK(saved.find("Sauter") != std::string::npos);
    CHECK(saved.find("Avancer") == std::string::npos);

    // Remettre la touche par défaut efface le choix.
    CHECK(actions.SetKey("Sauter", 0, Key::Space));
    CHECK(actions.SaveToString().find("Sauter") == std::string::npos);

    // Rechargement : le choix est gardé même pour une action déclarée après (module de jeu rechargé).
    InputActions loaded;
    loaded.SetKeyNamer(TestKeyName);
    CHECK(loaded.LoadFromString(saved).has_value());
    loaded.Add("Sauter", "Déplacement", Key::Space);
    CHECK(loaded.GetKeysText("Sauter") == "W");
    loaded.Remove("Sauter");
    CHECK(loaded.Find("Sauter") == nullptr);
    loaded.Add("Sauter", "Déplacement", Key::Space);
    CHECK(loaded.GetKeysText("Sauter") == "W");

    // Touches par défaut.
    loaded.ResetToDefaults();
    CHECK(loaded.GetKeysText("Sauter") == "Espace");
    CHECK(loaded.SaveToString().find("Sauter") == std::string::npos);

    // Fichier abîmé : erreur, sans rien changer.
    CHECK(!loaded.LoadFromString("pas du JSON").has_value());
    CHECK(!loaded.LoadFromString(R"({"format":"autre","version":1})").has_value());
    CHECK(loaded.GetKeysText("Sauter") == "Espace");
    return GamepadTests();
}
