// Tests de FluxUI sans fenêtre ni GPU : souris et clavier simulés frame par frame.
#include "Check.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Graphics/Font.hpp"
#include "Flux/Math/Quaternion.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Platform/Input.hpp"
#include "Flux/UI/Context.hpp"
#include "Flux/UI/DrawList.hpp"
#include "Flux/UI/Icons.hpp"
#include "Flux/UI/Perspective.hpp"

#include <cmath>
#include <filesystem>
#include <functional>
#include <numbers>
#include <string>

using namespace Flux;
using Math::Vector2f;

namespace {
    // Pilote une frame : événements, puis description de l'interface.
    class Harness {
        public:
        explicit Harness(const UI::Font& font) : m_ui(font), m_output(font) {}

        void Frame(const std::function<void()>& events, const std::function<void(UI::Context&)>& describe) {
            m_input.BeginFrame();
            events();
            m_output.Clear();
            m_ui.BeginFrame(m_input, {1280.0f, 720.0f}, 1.0 / 60.0);
            describe(m_ui);
            m_ui.EndFrame(m_output);
        }

        void Move(Vector2f position, const std::function<void(UI::Context&)>& describe) {
            Frame([&] { m_input.SetMousePosition(position); }, describe);
        }

        void Click(Vector2f position, const std::function<void(UI::Context&)>& describe) {
            Move(position, describe);
            Frame([&] { m_input.SetMouseButton(MouseButton::Left, true); }, describe);
            Frame([&] { m_input.SetMouseButton(MouseButton::Left, false); }, describe);
        }

        void Type(std::string_view text, const std::function<void(UI::Context&)>& describe) {
            Frame([&] {
                for (const char c : text) {
                    m_input.AddCharacter(static_cast<unsigned char>(c)); // ASCII seulement dans ces tests
                }
            }, describe);
        }

        void Key(Flux::Key key, const std::function<void(UI::Context&)>& describe) {
            Frame([&] { m_input.SetKey(static_cast<std::uint16_t>(key), true); }, describe);
            Frame([&] { m_input.SetKey(static_cast<std::uint16_t>(key), false); }, describe);
        }

        Input& GetInput() { return m_input; }
        UI::Context& GetUi() { return m_ui; }
        const UI::DrawList& GetOutput() const { return m_output; }

        private:
        Input m_input;
        UI::Context m_ui;
        UI::DrawList m_output;
    };

    bool RunWidgetTests(const UI::Font& font) {
        Harness harness(font);
        const float row = font.GetLineHeight() * 15.0f + 10.0f; // hauteur d'un champ (style par défaut)
        const float top = row + 10.0f;                          // sous la barre de titre, après la marge
        const auto rowCenter = [&](int index) { return top + static_cast<float>(index) * (row + 5.0f) + row * 0.5f; };

        bool check = true;
        double number = 10.0;
        std::string name = "Soleil";
        int clicks = 0;
        bool disabled = false;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Test", {0.0f, 0.0f}, 400.0f)) {
                ui.BeginDisabled(disabled);
                ui.Checkbox("Case", check);                // ligne 0
                ui.DragDouble("Nombre", number, 1.0, 0.0); // ligne 1
                ui.InputText("Nom", name);                 // ligne 2
                if (ui.Button("Bouton")) {                 // ligne 3
                    ++clicks;
                }
                ui.EndDisabled();
            }
            ui.EndPanel();
        };
        const float fieldX = 10.0f + std::floor(380.0f * 0.38f) + 30.0f;

        // Grisés (BeginDisabled) : ni case cochée, ni glissement, ni saisie, ni clic.
        disabled = true;
        harness.Click({20.0f, rowCenter(0)}, describe);
        harness.Move({fieldX, rowCenter(1)}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, true); }, describe);
        harness.Move({fieldX + 30.0f, rowCenter(1)}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, false); }, describe);
        harness.Click({fieldX, rowCenter(2)}, describe);
        harness.Click({20.0f, rowCenter(3)}, describe);
        CHECK(check && number == 10.0 && clicks == 0 && !harness.GetUi().WantsKeyboard());
        disabled = false;

        harness.Move({600.0f, 600.0f}, describe);
        harness.Move({600.0f, 600.0f}, describe);
        CHECK(!harness.GetUi().WantsMouse());
        harness.Move({20.0f, rowCenter(0)}, describe);
        CHECK(harness.GetUi().WantsMouse());

        harness.Click({20.0f, rowCenter(0)}, describe);
        CHECK(!check);

        // Glisser de 30 pixels : +30 ; un clic sans glisser ouvre la saisie.
        harness.Move({fieldX, rowCenter(1)}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, true); }, describe);
        harness.Move({fieldX + 30.0f, rowCenter(1)}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, false); }, describe);
        CHECK(std::abs(number - 40.0) < 1e-9);
        CHECK(!harness.GetUi().WantsKeyboard());

        harness.Click({fieldX, rowCenter(1)}, describe);
        CHECK(harness.GetUi().WantsKeyboard());
        harness.Type("2,5", describe); // virgule française, remplace tout le texte sélectionné
        harness.Key(Key::Enter, describe);
        CHECK(number == 2.5);
        CHECK(!harness.GetUi().WantsKeyboard());

        // Valeur invalide ou sous le minimum.
        harness.Click({fieldX, rowCenter(1)}, describe);
        harness.Type("--", describe);
        harness.Key(Key::Enter, describe);
        CHECK(number == 2.5);
        harness.Click({fieldX, rowCenter(1)}, describe);
        harness.Type("-3", describe);
        harness.Key(Key::Enter, describe);
        CHECK(number == 0.0);

        // Texte : Échap annule ; retour arrière efface un caractère UTF-8 entier (é = 2 octets).
        harness.Click({fieldX, rowCenter(2)}, describe);
        harness.Type("Lune", describe);
        harness.Key(Key::Escape, describe);
        CHECK(name == "Soleil");
        name = "Planète";
        harness.Click({fieldX, rowCenter(2)}, describe);
        harness.Key(Key::End, describe);
        harness.Key(Key::Backspace, describe);
        harness.Key(Key::Backspace, describe);
        harness.Click({1000.0f, 600.0f}, describe); // clic ailleurs : valide
        CHECK(name == "Planè");
        harness.Click({fieldX, rowCenter(2)}, describe);
        harness.Key(Key::Backspace, describe);
        harness.Type("Terre", describe);
        harness.Key(Key::Enter, describe);
        CHECK(name == "Terre");

        // Bouton : relâcher ailleurs n'est pas un clic.
        harness.Click({20.0f, rowCenter(3)}, describe);
        CHECK(clicks == 1);
        harness.Move({20.0f, rowCenter(3)}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, true); }, describe);
        harness.Move({600.0f, 600.0f}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, false); }, describe);
        CHECK(clicks == 1);

        // Replier le panneau : le contenu n'est plus survolable.
        harness.Click({200.0f, row * 0.5f}, describe);
        harness.Move({20.0f, rowCenter(0)}, describe);
        CHECK(!harness.GetUi().WantsMouse());
        harness.Click({200.0f, row * 0.5f}, describe);
        return true;
    }

    bool RunTreeTests(const UI::Font& font) {
        Harness harness(font);
        const float titleHeight = font.GetLineHeight() * 15.0f + 10.0f;
        const float treeRow = font.GetLineHeight() * 15.0f + 6.0f + 1.0f; // hauteur + espacement des nœuds
        const auto rowCenter = [&](int index) { return titleHeight + 10.0f + static_cast<float>(index) * treeRow + treeRow * 0.5f; };

        int selected = -1;
        bool childVisible = false;
        const auto describe = [&](UI::Context& ui) {
            childVisible = false;
            // Hauteur fixe de 5 lignes pour 40 nœuds : le panneau défile.
            if (ui.BeginPanel("Arbre", {0.0f, 0.0f}, 300.0f, titleHeight + 10.0f + 5.0f * treeRow)) {
                for (int i = 0; i < 40; ++i) {
                    ui.PushId(static_cast<std::uint64_t>(i));
                    const auto node = ui.TreeNode("Nœud", selected == i, i != 0);
                    if (node.clicked) {
                        selected = i;
                    }
                    if (node.open) {
                        childVisible = true;
                        if (ui.TreeNode("Enfant", false, true).clicked) {
                            selected = 100;
                        }
                        ui.TreePop();
                    }
                    ui.PopId();
                }
            }
            ui.EndPanel();
        };

        harness.Move({100.0f, rowCenter(0)}, describe);
        harness.Click({100.0f, rowCenter(0)}, describe);
        CHECK(selected == 0);
        CHECK(!childVisible);
        harness.Click({10.0f + 6.0f, rowCenter(0)}, describe); // flèche : déplie sans sélectionner
        CHECK(childVisible);
        CHECK(selected == 0);
        harness.Click({100.0f, rowCenter(1)}, describe);      // l'enfant, en ligne 1
        CHECK(selected == 100);
        harness.Click({10.0f + 6.0f, rowCenter(0)}, describe); // replier
        CHECK(!childVisible);

        // Double-clic sur le libellé : déplie aussi.
        harness.Click({100.0f, rowCenter(0)}, describe);
        harness.Click({100.0f, rowCenter(0)}, describe);
        CHECK(childVisible);
        harness.Click({10.0f + 6.0f, rowCenter(0)}, describe);

        // Molette : trois lignes par cran ; le nœud 3 passe en première ligne visible.
        harness.Frame([&] { harness.GetInput().AddWheelDelta(-1.0f); }, describe);
        harness.Click({100.0f, rowCenter(0)}, describe);
        CHECK(selected == 3);
        // Sous le bas du panneau : rien n'est cliquable, même si le nœud y serait dessiné sans découpe.
        selected = -1;
        harness.Click({100.0f, rowCenter(6)}, describe);
        CHECK(selected == -1);
        // Défilement borné : on ne descend pas plus bas que le dernier nœud (molette au-dessus du panneau).
        harness.Move({100.0f, rowCenter(2)}, describe);
        harness.Frame([&] { harness.GetInput().AddWheelDelta(-100.0f); }, describe);
        harness.Frame([] {}, describe);
        harness.Click({100.0f, rowCenter(4)}, describe);
        CHECK(selected == 39);
        return true;
    }

    // Bouton et marque au bout d'une ligne d'arbre (l'œil, le prefab) : le bouton prend le clic, pas la ligne.
    bool RunTreeExtrasTests(const UI::Font& font) {
        Harness harness(font);
        const float titleHeight = font.GetLineHeight() * 15.0f + 10.0f;
        const float treeRow = font.GetLineHeight() * 15.0f + 6.0f + 1.0f;
        const float rowY = titleHeight + 10.0f + treeRow * 0.5f;
        int rowClicks = 0;
        int buttonClicks = 0;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Arbre", {0.0f, 0.0f}, 300.0f, 200.0f)) {
                ui.SetNextTreeNodeExtras(UI::Icon::Eye, false, UI::Icon::Prefab);
                const auto node = ui.TreeNode("Vaisseau", false, true);
                rowClicks += node.clicked ? 1 : 0;
                buttonClicks += node.buttonClicked ? 1 : 0;
                // Sans SetNextTreeNodeExtras : la ligne suivante n'a rien au bout.
                buttonClicks += ui.TreeNode("Autre", false, true).buttonClicked ? 100 : 0;
            }
            ui.EndPanel();
        };
        harness.Move({600.0f, 600.0f}, describe);
        harness.Click({287.0f, rowY}, describe);
        CHECK(buttonClicks == 1 && rowClicks == 0);
        harness.Click({100.0f, rowY}, describe);
        CHECK(buttonClicks == 1 && rowClicks == 1);
        harness.Click({287.0f, rowY + treeRow}, describe);
        CHECK(buttonClicks == 1);
        return true;
    }

    // Liste en colonnes (Contenu en mode liste) : clic et double-clic sur une ligne, sous l'en-tête ; molette retirée.
    bool RunListRowTests(const UI::Font& font) {
        Harness harness(font);
        const float row = font.GetLineHeight() * 15.0f + 10.0f;
        const float top = row + 10.0f;
        const auto rowY = [&](int index) { return top + row + 1.0f + static_cast<float>(index) * (row + 3.0f) + (row + 2.0f) * 0.5f; };
        int clicked = -1;
        int doubleClicked = -1;
        float wheel = 0.0f;
        float wheelAgain = 0.0f;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Liste", {0.0f, 0.0f}, 500.0f, 300.0f)) {
                wheel = ui.TakeWheel();
                wheelAgain = ui.TakeWheel(); // déjà retirée
                const UI::Context::ListColumn titles[] = {{"Type", 100.0f}, {"Taille", 80.0f}};
                ui.ListHeader("Nom", titles);
                for (int i = 0; i < 3; ++i) {
                    ui.PushId(static_cast<std::uint64_t>(i));
                    const UI::Context::ListColumn cells[] = {{"Image", 100.0f}, {"12 Ko", 80.0f}};
                    const auto result = ui.ListRow("fichier", UI::Icon::File, cells, i == clicked);
                    if (result.clicked) {
                        clicked = i;
                    }
                    if (result.doubleClicked) {
                        doubleClicked = i;
                    }
                    ui.PopId();
                }
            }
            ui.EndPanel();
        };
        harness.Move({600.0f, 600.0f}, describe);
        harness.Click({100.0f, rowY(1)}, describe);
        CHECK(clicked == 1 && doubleClicked == -1);
        harness.Click({100.0f, rowY(1)}, describe);
        CHECK(doubleClicked == 1);
        harness.Click({450.0f, rowY(2)}, describe); // sur une colonne : la ligne aussi
        CHECK(clicked == 2);
        harness.Frame([&] { harness.GetInput().AddWheelDelta(-1.0f); }, describe);
        CHECK(wheel == -1.0f && wheelAgain == 0.0f);
        return true;
    }

    // Liste déroulante (Choice) et bouton tenu (IsItemActive, début d'un glisser-déposer).
    bool RunChoiceTests(const UI::Font& font) {
        Harness harness(font);
        const float row = font.GetLineHeight() * 15.0f + 10.0f;
        const float top = row + 10.0f;
        const float fieldX = 10.0f + std::floor(380.0f * 0.38f) + 30.0f;
        const float fieldY = top + row * 0.5f;
        const auto optionY = [&](int index) { return top + row + 4.0f + static_cast<float>(index) * row + row * 0.5f; };

        static constexpr std::string_view Options[] = {"Gauche", "Centre", "Droite"}; // static : lu par le lambda sans capture (MSVC)
        int index = 0;
        int changes = 0;
        bool held = false;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Test", {0.0f, 0.0f}, 400.0f)) {
                if (ui.Choice("Ancre", index, Options)) { // ligne 0
                    ++changes;
                }
                ui.Button("Tenir"); // ligne 1
                held = ui.IsItemActive();
            }
            ui.EndPanel();
        };

        harness.Move({600.0f, 600.0f}, describe);
        harness.Move({600.0f, 600.0f}, describe);
        // Clic sur le champ : la liste s'ouvre sous lui, sans rien changer ; clic sur une valeur : choisie.
        harness.Click({fieldX, fieldY}, describe);
        CHECK(index == 0 && changes == 0);
        harness.Click({fieldX, optionY(2)}, describe);
        CHECK(index == 2 && changes == 1);
        // Liste refermée : un clic à la place de ses valeurs n'y touche plus.
        harness.Click({fieldX, optionY(1)}, describe);
        CHECK(index == 2);
        // Rouvrir, puis cliquer ailleurs : refermée sans changement.
        harness.Click({fieldX, fieldY}, describe);
        harness.Click({1000.0f, 600.0f}, describe);
        harness.Click({fieldX, optionY(0)}, describe);
        CHECK(index == 2 && changes == 1);

        // Bouton tenu : actif jusqu'au relâchement, même souris sortie du bouton.
        const float buttonY = top + row + 5.0f + row * 0.5f;
        harness.Move({20.0f, buttonY}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, true); }, describe);
        CHECK(held);
        harness.Move({700.0f, 500.0f}, describe);
        CHECK(held);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, false); }, describe);
        CHECK(!held);
        return true;
    }

    // Menu ouvert par un bouton (OpenPopupMenu) ; croix et trois points d'un titre de section (retirer un composant,
    // son menu).
    bool RunPopupTests(const UI::Font& font) {
        Harness harness(font);
        const float row = font.GetLineHeight() * 15.0f + 10.0f;
        const float top = row + 10.0f;
        int added = 0;
        bool removed = false;
        bool menu = false;
        bool open = true;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Test", {0.0f, 0.0f}, 400.0f)) {
                if (ui.Button("Ajouter", UI::Icon::Plus, true)) { // ligne 0, toute la largeur
                    ui.OpenPopupMenu("ajouter");
                }
                if (ui.BeginPopupMenu("ajouter")) {
                    if (ui.MenuItem("Lumière", {}, true, UI::Icon::Light)) {
                        ++added;
                    }
                    ui.EndMenu();
                }
                open = ui.CollapsingHeader("Composant", true, UI::Icon::Component, &removed, &menu); // ligne 1
            }
            ui.EndPanel();
        };
        harness.Move({600.0f, 600.0f}, describe);
        harness.Move({600.0f, 600.0f}, describe);
        // Le menu s'ouvre sous le bouton (2 px plus bas, 4 px de marge) ; son élément agit et le referme.
        harness.Click({350.0f, top + row * 0.5f}, describe);
        const float itemY = top + row + 2.0f + 4.0f + row * 0.5f;
        harness.Click({100.0f, itemY}, describe);
        CHECK(added == 1);

        // Section : son titre la replie ; la croix au bout la laisse dépliée et demande le retrait.
        const float headerY = top + row + 5.0f + 5.0f + (row + 2.0f) * 0.5f;
        harness.Move({600.0f, 600.0f}, describe);
        harness.Click({100.0f, headerY}, describe);
        CHECK(!open && !removed);
        harness.Click({100.0f, headerY}, describe);
        CHECK(open);
        harness.Click({390.0f - (row + 2.0f) * 0.5f, headerY}, describe);
        CHECK(open && removed && !menu);
        // Les trois points, à gauche de la croix.
        removed = false;
        harness.Click({390.0f - (row + 2.0f) * 1.5f, headerY}, describe);
        CHECK(open && menu && !removed);
        return true;
    }

    // Champ de recherche (filtre à chaque touche, Échap et croix l'effacent), info-bulle après un instant, barre
    // d'état en bas de l'écran, journal.
    bool RunHelperTests(const UI::Font& font) {
        Harness harness(font);
        const float row = font.GetLineHeight() * 15.0f + 10.0f;
        const float fieldY = row + 10.0f + row * 0.5f;
        std::string search;
        int changes = 0;
        int barClicks = 0;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginStatusBar()) {
                if (ui.MenuBarButton("Message")) {
                    ++barClicks;
                }
                ui.EndStatusBar();
            }
            if (ui.BeginPanel("Test", {0.0f, 0.0f}, 400.0f)) {
                if (ui.SearchField("recherche", search)) { // ligne 0, toute la largeur
                    ++changes;
                }
                ui.SetItemTooltip("Rechercher");
            }
            ui.EndPanel();
        };
        harness.Move({600.0f, 600.0f}, describe);
        harness.Click({100.0f, fieldY}, describe);
        harness.Type("ab", describe);
        CHECK(search == "ab" && changes == 1); // sans attendre Entrée
        harness.Type("c", describe);
        CHECK(search == "abc" && changes == 2);
        harness.Key(Key::Escape, describe);
        CHECK(search.empty() && changes == 3);
        // La croix (un carré au bout du champ) efface aussi.
        search = "cube";
        harness.Click({390.0f - row * 0.5f, fieldY}, describe);
        CHECK(search.empty());

        // Info-bulle : rien tout de suite, puis après une demi-seconde immobile sur le champ.
        harness.Move({600.0f, 600.0f}, describe);
        const std::size_t without = harness.GetOutput().GetVertices().size();
        harness.Move({200.0f, fieldY}, describe);
        CHECK(harness.GetOutput().GetVertices().size() == without);
        for (int i = 0; i < 40; ++i) {
            harness.Move({200.0f, fieldY}, describe);
        }
        CHECK(harness.GetOutput().GetVertices().size() > without);

        // Barre d'état : sa hauteur est réservée en bas de l'écran, ses boutons y répondent.
        CHECK(harness.GetUi().GetStatusBarHeight() == row);
        harness.Click({20.0f, 720.0f - row * 0.5f}, describe);
        CHECK(barClicks == 1);

        // Journal : relu à partir du dernier message lu.
        std::vector<LogEntry> entries;
        std::uint64_t last = Log::Read(0, entries);
        Log::Info("test {}", 1);
        Log::Warning("test {}", 2);
        entries.clear();
        last = Log::Read(last, entries);
        CHECK(entries.size() == 2 && entries[0].text == "test 1" && entries[1].level == LogLevel::Warning);
        entries.clear();
        CHECK(Log::Read(last, entries) == last && entries.empty());
        return true;
    }

    // Aperçu de ColorEdit3 : un clic ouvre le sélecteur branché (ici simulé), Annuler ne change rien.
    bool RunColorPickerTests(const UI::Font& font) {
        Harness harness(font);
        const float row = font.GetLineHeight() * 15.0f + 10.0f;
        const float fieldY = row + 10.0f + row * 0.5f;
        const float swatchX = 10.0f + std::floor(380.0f * 0.38f) + 5.0f;

        Math::LinearColor color{0.0f, 0.0f, 1.0f};
        int opened = 0;
        bool accept = true;
        harness.GetUi().SetColorPicker([&](Math::LinearColor& picked) {
            ++opened;
            if (accept) {
                picked = {1.0f, 0.0f, 0.0f, picked.a};
            }
            return accept;
        });
        int changes = 0;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Test", {0.0f, 0.0f}, 400.0f)) {
                if (ui.ColorEdit3("Couleur", color)) {
                    ++changes;
                }
            }
            ui.EndPanel();
        };

        harness.Move({600.0f, 600.0f}, describe);
        harness.Move({600.0f, 600.0f}, describe);
        harness.Click({swatchX, fieldY}, describe);
        CHECK(opened == 1 && changes == 1);
        CHECK(color == (Math::LinearColor{1.0f, 0.0f, 0.0f}));
        accept = false;
        harness.Click({swatchX, fieldY}, describe);
        CHECK(opened == 2 && changes == 1);
        CHECK(color == (Math::LinearColor{1.0f, 0.0f, 0.0f}));
        return true;
    }

    bool RunMenuTests(const UI::Font& font) {
        Harness harness(font);
        const float bar = font.GetLineHeight() * 15.0f + 10.0f; // hauteur de la barre = hauteur d'un champ
        const float fileX = 4.0f + 10.0f;                       // dans le titre « Fichier »
        const auto itemY = [&](int index) { return bar + 4.0f + static_cast<float>(index) * bar + bar * 0.5f; };

        int saves = 0;
        int opens = 0;
        int buttonClicks = 0;
        bool menuOpen = false;
        const auto describe = [&](UI::Context& ui) {
            // Panneau demandé en haut de l'écran : repoussé sous la barre.
            if (ui.BeginPanel("Dessous", {300.0f, 0.0f}, 400.0f)) {
                if (ui.Button("Bouton")) {
                    ++buttonClicks;
                }
            }
            ui.EndPanel();
            menuOpen = false;
            if (ui.BeginMainMenuBar()) {
                if (ui.BeginMenu("Fichier")) {
                    menuOpen = true;
                    if (ui.MenuItem("Ouvrir...", "Ctrl+O")) {
                        ++opens;
                    }
                    if (ui.MenuItem("Enregistrer", "Ctrl+S")) {
                        ++saves;
                    }
                    ui.MenuItem("Grisé", {}, false);
                    ui.EndMenu();
                }
                ui.EndMainMenuBar();
            }
        };

        harness.Move({600.0f, 600.0f}, describe);
        harness.Move({600.0f, 600.0f}, describe);
        CHECK(harness.GetUi().GetMenuBarHeight() == bar);
        CHECK(!menuOpen);

        // Clic sur le titre : le menu s'ouvre ; clic sur un élément : il agit et referme le menu.
        harness.Click({fileX, bar * 0.5f}, describe);
        CHECK(menuOpen);
        harness.Click({40.0f, itemY(1)}, describe);
        CHECK(saves == 1 && opens == 0);
        harness.Move({40.0f, itemY(1)}, describe);
        CHECK(!menuOpen);

        // Élément désactivé : rien, le menu reste ouvert.
        harness.Click({fileX, bar * 0.5f}, describe);
        harness.Click({40.0f, itemY(2)}, describe);
        harness.Move({40.0f, itemY(2)}, describe);
        CHECK(menuOpen && saves == 1);

        // Clic ailleurs : referme le menu, sans atteindre le bouton du panneau en dessous.
        // Le panneau commence sous la barre : titre, marge, puis le bouton.
        const float buttonY = bar + bar + 10.0f + bar * 0.5f;
        harness.Click({320.0f, buttonY}, describe);
        CHECK(!menuOpen);
        CHECK(buttonClicks == 0);
        harness.Click({320.0f, buttonY}, describe);
        CHECK(buttonClicks == 1);

        // Menu contextuel : clic droit sur le bouton, puis clic sur un élément.
        int deletes = 0;
        bool contextOpen = false;
        const auto describeContext = [&](UI::Context& ui) {
            contextOpen = false;
            if (ui.BeginPanel("Dessous", {300.0f, 0.0f}, 400.0f)) {
                ui.Button("Bouton");
                if (ui.BeginContextMenu()) {
                    contextOpen = true;
                    if (ui.MenuItem("Supprimer")) {
                        ++deletes;
                    }
                    ui.EndMenu();
                }
            }
            ui.EndPanel();
        };
        harness.Move({320.0f, buttonY}, describeContext);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Right, true); }, describeContext);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Right, false); }, describeContext);
        CHECK(contextOpen);
        // Le menu apparaît sous la souris : son premier élément est juste en dessous.
        harness.Click({330.0f, buttonY + 4.0f + bar * 0.5f}, describeContext);
        harness.Move({330.0f, buttonY + 4.0f + bar * 0.5f}, describeContext);
        CHECK(deletes == 1 && !contextOpen);

        // Échap referme aussi.
        harness.Click({fileX, bar * 0.5f}, describe);
        CHECK(menuOpen);
        harness.Key(Key::Escape, describe);
        CHECK(!menuOpen);
        return true;
    }

    bool RunDockTests(const UI::Font& font) {
        Harness harness(font);
        UI::Context& ui = harness.GetUi();
        const float bar = font.GetLineHeight() * 15.0f + 10.0f; // hauteur de la barre d'onglets

        // Un panneau à gauche (25 %), deux onglets à droite (30 % du reste), la vue au milieu.
        const UI::DockId root = ui.ClearDockLayout();
        const auto [left, rest] = ui.SplitDock(root, UI::DockSide::Left, 0.25f);
        const UI::DockId right = ui.SplitDock(rest, UI::DockSide::Right, 0.3f).side;
        ui.DockPanel("Gauche", left);
        ui.DockPanel("A", right);
        ui.DockPanel("B", right);

        UI::Rect view;
        bool leftOpen = false;
        bool aOpen = false;
        bool bOpen = false;
        bool floatingSeen = false;
        const auto describe = [&](UI::Context& context) {
            view = context.DockSpace({0.0f, 0.0f}, {1280.0f, 720.0f});
            leftOpen = context.BeginPanel("Gauche", {0.0f, 0.0f});
            if (leftOpen) {
                context.Text("contenu");
            }
            context.EndPanel();
            aOpen = context.BeginPanel("A", {0.0f, 0.0f});
            context.EndPanel();
            bOpen = context.BeginPanel("B", {0.0f, 0.0f});
            context.EndPanel();
            // Panneau flottant demandé à gauche de l'écran : ramené dans la zone centrale.
            floatingSeen = context.BeginPanel("Flottant", {10.0f, 10.0f}, 200.0f);
            context.EndPanel();
        };

        harness.Move({640.0f, 400.0f}, describe);
        harness.Move({640.0f, 400.0f}, describe);
        // 1280 - 4 (séparateur) = 1276 ; 25 % : 319, la vue commence après le séparateur.
        CHECK(view.min.x == 323.0f && view.min.y == 0.0f && view.max.y == 720.0f);
        CHECK(aOpen && !bOpen && floatingSeen);
        CHECK(!ui.WantsMouse()); // milieu de la vue : à la caméra

        // Le panneau flottant est dans la vue, et la souris y est prise par l'UI.
        harness.Move({view.min.x + 20.0f, 20.0f}, describe); // demandé en (10, 10) : x ramené dans la vue
        CHECK(ui.WantsMouse());

        // Zone ancrée, séparateur : l'UI prend la souris.
        harness.Move({100.0f, 400.0f}, describe);
        CHECK(ui.WantsMouse());
        harness.Move({321.0f, 400.0f}, describe);
        CHECK(ui.WantsMouse());

        // Onglets : clic sur le second.
        const float tabY = bar * 0.5f + 2.0f;
        const float rightX = view.max.x + 4.0f;
        const float tabAWidth = ui.MeasureText("A").x + 2.0f * 7.0f + 8.0f; // texte, marges, espace
        const float tabBX = rightX + 2.0f + tabAWidth + 2.0f + 10.0f;
        harness.Click({tabBX, tabY}, describe);
        harness.Move({tabBX, tabY}, describe);
        CHECK(!aOpen && bOpen);

        // Glisser le séparateur de gauche jusqu'à x = 500.
        harness.Move({321.0f, 400.0f}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, true); }, describe);
        harness.Move({500.0f, 400.0f}, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, false); }, describe);
        harness.Move({640.0f, 400.0f}, describe);
        CHECK(std::abs(view.min.x - 502.0f) <= 1.0f);

        // Enregistrement puis rechargement : même disposition, même onglet affiché.
        const std::string saved = ui.SaveDockLayout();
        const UI::Rect before = view;
        ui.ClearDockLayout();
        harness.Move({640.0f, 400.0f}, describe);
        CHECK(view.min.x == 0.0f);
        CHECK(ui.LoadDockLayout(saved));
        harness.Move({640.0f, 400.0f}, describe);
        harness.Move({640.0f, 400.0f}, describe);
        CHECK(view.min.x == before.min.x && view.max.x == before.max.x);
        CHECK(!aOpen && bOpen);

        // Texte invalide : refusé, disposition inchangée.
        CHECK(!ui.LoadDockLayout("pas du json"));
        CHECK(!ui.LoadDockLayout(R"({"format":"flux.dock","version":1,"root":{"panels":[]}})")); // pas de zone centrale
        harness.Move({640.0f, 400.0f}, describe);
        CHECK(view.min.x == before.min.x);

        // Glisser-déposer : bouton enfoncé, déplacement en quelques frames, relâché.
        const auto drag = [&](Vector2f from, Vector2f to) {
            harness.Move(from, describe);
            harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, true); }, describe);
            for (int step = 1; step <= 4; ++step) {
                const float t = static_cast<float>(step) / 4.0f;
                harness.Move(from + (to - from) * t, describe);
            }
            harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, false); }, describe);
            harness.Move(to, describe);
        };
        const auto center = [](const UI::Rect& rect) { return (rect.min + rect.max) * 0.5f; };

        // L'onglet B sort de sa zone et reste flottant (relâché loin des cibles) ; A reprend la zone.
        const float rightMin = view.max.x + 4.0f;
        const Vector2f tabB{rightMin + 2.0f + tabAWidth + 2.0f + 10.0f, tabY};
        drag(tabB, {view.min.x + 40.0f, view.max.y - 40.0f});
        CHECK(aOpen && bOpen);
        CHECK(view.max.x == rightMin - 4.0f); // la zone de droite reste, avec A

        // A, dernier onglet de sa zone, glissé au centre de la zone de gauche : la zone de droite disparaît,
        // et A devient l'onglet affiché à gauche.
        const Vector2f rightTabA{rightMin + 10.0f, tabY};
        const Vector2f leftCenter{(0.0f + (view.min.x - 4.0f)) * 0.5f, 360.0f};
        drag(rightTabA, leftCenter);
        CHECK(view.max.x == 1280.0f);
        CHECK(aOpen && !leftOpen);

        // A, glissé sur la cible gauche de la vue : une nouvelle zone d'un quart de la vue.
        const float viewWidth = view.max.x - view.min.x;
        const Vector2f viewLeftTarget = center(view) - Vector2f{36.0f, 0.0f};
        drag({10.0f + ui.MeasureText("Gauche").x + 24.0f, tabY}, viewLeftTarget); // second onglet de gauche : A
        CHECK(aOpen && leftOpen);
        CHECK(std::abs((view.max.x - view.min.x) - (viewWidth - 4.0f) * 0.75f) <= 2.0f);

        // La disposition modifiée s'enregistre et se recharge.
        const std::string moved = ui.SaveDockLayout();
        CHECK(ui.LoadDockLayout(moved));
        CHECK(moved.find("\"A\"") != std::string::npos);
        return true;
    }

    // Vignettes dans une zone enfant à droite d'une autre (fenêtre Contenu) : double-clic, et un seul menu contextuel par clic droit
    // quand la vignette et le fond de la zone en ont chacun un.
    bool RunTileTests(const UI::Font& font) {
        Harness harness(font);
        int clicks = 0;
        int doubleClicks = 0;
        bool tileMenu = false;
        bool backgroundMenu = false;
        Vector2f tileMin;
        float leftTop = 0.0f;
        const auto describe = [&](UI::Context& ui) {
            tileMenu = backgroundMenu = false;
            if (ui.BeginPanel("Contenu", {0.0f, 0.0f}, 400.0f, 300.0f)) {
                ui.BeginChild("dossiers", 100.0f, 0.0f);
                ui.Button("assets");
                leftTop = ui.GetItemRect().min.y;
                ui.EndChild();
                ui.SameLine();
                ui.BeginChild("fichiers", 0.0f, 0.0f);
                const auto tile = ui.Tile("Robot.glb", UI::Icon::File, "3D", Math::LinearColor{0.2f, 0.3f, 0.5f, 1.0f}, false, 84.0f);
                tileMin = ui.GetItemRect().min;
                clicks += tile.clicked ? 1 : 0;
                doubleClicks += tile.doubleClicked ? 1 : 0;
                if (ui.BeginContextMenu()) {
                    tileMenu = true;
                    ui.EndMenu();
                }
                ui.EndChild();
                if (ui.BeginContextMenu()) {
                    backgroundMenu = true;
                    ui.EndMenu();
                }
            }
            ui.EndPanel();
        };
        harness.Frame([] {}, describe);
        // À droite de l'arbre, pas sous lui : la zone sur la même ligne garde toute la hauteur.
        CHECK(tileMin.y < leftTop + 10.0f);
        const Vector2f onTile = tileMin + Vector2f{40.0f, 20.0f};
        harness.Click(onTile, describe);
        CHECK(clicks == 1 && doubleClicks == 0);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, true); }, describe);
        harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, false); }, describe);
        CHECK(clicks == 2 && doubleClicks == 1);

        const auto rightClick = [&](Vector2f at) {
            harness.Move(at, describe);
            harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Right, true); }, describe);
            harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Right, false); }, describe);
        };
        rightClick(onTile);
        CHECK(tileMenu && !backgroundMenu);
        harness.Key(Key::Escape, describe);
        rightClick(tileMin + Vector2f{200.0f, 150.0f}); // fond de la zone, hors vignette
        CHECK(backgroundMenu && !tileMenu);
        return true;
    }

    // Panneau flottant : bords et coins à glisser (taille), croix, curseur, et place retrouvée après rechargement.
    bool RunWindowTests(const UI::Font& font) {
        Harness harness(font);
        UI::Context& ui = harness.GetUi();
        const float bar = font.GetLineHeight() * 15.0f + 10.0f; // barre de titre
        ui.ClearDockLayout(); // une seule zone, centrale : tout l'écran (pour enregistrer la disposition)

        bool open = true;
        float available = 0.0f;
        float bottom = 0.0f; // bas du panneau ajusté au contenu : sous le bouton, après la marge
        const auto describe = [&](UI::Context& context) {
            context.DockSpace({0.0f, 0.0f}, {1280.0f, 720.0f});
            if (open) {
                if (context.BeginPanel("Fenêtre", {100.0f, 100.0f}, 300.0f, 0.0f, &open)) {
                    context.Button("contenu");
                    bottom = context.GetItemRect().max.y + 10.0f;
                    available = context.GetAvailableWidth();
                }
                context.EndPanel();
            }
        };
        const auto drag = [&](Vector2f from, Vector2f to) {
            harness.Move(from, describe);
            harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, true); }, describe);
            harness.Move((from + to) * 0.5f, describe);
            harness.Move(to, describe);
            harness.Frame([&] { harness.GetInput().SetMouseButton(MouseButton::Left, false); }, describe);
        };
        harness.Move({640.0f, 600.0f}, describe);
        harness.Move({640.0f, 600.0f}, describe);
        CHECK(available == 300.0f - 20.0f);
        CHECK(ui.GetMouseCursor() == MouseCursor::Arrow);

        // Bord droit (x = 400) : double flèche, puis glissé de 100 px.
        harness.Move({401.0f, 100.0f + bar + 5.0f}, describe);
        CHECK(ui.GetMouseCursor() == MouseCursor::ResizeHorizontal && ui.WantsMouse());
        drag({401.0f, 100.0f + bar + 5.0f}, {501.0f, 100.0f + bar + 5.0f});
        harness.Move({640.0f, 600.0f}, describe);
        CHECK(available == 400.0f - 20.0f);

        // Bord gauche ramené de 50 px vers la droite : le bord droit ne bouge pas.
        drag({100.0f, 100.0f + bar + 5.0f}, {150.0f, 100.0f + bar + 5.0f});
        harness.Move({640.0f, 600.0f}, describe);
        CHECK(available == 350.0f - 20.0f);
        harness.Move({495.0f, 100.0f + bar + 5.0f}, describe);
        CHECK(ui.WantsMouse());
        harness.Move({145.0f, 100.0f + bar + 5.0f}, describe);
        CHECK(!ui.WantsMouse());

        // Coin bas-droit : la hauteur, ajustée au contenu jusque-là, devient celle choisie (300 px).
        harness.Move({640.0f, 600.0f}, describe);
        harness.Move({500.0f, 380.0f}, describe);
        CHECK(!ui.WantsMouse()); // sous le panneau ajusté au contenu
        drag({500.0f, bottom}, {500.0f, 400.0f});
        harness.Move({450.0f, 395.0f}, describe);
        CHECK(ui.WantsMouse());
        harness.Move({500.0f, 400.0f}, describe);
        CHECK(ui.GetMouseCursor() == MouseCursor::ResizeNwse);

        // Enregistrée avec la disposition, la fenêtre reprend place et taille dans un autre contexte.
        const std::string saved = ui.SaveDockLayout();
        CHECK(saved.find("Fenêtre") != std::string::npos);
        {
            Harness other(font);
            CHECK(other.GetUi().LoadDockLayout(saved));
            available = 0.0f;
            other.Move({640.0f, 600.0f}, describe);
            other.Move({450.0f, 395.0f}, describe);
            CHECK(available == 350.0f - 20.0f);
            CHECK(other.GetUi().WantsMouse());
        }

        // Croix : clic à droite de la barre de titre.
        harness.Click({490.0f, 100.0f + bar * 0.5f}, describe);
        CHECK(!open);
        return true;
    }

    // Formes arrondies : un quad dont les sommets portent la forme et leur position par rapport à son centre,
    // même rogné par le rectangle de découpe.
    // Un panneau apparu après la disposition enregistrée se range à côté d'un autre, et passe devant sur demande.
    bool RunDockFocusTests(const UI::Font& font) {
        Harness harness(font);
        UI::Context& ui = harness.GetUi();
        const UI::DockId root = ui.ClearDockLayout();
        const UI::DockId left = ui.SplitDock(root, UI::DockSide::Left, 0.25f).side;
        ui.DockPanel("Scènes", left);
        bool withInterface = false;
        bool scenesOpen = false;
        bool interfaceOpen = false;
        const auto describe = [&](UI::Context& context) {
            context.DockSpace({0.0f, 0.0f}, {1280.0f, 720.0f});
            scenesOpen = context.BeginPanel("Scènes", {0.0f, 0.0f});
            context.EndPanel();
            if (withInterface) {
                interfaceOpen = context.BeginPanel("Interface", {600.0f, 100.0f});
                context.EndPanel();
            }
        };
        harness.Move({640.0f, 400.0f}, describe);
        CHECK(scenesOpen);

        // Rangé avec Scènes (une seule fois : ensuite, il est connu), puis affiché dès sa première apparition.
        CHECK(ui.DockPanelNextTo("Interface", "Scènes"));
        CHECK(!ui.DockPanelNextTo("Interface", "Scènes"));
        CHECK(!ui.DockPanelNextTo("Propriétés", "Absent")); // voisin introuvable : il flottera
        ui.FocusPanel("Interface");
        withInterface = true;
        harness.Move({640.0f, 400.0f}, describe);
        harness.Move({640.0f, 400.0f}, describe);
        CHECK(interfaceOpen && !scenesOpen);

        // Il disparaît (retour à la scène) : Scènes revient ; redemandé, il repasse devant.
        withInterface = false;
        harness.Move({640.0f, 400.0f}, describe);
        harness.Move({640.0f, 400.0f}, describe);
        CHECK(scenesOpen);
        withInterface = true;
        ui.FocusPanel("Interface");
        harness.Move({640.0f, 400.0f}, describe);
        harness.Move({640.0f, 400.0f}, describe);
        CHECK(interfaceOpen && !scenesOpen);
        return true;
    }

    bool RunShapeTests(const UI::Font& font) {
        UI::DrawList list(font);
        list.AddRoundedRect({10.0f, 20.0f}, {110.0f, 60.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, 8.0f);
        CHECK(list.GetVertices().size() == 6);
        const UI::Vertex& corner = list.GetVertices()[0];
        CHECK(corner.shape.halfSize.x == 50.0f && corner.shape.halfSize.y == 20.0f && corner.shape.radius == 8.0f);
        CHECK(corner.local.x == -50.5f && corner.local.y == -20.5f); // le quad déborde d'un demi-pixel (anticrénelage)

        list.Clear();
        list.SetClipRect({60.0f, 0.0f}, {200.0f, 200.0f});
        list.AddRoundedRect({10.0f, 20.0f}, {110.0f, 60.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, 30.0f);
        CHECK(list.GetVertices().size() == 6);
        CHECK(list.GetVertices()[0].position.x == 60.0f && list.GetVertices()[0].local.x == 0.0f); // coupé au centre
        CHECK(list.GetVertices()[0].shape.radius == 20.0f); // rayon borné à la demi-hauteur

        // Découpe provisoire : dans celle en cours, puis celle-ci revient.
        list.Clear();
        list.SetClipRect({60.0f, 0.0f}, {200.0f, 200.0f});
        list.PushClipRect({0.0f, 0.0f}, {80.0f, 200.0f});
        list.AddRect({10.0f, 20.0f}, {110.0f, 60.0f}, {1.0f, 1.0f, 1.0f, 1.0f});
        list.PopClipRect();
        list.AddRoundedRect({10.0f, 20.0f}, {110.0f, 60.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, -30.0f);
        CHECK(list.GetVertices().size() == 12);
        const auto widest = [&](std::size_t first) {
            float right = 0.0f;
            for (const UI::Vertex& vertex : list.GetVertices().subspan(first, 6)) {
                right = std::max(right, vertex.position.x);
            }
            return right;
        };
        CHECK(list.GetVertices()[0].position.x == 60.0f && widest(0) == 80.0f && widest(6) > 100.0f);
        CHECK(list.GetVertices()[6].shape.radius == -20.0f); // pan coupé, borné à la demi-hauteur

        list.Clear();
        list.AddRoundedRect({0.0f, 0.0f}, {10.0f, 10.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, 0.0f); // rayon 0 : rectangle ordinaire
        CHECK(list.GetVertices()[0].shape.halfSize.x == 0.0f);
        list.AddShadow({0.0f, 0.0f}, {10.0f, 10.0f}, {0.0f, 0.0f, 0.0f, 0.5f}, 2.0f, 8.0f);
        CHECK(list.GetVertices()[6].position.x == -8.0f && list.GetVertices()[6].feather == 16.0f);

        // Dégradé coupé à mi-hauteur : la couleur du haut de la partie gardée est celle du milieu.
        list.Clear();
        list.SetClipRect({0.0f, 40.0f}, {200.0f, 200.0f});
        list.AddRoundedRect({10.5f, 20.5f}, {109.5f, 59.5f}, {1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, 8.0f);
        CHECK(std::abs(list.GetVertices()[0].color.r - 0.5f) < 1e-4f && list.GetVertices()[2].color.r == 0.0f);
        // Ombre portée : la forme qui la fait est au-dessus d'elle (décalage négatif) ; ombre intérieure : l'inverse.
        list.Clear();
        list.AddDropShadow({0.0f, 0.0f}, {20.0f, 20.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, 2.0f, 4.0f, 3.0f);
        CHECK(list.GetVertices()[0].shadowOffset == -3.0f && list.GetVertices()[0].position.y == -1.0f);
        list.AddInnerShadow({0.0f, 0.0f}, {20.0f, 20.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, 2.0f, 4.0f, 3.0f);
        CHECK(list.GetVertices()[6].shadowOffset == 3.0f && list.GetVertices()[6].position.y == -0.5f);
        // Sans relief (l'éditeur), l'arête éclairée ne coûte rien.
        list.Clear();
        list.AddTopHighlight({0.0f, 0.0f}, {20.0f, 20.0f}, UI::Relief{}.highlight, 4.0f);
        CHECK(list.GetVertices().empty());

        // Arc d'un quart de cercle : de (110, 100) à (100, 110), y vers le bas ; deux triangles par segment.
        list.Clear();
        list.AddArc({100.0f, 100.0f}, 10.0f, 0.0f, std::numbers::pi_v<float> * 0.5f, {1.0f, 1.0f, 1.0f, 1.0f}, 2.0f);
        const std::size_t arcVertices = list.GetVertices().size();
        CHECK(arcVertices >= 12 && arcVertices % 6 == 0);
        CHECK(std::abs(list.GetVertices()[0].position.x - 109.0f) < 1e-4f && std::abs(list.GetVertices()[1].position.x - 111.0f) < 1e-4f);
        CHECK(std::abs(list.GetVertices()[arcVertices - 2].position.y - 111.0f) < 1e-4f);
        list.Clear();
        list.SetClipRect({0.0f, 0.0f}, {100.0f, 200.0f});
        list.AddArc({100.0f, 100.0f}, 10.0f, 0.0f, std::numbers::pi_v<float> * 0.5f, {1.0f, 1.0f, 1.0f, 1.0f}, 2.0f);
        CHECK(list.GetVertices().empty()); // entièrement à droite de la découpe
        return true;
    }

    // Colonne d'onglets à icônes (inspecteur) : à gauche des réglages, un clic change d'onglet, info-bulle du libellé.
    bool RunIconTabTests(const UI::Font& font) {
        Harness harness(font);
        int tab = 0;
        Vector2f firstMin;
        Vector2f secondMin;
        float tabWidth = 0.0f;
        Vector2f contentMin;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Inspecteur", {0.0f, 0.0f}, 300.0f, 300.0f)) {
                tabWidth = ui.GetIconTabWidth();
                ui.BeginChild("onglets", tabWidth, 0.0f);
                if (ui.IconTab("Relief", UI::Icon::Mountain, tab == 0)) {
                    tab = 0;
                }
                firstMin = ui.GetItemRect().min;
                if (ui.IconTab("Océan", UI::Icon::Wave, tab == 1)) {
                    tab = 1;
                }
                secondMin = ui.GetItemRect().min;
                ui.EndChild();
                ui.SameLine();
                ui.BeginChild("réglages", 0.0f, 0.0f, false);
                ui.Button(tab == 0 ? "Rayon" : "Niveau de la mer");
                contentMin = ui.GetItemRect().min;
                ui.EndChild();
            }
            ui.EndPanel();
        };
        harness.Frame([] {}, describe);
        // Les onglets l'un sous l'autre, les réglages à droite de la colonne et en haut.
        CHECK(secondMin.x == firstMin.x && secondMin.y > firstMin.y);
        CHECK(contentMin.x >= firstMin.x + tabWidth - 8.0f && contentMin.y < secondMin.y);
        harness.Click(secondMin + Vector2f{5.0f, 5.0f}, describe);
        CHECK(tab == 1);
        harness.Click(firstMin + Vector2f{5.0f, 5.0f}, describe);
        CHECK(tab == 0);
        return true;
    }

    // Colonne d'onglets plus haute que sa zone, ou presque : les onglets gardent leur taille d'une image à l'autre. Avant,
    // la barre de défilement rétrécissait les carrés, la colonne tenait alors sans elle, la barre disparaissait... et les
    // icônes sautaient à chaque image pour certaines hauteurs de l'inspecteur.
    bool RunIconTabStabilityTests(const UI::Font& font) {
        for (float height = 120.0f; height <= 520.0f; height += 10.0f) {
            Harness harness(font);
            UI::Rect last{};
            const auto describe = [&](UI::Context& ui) {
                if (ui.BeginPanel("Inspecteur", {0.0f, 0.0f}, 300.0f, height)) {
                    ui.BeginChild("onglets", ui.GetIconTabWidth(), 0.0f);
                    for (int i = 0; i < 10; ++i) {
                        ui.PushId(static_cast<std::uint64_t>(i));
                        ui.IconTab("Onglet", UI::Icon::Mountain, i == 0);
                        ui.PopId();
                        if (i == 9) {
                            last = ui.GetItemRect();
                        }
                    }
                    ui.EndChild();
                }
                ui.EndPanel();
            };
            harness.Frame([] {}, describe);
            harness.Frame([] {}, describe);
            const UI::Rect settled = last;
            for (int frame = 0; frame < 3; ++frame) {
                harness.Frame([] {}, describe);
                CHECK(last.min.x == settled.min.x && last.min.y == settled.min.y && last.max.x == settled.max.x
                      && last.max.y == settled.max.y);
            }
        }
        return true;
    }

    // Fenêtre Paramètres : aide renvoyée à la ligne sous un réglage, valeur cliquable à droite de son libellé.
    bool RunSettingsWidgetTests(const UI::Font& font) {
        Harness harness(font);
        int clicks = 0;
        Vector2f checkboxMax;
        UI::Rect key;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Paramètres", {0.0f, 0.0f}, 240.0f, 400.0f)) {
                ui.Heading("Graphiques", UI::Icon::Monitor);
                ui.SectionTitle("Effets");
                bool bloom = true;
                ui.Checkbox("Bloom", bloom);
                checkboxMax = ui.GetItemRect().max;
                ui.HelpText("Fait déborder la lumière des zones très lumineuses : soleil, flammes et émissifs.");
                if (ui.LabelButton("Avancer", "Z", clicks > 0)) {
                    ++clicks;
                }
                key = ui.GetItemRect();
            }
            ui.EndPanel();
        };
        harness.Frame([] {}, describe);
        // L'aide prend plusieurs lignes dans ce panneau étroit (entre la case et la touche), mais pas plus de quatre.
        const float lineHeight = font.GetLineHeight() * std::round(15.0f * 0.87f);
        const float gap = key.min.y - checkboxMax.y;
        CHECK(gap > 1.5f * lineHeight && gap < 4.0f * lineHeight + 12.0f);
        // Clic sur la touche (le rectangle du widget), pas sur le libellé à sa gauche.
        harness.Click({key.max.x - 5.0f, (key.min.y + key.max.y) * 0.5f}, describe);
        CHECK(clicks == 1);
        harness.Click({key.min.x - 20.0f, (key.min.y + key.max.y) * 0.5f}, describe);
        CHECK(clicks == 1);
        return true;
    }

    bool RunRotationTests() {
        // ToYawPitchRoll inverse FromYawPitchRoll, hors verticale.
        const float angles[][3] = {{0.3f, 0.2f, -0.5f}, {-2.5f, 1.2f, 3.0f}, {1.0f, -0.7f, 0.0f}, {0.0f, 0.0f, 0.0f}};
        for (const auto& a : angles) {
            const Math::Quaternionf q = Math::Quaternionf::FromYawPitchRoll(a[0], a[1], a[2]);
            const Math::Vector3f back = Math::ToYawPitchRoll(q);
            const Math::Quaternionf again = Math::Quaternionf::FromYawPitchRoll(back.x, back.y, back.z);
            CHECK(std::abs(back.x - a[0]) < 1e-4f && std::abs(back.y - a[1]) < 1e-4f && std::abs(back.z - a[2]) < 1e-4f);
            CHECK(std::abs(q.x * again.x + q.y * again.y + q.z * again.z + q.w * again.w) > 0.99999f);
        }
        // À la verticale : même rotation, roulis reporté sur le lacet.
        const Math::Quaternionf vertical = Math::Quaternionf::FromYawPitchRoll(0.4f, 1.5707963f, 0.3f);
        const Math::Vector3f back = Math::ToYawPitchRoll(vertical);
        const Math::Quaternionf again = Math::Quaternionf::FromYawPitchRoll(back.x, back.y, back.z);
        CHECK(std::abs(vertical.x * again.x + vertical.y * again.y + vertical.z * again.z + vertical.w * again.w) > 0.9999f);
        return true;
    }

    // Police d'icônes livrée avec le moteur : une icône pour chaque valeur de UI::Icon (MakeIconFont.py suit
    // l'énumération), dessinée dans son carré.
    // Unité d'un champ (SetNextUnit) : en plus de la valeur quand elle tient, pour ce champ seulement.
    bool RunUnitTests(const UI::Font& font) {
        Harness harness(font);
        double a = 12.5;
        double b = 3.0;
        bool withUnit = false;
        const auto describe = [&](UI::Context& ui) {
            if (ui.BeginPanel("Test", {0.0f, 0.0f}, 400.0f)) {
                if (withUnit) {
                    ui.SetNextUnit("km");
                }
                ui.DragDouble("A", a);
                ui.DragDouble("B", b);
            }
            ui.EndPanel();
        };
        harness.Move({600.0f, 600.0f}, describe);
        const std::size_t plain = harness.GetOutput().GetVertices().size();
        withUnit = true;
        harness.Move({600.0f, 600.0f}, describe);
        CHECK(harness.GetOutput().GetVertices().size() == plain + 12); // « k » et « m », une seule fois
        // Valeur trop longue pour la place : l'unité cède.
        a = 1.0e300;
        harness.Move({600.0f, 600.0f}, describe);
        const std::size_t crowded = harness.GetOutput().GetVertices().size();
        withUnit = false;
        harness.Move({600.0f, 600.0f}, describe);
        CHECK(harness.GetOutput().GetVertices().size() == crowded);
        return true;
    }

    // Fenêtre du jeu habillée à part (PushStyle), cartes et lignes d'action (terminal de service).
    bool RunCardTests(const UI::Font& font) {
        Harness harness(font);
        const UI::Style before = harness.GetUi().GetStyle();
        UI::Style glass = UI::Style::ArsSolaris();
        glass.collapsible = false;
        int repairs = 0;
        int follows = 0;
        int abandons = 0;
        bool canvas = false;
        UI::Rect abandon;
        UI::Rect area;
        UI::Rect follow;
        bool disabled = false;
        bool forget = false;
        UI::Rect repair;
        bool described = false;
        const auto describe = [&](UI::Context& ui) {
            ui.PushStyle(glass);
            described = ui.BeginPanel("Terminal", {0.0f, 0.0f}, 400.0f);
            if (described) {
                ui.BeginCard("coque");
                ui.Stat("Coque", "80 / 100");
                ui.ProgressBar(0.8f);
                ui.EndCard();
                ui.BeginDisabled(disabled);
                repairs += ui.ActionRow("Vaisseau", "Abîmé", "Réparer") ? 1 : 0;
                repair = ui.GetItemRect();
                follows += ui.AccentButton("Suivre") ? 1 : 0;
                follow = ui.GetItemRect();
                ui.EndDisabled();
                abandons += ui.TintedButton("Abandonner", {1.0f, 0.0f, 0.0f}) ? 1 : 0;
                abandon = ui.GetItemRect();
                ui.BeginSection("OBJECTIFS");
                ui.TaskRow("Atteindre le point", "12 km", UI::Context::TaskState::Active, {1.0f, 0.5f, 0.0f});
                canvas = ui.Canvas({0.0f, 40.0f}, area) != nullptr && std::abs(area.GetSize().y - 40.0f) < 0.01f;
                ui.EndSection();
            }
            ui.EndPanel();
            if (!forget) {
                ui.PopStyle();
            }
        };
        harness.Move({600.0f, 600.0f}, describe);
        const std::size_t first = harness.GetOutput().GetVertices().size();
        harness.Move({600.0f, 600.0f}, describe);
        CHECK(harness.GetOutput().GetVertices().size() > first); // fonds : hauteur connue à la 2e frame
        CHECK(canvas && area.min.y > abandon.max.y + 40.0f);
        CHECK(harness.GetUi().GetStyle().checkMark == before.checkMark);

        const Vector2f button = (repair.min + repair.max) * 0.5f;
        CHECK(repair.max.x <= 390.0f && repair.min.x > 200.0f); // à droite de la ligne
        harness.Click(button, describe);
        harness.Click((follow.min + follow.max) * 0.5f, describe);
        harness.Click((abandon.min + abandon.max) * 0.5f, describe);
        CHECK(repairs == 1 && follows == 1 && abandons == 1);
        CHECK(harness.GetUi().GetStyle().button == before.button); // la teinte ne reste pas
        disabled = true;
        harness.Click(button, describe);
        harness.Click((follow.min + follow.max) * 0.5f, describe);
        CHECK(repairs == 1 && follows == 1);
        disabled = false;

        // Barre de titre d'une fenêtre qui ne se replie pas : un clic ne la ferme pas.
        harness.Click({100.0f, 8.0f}, describe);
        harness.Move({600.0f, 600.0f}, describe);
        CHECK(described);

        // PopStyle oublié : le thème de l'éditeur revient à la frame suivante.
        forget = true;
        harness.Move({600.0f, 600.0f}, describe);
        harness.Move({600.0f, 600.0f}, [](UI::Context&) {});
        CHECK(harness.GetUi().GetStyle().checkMark == before.checkMark);
        return true;
    }

    // Panneau incliné : la souris retrouve à plat le point dessiné, et le côté qui s'éloigne rapetisse.
    bool RunPerspectiveTests(const UI::Font& font) {
        const auto isAt = [](Vector2f a, Vector2f b) { return std::abs(a.x - b.x) < 0.01f && std::abs(a.y - b.y) < 0.01f; };
        const Vector2f eye{960.0f, 540.0f};
        const UI::Perspective flat({110.0f, 540.0f}, {}, eye, 1500.0f);
        CHECK(isAt(flat.Project({300.0f, 200.0f}).position, {300.0f, 200.0f}) && flat.Project({300.0f, 200.0f}).depth == 1.0f);

        const UI::Perspective tilted({110.0f, 540.0f}, {.yaw = 0.37f, .pitch = 0.03f, .roll = 0.01f}, eye, 1500.0f);
        CHECK(isAt(tilted.Project({110.0f, 540.0f}).position, {110.0f, 540.0f})); // le pivot ne bouge pas
        CHECK(tilted.Project({900.0f, 540.0f}).depth > 1.1f);                     // le bord droit s'éloigne
        CHECK(tilted.Project({500.0f, 200.0f}).depth > tilted.Project({500.0f, 900.0f}).depth); // le haut aussi
        for (const Vector2f point : {Vector2f{110.0f, 140.0f}, Vector2f{900.0f, 970.0f}, Vector2f{500.0f, 500.0f}}) {
            const std::optional<Vector2f> back = tilted.Unproject(tilted.Project(point).position);
            CHECK(back && isAt(*back, point));
        }

        // Seuls les sommets ajoutés depuis le repère penchent.
        UI::DrawList list(font);
        list.AddRect({100.0f, 100.0f}, {200.0f, 200.0f}, {1.0f, 1.0f, 1.0f});
        const std::size_t first = list.GetVertices().size();
        list.AddRect({500.0f, 300.0f}, {900.0f, 400.0f}, {1.0f, 1.0f, 1.0f});
        list.ApplyPerspective(first, tilted);
        CHECK(list.GetVertices()[0].position.x == 100.0f && list.GetVertices()[0].depth == 1.0f);
        CHECK(isAt(list.GetVertices()[first].position, tilted.Project({500.0f, 300.0f}).position));
        CHECK(list.GetVertices()[first + 1].depth > list.GetVertices()[first].depth);
        return true;
    }

    // Caractères hors Latin-1, remplaçants, et calage des textes au pixel.
    bool RunTextTests(const UI::Font& font) {
        for (const char32_t codepoint : UI::Font::ExtraCodepoints) {
            CHECK(font.FindGlyph(codepoint) != nullptr); // Arimo les a tous
        }
        CHECK(font.FindGlyph(U'œ') != font.FindGlyph(U'?') && font.FindGlyph(U'œ')->visible);
        CHECK(font.FindGlyph(U'\u202F') == font.FindGlyph(U' ')); // espace fine insécable
        CHECK(font.FindGlyph(U'\u4E2D') == nullptr);

        constexpr float Size = 15.0f;
        constexpr Math::LinearColor White{1.0f, 1.0f, 1.0f};
        const UI::Glyph& glyph = *font.FindGlyph(U'H');
        // Ligne de base et début de ligne, retrouvés depuis le coin haut gauche du premier quad.
        const auto origin = [&](const UI::DrawList& list, std::size_t vertex) {
            return list.GetVertices()[vertex].position - glyph.planeMin * Size;
        };
        const auto isWhole = [](float value) { return std::abs(value - std::round(value)) < 0.001f; };
        UI::DrawList snapped(font);
        const Vector2f extent = snapped.AddText({10.4f, 20.3f}, "H\nH", Size, White);
        for (const std::size_t vertex : {std::size_t{0}, std::size_t{6}}) {
            const Vector2f pen = origin(snapped, vertex);
            CHECK(isWhole(pen.x) && isWhole(pen.y));
            CHECK(std::abs(pen.x - 10.4f) <= 0.5f);
        }
        UI::DrawList free(font);
        CHECK(free.AddText({10.4f, 20.3f}, "H\nH", Size, White, UI::TextSnap::Free) == extent); // même taille, calé ou non
        CHECK(std::abs(origin(free, 0).x - 10.4f) < 0.001f);
        CHECK(std::abs(origin(free, 0).y - (20.3f + font.GetAscender() * Size)) < 0.001f);
        return true;
    }

    bool RunIconFontTests() {
        const std::filesystem::path fonts = Platform::GetExecutableDirectory() / "assets" / "fonts";
        auto font = UI::Font::Load(fonts / "Arimo.ttf", {.icons = fonts / "Icons.ttf"});
        CHECK(font.has_value());
        CHECK((*font)->FindIcon(static_cast<int>(UI::Icon::None)) == nullptr);
        for (int icon = static_cast<int>(UI::Icon::Folder); icon <= static_cast<int>(UI::Icon::Graph); ++icon) {
            CHECK((*font)->FindIcon(icon) != nullptr);
        }
        CHECK((*font)->FindIcon(static_cast<int>(UI::Icon::Graph) + 1) == nullptr); // icône ajoutée sans la police
        UI::DrawList list(**font);
        UI::DrawIcon(list, UI::Icon::Ship, {10.0f, 20.0f}, 16.0f);
        CHECK(list.GetVertices().size() == 6);
        for (const UI::Vertex& vertex : list.GetVertices()) {
            CHECK(vertex.position.x >= 8.0f && vertex.position.x <= 28.0f); // carré de l'icône et marge du champ de distance
            CHECK(vertex.position.y >= 18.0f && vertex.position.y <= 38.0f);
        }
        return true;
    }
}

bool RunUiTests() {
    auto font = UI::Font::Load(Platform::GetExecutableDirectory() / "assets" / "fonts" / "Arimo.ttf");
    if (!font) {
        std::printf("ÉCHEC : police introuvable (%s)\n", font.error().c_str());
        return false;
    }
    return RunRotationTests() && RunWidgetTests(**font) && RunTreeTests(**font) && RunTreeExtrasTests(**font) && RunListRowTests(**font) && RunMenuTests(**font)
        && RunChoiceTests(**font) && RunPopupTests(**font) && RunColorPickerTests(**font) && RunDockTests(**font) && RunTileTests(**font)
        && RunIconTabTests(**font) && RunIconTabStabilityTests(**font) && RunSettingsWidgetTests(**font) && RunWindowTests(**font) && RunShapeTests(**font) && RunDockFocusTests(**font) && RunHelperTests(**font)
        && RunUnitTests(**font) && RunCardTests(**font) && RunPerspectiveTests(**font) && RunTextTests(**font) && RunIconFontTests();
}
