// Interfaces .fluxui : placement par les ancres, retour d'un rectangle à ses réglages (éditeur), fichier, souris en jeu.
#include "Check.hpp"

#include "Ship/CockpitScreens.hpp"

#include "Flux/Graphics/Font.hpp"
#include "Flux/Interface/Interface.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Flux/UI/DrawList.hpp"

#include <algorithm>
#include <cmath>

using namespace Flux;
using Math::Vector2f;

namespace {
    bool Near(Vector2f a, Vector2f b) {
        return std::abs(a.x - b.x) < 0.01f && std::abs(a.y - b.y) < 0.01f;
    }

    bool RunLayoutTests() {
        const Interface::Rect screen{{0.0f, 0.0f}, {1920.0f, 1080.0f}};
        Interface::Element element = Interface::MakeDefault(Interface::ElementType::Button);
        element.size = {200.0f, 50.0f};

        // Au centre : centre sur centre, puis le décalage.
        element.anchor = Interface::Anchor::Center;
        element.position = {10.0f, -20.0f};
        Interface::Rect rect = Interface::Arrange(element, screen, 1.0f);
        CHECK(Near(rect.min, {860.0f + 10.0f, 515.0f - 20.0f}));
        CHECK(Near(rect.max - rect.min, {200.0f, 50.0f}));

        // En bas à droite, échelle 2 (écran 4K) : coin sur coin, tout double.
        element.anchor = Interface::Anchor::BottomRight;
        element.position = {-10.0f, -10.0f};
        rect = Interface::Arrange(element, {{0.0f, 0.0f}, {3840.0f, 2160.0f}}, 2.0f);
        CHECK(Near(rect.max, {3820.0f, 2140.0f}));
        CHECK(Near(rect.max - rect.min, {400.0f, 100.0f}));

        // Étiré : marges gauche-haut (position) et droite-bas (taille).
        element.anchor = Interface::Anchor::Stretch;
        element.position = {20.0f, 30.0f};
        element.size = {40.0f, 50.0f};
        rect = Interface::Arrange(element, screen, 1.0f);
        CHECK(Near(rect.min, {20.0f, 30.0f}) && Near(rect.max, {1880.0f, 1030.0f}));

        // SetRect est l'inverse d'Arrange, quelle que soit l'ancre : l'éditeur déplace sans connaître l'ancre.
        const Interface::Rect wanted{{100.0f, 200.0f}, {400.0f, 260.0f}};
        for (int anchor = 0; anchor < static_cast<int>(Interface::Anchor::Count); ++anchor) {
            element.anchor = static_cast<Interface::Anchor>(anchor);
            Interface::SetRect(element, screen, 1.5f, wanted);
            const Interface::Rect back = Interface::Arrange(element, screen, 1.5f);
            CHECK(Near(back.min, wanted.min) && Near(back.max, wanted.max));
        }

        // Document : enfants placés dans leur parent et découpés par lui ; éléments masqués absents.
        Interface::Document document;
        Interface::Element window = Interface::MakeElement(document, Interface::ElementType::Window);
        window.anchor = Interface::Anchor::TopLeft;
        window.size = {600.0f, 400.0f};
        Interface::Element child = Interface::MakeElement(document, Interface::ElementType::Text);
        child.anchor = Interface::Anchor::TopRight;
        child.position = {100.0f, 0.0f}; // déborde à droite de la fenêtre
        child.size = {200.0f, 40.0f};
        Interface::Element hidden = Interface::MakeElement(document, Interface::ElementType::Image);
        hidden.visible = false;
        window.children = {child, hidden};
        document.roots.push_back(window);
        const std::vector<Interface::Placed> placed = Interface::Arrange(document, screen.min, screen.max);
        CHECK(placed.size() == 2);
        CHECK(placed[1].parentId == window.id && placed[1].depth == 1);
        CHECK(Near(placed[1].rect.min, {500.0f, 0.0f}));
        CHECK(Near(placed[1].clip.max, {600.0f, 400.0f}));
        // Sous la souris : l'enfant devant la fenêtre, mais seulement dans sa partie visible.
        CHECK(Interface::FindAt(placed, {550.0f, 20.0f}) == child.id);
        CHECK(Interface::FindAt(placed, {650.0f, 20.0f}) == 0);
        CHECK(Interface::FindAt(placed, {100.0f, 300.0f}) == window.id);
        return true;
    }

    bool RunDocumentTests() {
        Interface::Document document;
        Interface::Element window = Interface::MakeElement(document, Interface::ElementType::Window);
        window.name = "Réglages";
        window.text = "Réglages du jeu";
        window.titleColor = {0.1f, 0.2f, 0.3f, 0.75f};
        Interface::Element slider = Interface::MakeElement(document, Interface::ElementType::Slider);
        slider.value = 0.25f;
        slider.anchor = Interface::Anchor::Stretch;
        Interface::Element box = Interface::MakeElement(document, Interface::ElementType::Checkbox);
        box.checked = true;
        window.children = {slider, box};
        document.roots.push_back(window);
        document.roots.push_back(Interface::MakeElement(document, Interface::ElementType::Image));

        // Aller-retour par le texte : identique, et réécrit à l'identique.
        const std::string text = Interface::SaveToString(document);
        auto loaded = Interface::LoadFromString(text);
        CHECK(loaded.has_value());
        CHECK(Interface::SaveToString(*loaded) == text);
        CHECK(loaded->nextId == document.nextId);
        const Interface::Element* back = Interface::Find(*loaded, window.id);
        CHECK(back && back->name == "Réglages" && back->text == "Réglages du jeu");
        CHECK(back->titleColor == window.titleColor && back->children.size() == 2);
        CHECK(back->children[0].value == 0.25f && back->children[0].anchor == Interface::Anchor::Stretch);
        CHECK(back->children[1].checked);

        // Fichiers refusés : autre format, type inconnu, identifiants en double.
        CHECK(!Interface::LoadFromString("{\"format\":\"flux.scene\",\"version\":1}"));
        CHECK(!Interface::LoadFromString(
            R"({"format":"flux.ui","version":1,"elements":[{"id":1,"type":"robot"}]})"));
        CHECK(!Interface::LoadFromString(
            R"({"format":"flux.ui","version":1,"elements":[{"id":1,"type":"text"},{"id":1,"type":"text"}]})"));
        // nextId absent ou trop petit : jamais un identifiant déjà pris.
        auto small = Interface::LoadFromString(R"({"format":"flux.ui","version":1,"nextId":1,"elements":[{"id":7,"type":"text"}]})");
        CHECK(small && small->nextId == 8);

        // Retirer, chercher le parent, dupliquer avec de nouveaux identifiants.
        Interface::Document edited = *loaded;
        CHECK(Interface::FindParent(edited, box.id)->id == window.id);
        CHECK(Interface::FindParent(edited, window.id) == nullptr);
        const Interface::Element copy = Interface::CloneWithNewIds(edited, *Interface::Find(edited, window.id));
        CHECK(copy.id != window.id && copy.children[0].id != slider.id && copy.children[1].id >= document.nextId);
        CHECK(Interface::Remove(edited, slider.id).has_value());
        CHECK(Interface::Find(edited, slider.id) == nullptr && Interface::Find(edited, window.id)->children.size() == 1);
        return true;
    }

    bool RunInteractionTests(const UI::Font& font) {
        Interface::Document document;
        Interface::Element window = Interface::MakeElement(document, Interface::ElementType::Window);
        window.anchor = Interface::Anchor::TopLeft;
        window.size = {600.0f, 400.0f};
        window.titleHeight = 40.0f;
        Interface::Element button = Interface::MakeElement(document, Interface::ElementType::Button);
        button.anchor = Interface::Anchor::TopLeft;
        button.position = {20.0f, 60.0f};
        button.size = {200.0f, 50.0f};
        Interface::Element box = Interface::MakeElement(document, Interface::ElementType::Checkbox);
        box.anchor = Interface::Anchor::TopLeft;
        box.position = {20.0f, 140.0f};
        box.size = {200.0f, 40.0f};
        Interface::Element slider = Interface::MakeElement(document, Interface::ElementType::Slider);
        slider.anchor = Interface::Anchor::TopLeft;
        slider.position = {20.0f, 220.0f};
        slider.size = {220.0f, 20.0f}; // poignée de 10 de rayon : le centre glisse de x 30 à 230
        slider.value = 0.0f;
        window.children = {button, box, slider};
        document.roots.push_back(window);
        const Vector2f min{0.0f, 0.0f};
        const Vector2f max{1920.0f, 1080.0f};

        Interface::Interaction interaction;
        const auto frame = [&](Vector2f mouse, bool down, bool pressed, bool released) {
            Interface::Update(document, interaction, min, max, {mouse, down, pressed, released, true});
        };
        const auto click = [&](Vector2f mouse) {
            frame(mouse, true, true, false);
            frame(mouse, false, false, true);
        };

        // Survol : bouton survolé, et l'interface retient la souris (le jeu ignore ses clics) ; à côté, rien.
        frame({100.0f, 80.0f}, false, false, false);
        CHECK(interaction.hovered == button.id && interaction.wantsMouse);
        frame({1000.0f, 800.0f}, false, false, false);
        CHECK(interaction.hovered == 0 && !interaction.wantsMouse);

        // Clic sur le bouton : cliqué au relâchement seulement, et seulement s'il est relâché dessus.
        frame({100.0f, 80.0f}, true, true, false);
        CHECK(interaction.clicked == 0 && interaction.pressed == button.id);
        frame({100.0f, 80.0f}, false, false, true);
        CHECK(interaction.clicked == button.id);
        frame({100.0f, 80.0f}, true, true, false);
        frame({1000.0f, 80.0f}, false, false, true);
        CHECK(interaction.clicked == 0);

        // Case : cochée puis décochée.
        click({40.0f, 160.0f});
        CHECK(Interface::Find(document, box.id)->checked);
        click({40.0f, 160.0f});
        CHECK(!Interface::Find(document, box.id)->checked);

        // Curseur : la valeur suit la souris tant que le bouton est tenu, bornée.
        frame({130.0f, 230.0f}, true, true, false);
        CHECK(std::abs(Interface::Find(document, slider.id)->value - 0.5f) < 0.001f);
        frame({900.0f, 230.0f}, true, false, false);
        CHECK(Interface::Find(document, slider.id)->value == 1.0f);
        frame({900.0f, 230.0f}, false, false, true);

        // Fenêtre déplacée par sa barre de titre (pas par son fond).
        frame({300.0f, 20.0f}, true, true, false);
        frame({350.0f, 70.0f}, true, false, false);
        frame({350.0f, 70.0f}, false, false, true);
        CHECK(Near(Interface::Find(document, window.id)->position, {50.0f, 50.0f}));
        frame({300.0f, 350.0f}, true, true, false);
        frame({400.0f, 450.0f}, true, false, false);
        frame({400.0f, 450.0f}, false, false, true);
        CHECK(Near(Interface::Find(document, window.id)->position, {50.0f, 50.0f}));

        // Souris prise ailleurs (panneau de l'éditeur) : rien n'est survolé.
        Interface::Update(document, interaction, min, max, {{100.0f, 130.0f}, false, false, false, false});
        CHECK(interaction.hovered == 0 && !interaction.wantsMouse);

        // Dessin : quelque chose, et découpé à la vue.
        UI::DrawList list(font);
        Interface::Draw(document, list, min, max, {.interaction = &interaction, .placeholders = true});
        CHECK(!list.GetVertices().empty());
        return true;
    }
    // Fenêtres en jeu : actions des boutons, pile Échap, pause, croix, fenêtre mise devant.
    bool RunWindowTests() {
        Interface::Document document;
        const auto window = [&](std::string name, Vector2f position, bool open) {
            Interface::Element element = Interface::MakeElement(document, Interface::ElementType::Window);
            element.name = std::move(name);
            element.anchor = Interface::Anchor::TopLeft;
            element.position = position;
            element.size = {400.0f, 300.0f};
            element.visible = open;
            return element;
        };
        const auto button = [&](Interface::ButtonAction action, std::string target, Vector2f position) {
            Interface::Element element = Interface::MakeElement(document, Interface::ElementType::Button);
            element.anchor = Interface::Anchor::TopLeft;
            element.position = position;
            element.size = {100.0f, 40.0f};
            element.action = action;
            element.target = std::move(target);
            return element;
        };
        // Menu (ouvert) : un bouton qui ouvre Options, un qui quitte, un qui appelle une fonction.
        Interface::Element menu = window("Menu", {0.0f, 0.0f}, true);
        menu.closeOnEscape = false;
        menu.children = {button(Interface::ButtonAction::OpenWindow, "Options", {10.0f, 50.0f}),
                         button(Interface::ButtonAction::Quit, "", {10.0f, 100.0f}),
                         button(Interface::ButtonAction::CallFunction, "Sauver", {10.0f, 150.0f})};
        // Options (fermée, avec une croix) : un bouton « Retour » qui ferme sa fenêtre.
        Interface::Element options = window("Options", {200.0f, 100.0f}, false);
        options.closeButton = true;
        options.children = {button(Interface::ButtonAction::CloseParent, "", {10.0f, 200.0f})};
        // Pause (fermée) : ouverte par Échap, met le jeu en pause.
        Interface::Element pause = window("Pause", {1000.0f, 500.0f}, false);
        pause.openOnEscape = true;
        pause.pausesGame = true;
        const std::uint32_t menuId = menu.id;
        const std::uint32_t optionsId = options.id;
        const std::uint32_t pauseId = pause.id;
        document.roots = {menu, options, pause};

        Interface::Interaction interaction;
        const Vector2f min{0.0f, 0.0f};
        const Vector2f max{1920.0f, 1080.0f};
        const auto frame = [&](Vector2f mouse, bool down, bool pressed, bool released, bool escape = false) {
            Interface::Update(document, interaction, min, max, {mouse, down, pressed, released, true, escape});
        };
        const auto click = [&](Vector2f mouse) {
            frame(mouse, true, true, false);
            frame(mouse, false, false, true);
        };
        const auto escape = [&] { frame({1900.0f, 1000.0f}, false, false, false, true); };
        const auto isOpen = [&](std::uint32_t id) { return Interface::Find(document, id)->visible; };

        // Ouvrir par son nom : Options s'ouvre et passe devant.
        click({50.0f, 70.0f});
        CHECK(isOpen(optionsId) && document.roots.back().id == optionsId);
        // Un clic dans le Menu (là où Options ne le couvre pas) le remet devant.
        click({50.0f, 270.0f});
        CHECK(document.roots.back().id == menuId);
        // Quitter et fonction : laissés au moteur, une frame seulement.
        click({50.0f, 120.0f});
        CHECK(interaction.action == Interface::ButtonAction::Quit);
        click({50.0f, 170.0f});
        CHECK(interaction.action == Interface::ButtonAction::CallFunction && interaction.target == "Sauver");
        frame({50.0f, 170.0f}, false, false, false);
        CHECK(interaction.action == Interface::ButtonAction::None);

        // « Fermer sa fenêtre » : le bouton Retour ferme Options.
        click({220.0f, 320.0f});
        CHECK(!isOpen(optionsId));
        // La croix (au bout de la barre de titre de 40) ferme ; appuyée puis relâchée ailleurs, non.
        CHECK(Interface::SetWindowOpen(document, "Options", true) && isOpen(optionsId));
        frame({580.0f, 120.0f}, true, true, false);
        frame({500.0f, 200.0f}, false, false, true);
        CHECK(isOpen(optionsId) && Near(Interface::Find(document, optionsId)->position, {200.0f, 100.0f}));
        frame({580.0f, 120.0f}, false, false, false);
        CHECK(interaction.closeHovered == optionsId);
        click({580.0f, 120.0f});
        CHECK(!isOpen(optionsId));

        // Échap : rien d'ouvert qui se ferme ainsi -> ouvre Pause (le jeu se fige) ; encore -> la ferme.
        CHECK(!interaction.pausesGame);
        escape();
        CHECK(isOpen(pauseId) && interaction.escapeUsed && interaction.pausesGame);
        // Options ouverte par-dessus : Échap la ferme d'abord (la plus en avant), puis Pause.
        Interface::SetWindowOpen(document, "Options", true);
        escape();
        CHECK(!isOpen(optionsId) && isOpen(pauseId));
        escape();
        CHECK(!isOpen(pauseId) && !interaction.pausesGame);
        CHECK(isOpen(menuId)); // « Échap la ferme » décoché

        // Pause étirée sans marge, fond opaque : elle cache la scène, mais seulement ouverte et sans transparence.
        CHECK(!interaction.coversView);
        Interface::Element* pauseWindow = Interface::Find(document, pauseId);
        pauseWindow->anchor = Interface::Anchor::Stretch;
        pauseWindow->position = pauseWindow->size = {};
        pauseWindow->background = {0.0f, 0.0f, 0.0f, 1.0f};
        pauseWindow->radius = 0.0f; // une fenêtre neuve a des coins arrondis
        CHECK(!Interface::IsCoveringView(document));
        escape();
        CHECK(isOpen(pauseId) && interaction.coversView);
        Interface::Find(document, pauseId)->background.a = 0.86f;
        CHECK(!Interface::IsCoveringView(document));
        escape();
        CHECK(!isOpen(pauseId) && !interaction.coversView);
        CHECK(!Interface::SetWindowOpen(document, "Inconnue", true));

        // Touche d'ouverture : l'action ouvre la fenêtre (pas par-dessus une pause), puis la ferme.
        Interface::Find(document, optionsId)->openAction = "Inventaire";
        const auto inventory = [](std::string_view action) { return action == "Inventaire"; };
        CHECK(!Interface::ToggleWindowsByAction(document, inventory, false) && !isOpen(optionsId));
        CHECK(!Interface::ToggleWindowsByAction(document, [](std::string_view) { return false; }, true));
        CHECK(Interface::ToggleWindowsByAction(document, inventory, true) && isOpen(optionsId));
        CHECK(document.roots.back().id == optionsId); // devant les autres
        CHECK(Interface::ToggleWindowsByAction(document, inventory, false) && !isOpen(optionsId));

        // « Ouvrir une fenêtre » d'une autre interface : le moteur la cherche (Interaction::action).
        Interface::Find(document, menuId)->children[0].target = "Ailleurs";
        click({50.0f, 70.0f});
        CHECK(interaction.action == Interface::ButtonAction::OpenWindow && interaction.target == "Ailleurs");
        // Le bouton porte le nom de la fenêtre qu'il ouvre (« Options » du menu principal) : il ne se trouve pas lui-même.
        Interface::Find(document, menuId)->children[0].name = "Ailleurs";
        click({50.0f, 70.0f});
        CHECK(interaction.action == Interface::ButtonAction::OpenWindow && interaction.target == "Ailleurs");
        CHECK(!Interface::SetWindowOpen(document, "Ailleurs", true));

        // Éditeur : une fenêtre fermée est placée quand on la montre (elle ou un de ses enfants sélectionné).
        CHECK(std::ranges::none_of(Interface::Arrange(document, min, max),
                                   [&](const Interface::Placed& item) { return item.element->id == optionsId; }));
        const std::uint32_t backId = Interface::Find(document, optionsId)->children[0].id;
        const std::vector<Interface::Placed> revealed = Interface::Arrange(document, min, max, std::nullopt, backId);
        CHECK(revealed.size() == Interface::Arrange(document, min, max).size() + 2);

        // Les nouveaux réglages passent par le fichier.
        auto loaded = Interface::LoadFromString(Interface::SaveToString(document));
        CHECK(loaded.has_value());
        const Interface::Element* back = Interface::Find(*loaded, pauseId);
        CHECK(back && back->openOnEscape && back->pausesGame && !back->visible);
        CHECK(Interface::Find(*loaded, optionsId)->closeButton && Interface::Find(*loaded, optionsId)->openAction == "Inventaire");
        const Interface::Element* call = Interface::FindByName(*loaded, "Menu");
        CHECK(call && call->children[2].action == Interface::ButtonAction::CallFunction && call->children[2].target == "Sauver");
        return true;
    }

    // Onglets : une page affichée sous la barre, changée par un clic sur un onglet ou par un bouton.
    bool RunTabsTests() {
        Interface::Document document;
        Interface::Element tabs = Interface::MakeElement(document, Interface::ElementType::Tabs);
        tabs.anchor = Interface::Anchor::TopLeft;
        tabs.size = {600.0f, 400.0f};
        tabs.titleHeight = 40.0f;
        const auto page = [&](std::string name, bool shown) {
            Interface::Element element = Interface::MakeElement(document, Interface::ElementType::Frame);
            element.name = std::move(name);
            element.anchor = Interface::Anchor::Stretch;
            element.position = {};
            element.size = {};
            element.visible = shown;
            return element;
        };
        Interface::Element general = page("Général", true);
        Interface::Element sound = page("Son", false);
        Interface::Element next = Interface::MakeElement(document, Interface::ElementType::Button);
        next.anchor = Interface::Anchor::TopLeft;
        next.position = {20.0f, 20.0f};
        next.size = {200.0f, 50.0f};
        next.action = Interface::ButtonAction::ShowTab;
        next.target = "Son";
        general.children.push_back(next);
        const std::uint32_t generalId = general.id;
        const std::uint32_t soundId = sound.id;
        tabs.children = {general, sound};
        document.roots.push_back(tabs);
        const Vector2f min{0.0f, 0.0f};
        const Vector2f max{1920.0f, 1080.0f};
        const auto shown = [&] { return Interface::GetShownTab(*Interface::Find(document, tabs.id)); };
        const auto placedIds = [&](std::uint32_t reveal = 0) {
            std::vector<std::uint32_t> ids;
            for (const Interface::Placed& item : Interface::Arrange(document, min, max, std::nullopt, reveal)) {
                ids.push_back(item.element->id);
            }
            return ids;
        };

        // Seule la page affichée est placée, sous la barre (y 40 à 400), avec ses enfants.
        const std::vector<Interface::Placed> placed = Interface::Arrange(document, min, max);
        CHECK(placed.size() == 3 && placed[1].element->id == generalId && placed[2].element->id == next.id);
        CHECK(Near(placed[1].rect.min, {0.0f, 40.0f}) && Near(placed[1].rect.max, {600.0f, 400.0f}));
        // Onglets de largeurs égales (4 entre les deux) ; sous la barre, aucun onglet.
        CHECK(Interface::FindTabAt(*placed[0].element, placed[0].rect, 1.0f, {100.0f, 20.0f}) == 0);
        CHECK(Interface::FindTabAt(*placed[0].element, placed[0].rect, 1.0f, {500.0f, 20.0f}) == 1);
        CHECK(Interface::FindTabAt(*placed[0].element, placed[0].rect, 1.0f, {300.0f, 20.0f}) == -1);
        CHECK(Interface::FindTabAt(*placed[0].element, placed[0].rect, 1.0f, {500.0f, 60.0f}) == -1);
        // L'éditeur montre la page cachée qu'on a sélectionnée, sans changer le document.
        const std::vector<std::uint32_t> revealed = placedIds(soundId);
        CHECK(std::ranges::find(revealed, soundId) != revealed.end() && std::ranges::find(revealed, generalId) == revealed.end());
        CHECK(shown() == 0);

        Interface::Interaction interaction;
        const auto click = [&](Vector2f mouse) {
            Interface::Update(document, interaction, min, max, {mouse, true, true, false, true});
            Interface::Update(document, interaction, min, max, {mouse, false, false, true, true});
        };
        // Survol puis clic sur le deuxième onglet ; relâché ailleurs : rien ne change.
        Interface::Update(document, interaction, min, max, {{500.0f, 20.0f}, false, false, false, true});
        CHECK(interaction.hovered == tabs.id && interaction.hoveredTab == 1 && interaction.wantsMouse);
        Interface::Update(document, interaction, min, max, {{500.0f, 20.0f}, true, true, false, true});
        Interface::Update(document, interaction, min, max, {{100.0f, 20.0f}, false, false, true, true});
        CHECK(shown() == 0);
        click({500.0f, 20.0f});
        CHECK(shown() == 1 && !Interface::Find(document, generalId)->visible);
        click({100.0f, 20.0f});
        CHECK(shown() == 0);
        // Le bouton « Afficher un onglet » de la première page montre la seconde.
        click({100.0f, 80.0f});
        CHECK(interaction.clicked == next.id && shown() == 1);
        CHECK(Interface::ShowTab(document, "Général") && shown() == 0);
        CHECK(!Interface::ShowTab(document, "Inconnue") && !Interface::ShowTab(document, Interface::Find(document, tabs.id)->name));

        // Fichier : type, action et page affichée gardés.
        Interface::ShowTab(document, "Son");
        auto loaded = Interface::LoadFromString(Interface::SaveToString(document));
        CHECK(loaded.has_value());
        const Interface::Element* copy = Interface::Find(*loaded, tabs.id);
        CHECK(copy && copy->type == Interface::ElementType::Tabs && copy->titleHeight == 40.0f && Interface::GetShownTab(*copy) == 1);
        CHECK(Interface::Find(*loaded, next.id)->action == Interface::ButtonAction::ShowTab);
        return true;
    }

    // Liaisons : ce que l'interface fournit au moteur (élément touché, texte avec la valeur, barre de progression).
    bool RunBindingTests() {
        Interface::Document document;
        Interface::Element box = Interface::MakeElement(document, Interface::ElementType::Checkbox);
        box.anchor = Interface::Anchor::TopLeft;
        box.size = {200.0f, 40.0f};
        box.binding = "V-Sync";
        Interface::Element slider = Interface::MakeElement(document, Interface::ElementType::Slider);
        slider.anchor = Interface::Anchor::TopLeft;
        slider.position = {0.0f, 100.0f};
        slider.size = {220.0f, 20.0f}; // le centre de la poignée glisse de x 10 à 210
        slider.value = 0.0f;
        Interface::Element bar = Interface::MakeElement(document, Interface::ElementType::ProgressBar);
        bar.binding = "Vie";
        bar.value = 0.25f;
        Interface::Element text = Interface::MakeElement(document, Interface::ElementType::Text);
        text.text = "Images/s : {}";
        const std::uint32_t boxId = box.id;
        const std::uint32_t sliderId = slider.id;
        document.roots = {box, slider, bar, text};
        const Vector2f min{0.0f, 0.0f};
        const Vector2f max{1920.0f, 1080.0f};
        Interface::Interaction interaction;
        const auto frame = [&](Vector2f mouse, bool down, bool pressed, bool released) {
            Interface::Update(document, interaction, min, max, {mouse, down, pressed, released, true});
        };

        // La case cochée par le joueur est signalée une fois ; le survol seul ne signale rien.
        frame({20.0f, 20.0f}, false, false, false);
        CHECK(interaction.changed == 0);
        frame({20.0f, 20.0f}, true, true, false);
        frame({20.0f, 20.0f}, false, false, true);
        CHECK(interaction.changed == boxId && Interface::Find(document, boxId)->checked);
        frame({20.0f, 20.0f}, false, false, false);
        CHECK(interaction.changed == 0);
        // Curseur : signalé quand sa valeur bouge, pas quand la souris reste immobile.
        frame({110.0f, 110.0f}, true, true, false);
        CHECK(interaction.changed == sliderId);
        frame({110.0f, 110.0f}, true, false, false);
        CHECK(interaction.changed == 0);
        frame({110.0f, 110.0f}, false, false, true);

        // Texte : la valeur liée à la place de « {} », ou à la place du texte entier.
        Interface::Element shown = text;
        CHECK(Interface::GetShownText(shown) == "Images/s : {}");
        shown.boundText = "60";
        CHECK(Interface::GetShownText(shown) == "Images/s : 60");
        shown.text = "Texte";
        CHECK(Interface::GetShownText(shown) == "60");

        // Fichier : liaisons et barre de progression gardées ; la valeur liée d'un texte ne l'est pas.
        Interface::Find(document, text.id)->boundText = "60";
        auto loaded = Interface::LoadFromString(Interface::SaveToString(document));
        CHECK(loaded.has_value());
        CHECK(Interface::Find(*loaded, boxId)->binding == "V-Sync");
        const Interface::Element* loadedBar = Interface::Find(*loaded, bar.id);
        CHECK(loadedBar && loadedBar->type == Interface::ElementType::ProgressBar && loadedBar->binding == "Vie"
              && loadedBar->value == 0.25f);
        CHECK(!Interface::Find(*loaded, text.id)->boundText);
        return true;
    }

    // Cadre lié : le dessin du jeu y est peint, dans son rectangle, sans en sortir ; un autre élément n'appelle rien.
    bool RunDrawingTests(const UI::Font& font) {
        Interface::Document document;
        Interface::Element frame = Interface::MakeElement(document, Interface::ElementType::Frame);
        frame.anchor = Interface::Anchor::TopLeft;
        frame.position = {100.0f, 50.0f};
        frame.size = {400.0f, 200.0f};
        frame.background = {};
        frame.binding = "Horizon";
        Interface::Element bar = Interface::MakeElement(document, Interface::ElementType::ProgressBar);
        bar.binding = "Vie";
        document.roots = {frame, bar};
        document = *Interface::LoadFromString(Interface::SaveToString(document)); // la liaison du cadre est gardée

        int calls = 0;
        bool placed = false;
        UI::DrawList list(font);
        const auto paint = [&](std::string_view name, UI::DrawList& target, const Interface::Rect& rect, float scale) {
            ++calls;
            placed = name == "Horizon" && scale == 1.0f && rect.min.x == 100.0f && rect.min.y == 50.0f && rect.max.x == 500.0f && rect.max.y == 250.0f;
            target.AddTriangle({0.0f, 0.0f}, {50.0f, 0.0f}, {0.0f, 40.0f}, {1.0f, 0.0f, 0.0f, 1.0f}); // hors du cadre : écarté
        };
        Interface::Draw(document, list, {0.0f, 0.0f}, {1920.0f, 1080.0f}, {.drawings = paint});
        CHECK(calls == 1 && placed);
        for (const UI::Vertex& vertex : list.GetVertices()) {
            CHECK(vertex.position.x > 50.0f);
        }
        return true;
    }

    // Horizon artificiel des écrans du cockpit : ciel et sol remplissent le cadre à toute assiette, sans en sortir.
    bool RunHorizonTests(const UI::Font& font) {
        const Vector2f min{100.0f, 50.0f};
        const Vector2f max{500.0f, 350.0f};
        for (int pitch = -90; pitch <= 90; pitch += 15) {
            for (int roll = -180; roll <= 180; roll += 20) {
                constexpr float Radians = 3.14159265f / 180.0f;
                UI::DrawList list(font);
                list.SetClipRect(min, max);
                Game::DrawHorizon(list, min, max, 0.4f, static_cast<float>(pitch) * Radians, static_cast<float>(roll) * Radians);
                float filled = 0.0f; // aire du ciel et du sol, peints en premier
                const auto vertices = list.GetVertices();
                for (std::size_t i = 0; i + 2 < vertices.size(); i += 3) {
                    for (std::size_t k = 0; k < 3; ++k) {
                        const Vector2f p = vertices[i + k].position;
                        CHECK(p.x >= min.x - 0.01f && p.x <= max.x + 0.01f && p.y >= min.y - 0.01f && p.y <= max.y + 0.01f);
                    }
                    const Vector2f a = vertices[i + 1].position - vertices[i].position;
                    const Vector2f b = vertices[i + 2].position - vertices[i].position;
                    if (vertices[i].color.r < 0.2f) {
                        filled += std::abs(a.x * b.y - a.y * b.x) * 0.5f;
                    }
                }
                CHECK(std::abs(filled - 400.0f * 300.0f) < 50.0f);
            }
        }
        return true;
    }

    // Zone de défilement : contenu remonté et découpé, ascenseur seulement s'il faut, molette, piste et poignée.
    bool RunScrollTests() {
        Interface::Document document;
        Interface::Element area = Interface::MakeElement(document, Interface::ElementType::ScrollArea);
        area.anchor = Interface::Anchor::TopLeft;
        area.size = {400.0f, 300.0f};
        area.scrollbarWidth = 12.0f;
        for (int index = 0; index < 10; ++index) {
            Interface::Element line = Interface::MakeElement(document, Interface::ElementType::Button);
            line.anchor = Interface::Anchor::TopLeft;
            line.position = {0.0f, 60.0f * static_cast<float>(index)};
            line.size = {200.0f, 50.0f}; // le dernier finit à 590 : 290 cachés sous la zone
            area.children.push_back(line);
        }
        const std::uint32_t areaId = area.id;
        const std::uint32_t firstId = area.children.front().id;
        document.roots = {area};
        const Vector2f min{0.0f, 0.0f};
        const Vector2f max{1920.0f, 1080.0f};
        const auto placedOf = [&](std::uint32_t id) {
            const std::vector<Interface::Placed> placed = Interface::Arrange(document, min, max);
            const auto found = std::ranges::find_if(placed, [id](const Interface::Placed& item) { return item.element->id == id; });
            return found == placed.end() ? Interface::Placed{} : *found;
        };

        Interface::Placed placed = placedOf(areaId);
        CHECK(std::abs(placed.scrollRange - 290.0f) < 0.01f);
        const auto track = Interface::GetScrollbarTrack(placed, 1.0f);
        CHECK(track && Near(track->min, {388.0f, 0.0f}) && Near(track->max, {400.0f, 300.0f}));
        // Les enfants s'arrêtent avant l'ascenseur et ne se voient que dans la zone.
        Interface::Placed first = placedOf(firstId);
        CHECK(Near(first.clip.max, {388.0f, 300.0f}));

        // Molette vers le bas : un cran remonte le contenu de 60 ; trop de crans s'arrêtent au bout.
        Interface::Interaction interaction;
        const auto frame = [&](Vector2f mouse, bool down, bool pressed, bool released, float wheel) {
            Interface::Update(document, interaction, min, max,
                              {.position = mouse, .down = down, .pressed = pressed, .released = released, .wheel = wheel});
        };
        frame({100.0f, 100.0f}, false, false, false, -1.0f);
        CHECK(Interface::Find(document, areaId)->scroll == 60.0f && interaction.wantsMouse);
        first = placedOf(firstId);
        CHECK(Near(first.rect.min, {0.0f, -60.0f}));
        frame({100.0f, 100.0f}, false, false, false, -10.0f);
        CHECK(Interface::Find(document, areaId)->scroll == 290.0f);
        // Hors de la zone, la molette ne fait rien (elle reste au jeu).
        frame({900.0f, 900.0f}, false, false, false, 3.0f);
        CHECK(Interface::Find(document, areaId)->scroll == 290.0f && !interaction.wantsMouse);

        // Clic sur la piste au-dessus de la poignée : une page vers le haut (0,9 x 300).
        placed = placedOf(areaId);
        auto thumb = Interface::GetScrollbarThumb(placed, 1.0f);
        CHECK(thumb && std::abs(thumb->max.y - 300.0f) < 0.01f); // tout en bas
        frame({394.0f, 5.0f}, true, true, false, 0.0f);
        frame({394.0f, 5.0f}, false, false, true, 0.0f);
        CHECK(std::abs(Interface::Find(document, areaId)->scroll - 20.0f) < 0.01f);

        // Poignée tenue et glissée de toute la course libre : jusqu'au bout.
        placed = placedOf(areaId);
        thumb = Interface::GetScrollbarThumb(placed, 1.0f);
        CHECK(thumb.has_value());
        const float free = 300.0f - (thumb->max.y - thumb->min.y);
        const Vector2f grab{394.0f, 0.5f * (thumb->min.y + thumb->max.y)};
        frame(grab, true, true, false, 0.0f);
        CHECK(interaction.pressed == areaId && interaction.thumbPressed);
        frame(grab + Vector2f{0.0f, free}, true, false, false, 0.0f);
        CHECK(std::abs(Interface::Find(document, areaId)->scroll - 290.0f) < 0.1f);
        frame(grab + Vector2f{0.0f, free}, false, false, true, 0.0f);
        CHECK(interaction.pressed == 0 && !interaction.thumbPressed);

        // Tout tient : pas d'ascenseur, la molette ne bouge rien.
        Interface::Find(document, areaId)->children.resize(2);
        Interface::Find(document, areaId)->scroll = 0.0f;
        placed = placedOf(areaId);
        CHECK(placed.scrollRange <= 0.0f && !Interface::GetScrollbarTrack(placed, 1.0f));
        CHECK(Interface::ScrollAt(document, Interface::Arrange(document, min, max), {100.0f, 100.0f}, -1.0f, 1.0f) == 0);

        // Fichier : largeur de l'ascenseur gardée, défilement non.
        Interface::Find(document, areaId)->scroll = 40.0f;
        Interface::Find(document, areaId)->scrollbarWidth = 16.0f;
        auto loaded = Interface::LoadFromString(Interface::SaveToString(document));
        CHECK(loaded.has_value());
        const Interface::Element* loadedArea = Interface::Find(*loaded, areaId);
        CHECK(loadedArea && loadedArea->type == Interface::ElementType::ScrollArea && loadedArea->scrollbarWidth == 16.0f
              && loadedArea->scroll == 0.0f && loadedArea->children.size() == 2);

        // Page d'onglets qui défile (menu Options) : ascenseur, et la molette la fait défiler.
        Interface::Document withTabs;
        Interface::Element tabs = Interface::MakeElement(withTabs, Interface::ElementType::Tabs);
        tabs.anchor = Interface::Anchor::TopLeft;
        tabs.size = {400.0f, 340.0f};
        tabs.titleHeight = 40.0f; // page de 300
        Interface::Element page = Interface::MakeElement(withTabs, Interface::ElementType::ScrollArea);
        page.anchor = Interface::Anchor::Stretch;
        page.position = {0.0f, 0.0f};
        page.size = {0.0f, 0.0f};
        Interface::Element tall = Interface::MakeElement(withTabs, Interface::ElementType::Button);
        tall.anchor = Interface::Anchor::TopLeft;
        tall.size = {200.0f, 500.0f};
        const std::uint32_t pageId = page.id;
        const std::uint32_t tallId = tall.id;
        page.children.push_back(tall);
        tabs.children.push_back(page);
        withTabs.roots = {tabs};
        const auto placedIn = [&](std::uint32_t id) {
            const std::vector<Interface::Placed> all = Interface::Arrange(withTabs, min, max);
            const auto found = std::ranges::find_if(all, [id](const Interface::Placed& item) { return item.element->id == id; });
            return found == all.end() ? Interface::Placed{} : *found;
        };
        CHECK(std::abs(placedIn(pageId).scrollRange - 200.0f) < 0.01f);
        Interface::Interaction tabsInteraction;
        Interface::Update(withTabs, tabsInteraction, min, max, {.position = {100.0f, 200.0f}, .wheel = -1.0f});
        CHECK(Interface::Find(withTabs, pageId)->scroll == 60.0f && Near(placedIn(tallId).rect.min, {0.0f, -20.0f}));
        return true;
    }
}

namespace {
    // Liste déroulante : un clic la déplie, un clic sur un choix le prend (sans toucher le bouton qu'elle couvre), un
    // clic ailleurs ou Échap la replie ; ses choix et le choix fait passent par le fichier.
    bool RunDropdownTests(const UI::Font& font) {
        Interface::Document document;
        Interface::Element window = Interface::MakeElement(document, Interface::ElementType::Window);
        window.anchor = Interface::Anchor::TopLeft;
        window.size = {600.0f, 400.0f};
        window.closeOnEscape = true;
        Interface::Element dropdown = Interface::MakeElement(document, Interface::ElementType::Dropdown);
        dropdown.anchor = Interface::Anchor::TopLeft;
        dropdown.position = {20.0f, 60.0f};
        dropdown.size = {200.0f, 40.0f}; // choix dépliés : y 100-140, 140-180, 180-220
        dropdown.options = {"Bas", "Moyen", "Élevé"};
        dropdown.value = 0.0f;
        Interface::Element button = Interface::MakeElement(document, Interface::ElementType::Button);
        button.anchor = Interface::Anchor::TopLeft;
        button.position = {20.0f, 150.0f};
        button.size = {200.0f, 40.0f}; // sous la liste dépliée
        window.children = {dropdown, button};
        document.roots.push_back(window);
        const Vector2f min{0.0f, 0.0f};
        const Vector2f max{1920.0f, 1080.0f};

        Interface::Interaction interaction;
        const auto frame = [&](Vector2f mouse, bool down, bool pressed, bool released, bool escape = false) {
            Interface::Update(document, interaction, min, max, {mouse, down, pressed, released, true, escape});
        };
        const auto click = [&](Vector2f mouse) {
            frame(mouse, true, true, false);
            frame(mouse, false, false, true);
        };

        click({100.0f, 80.0f});
        CHECK(interaction.openList == dropdown.id);
        frame({100.0f, 165.0f}, false, false, false);
        CHECK(interaction.hoveredOption == 1 && interaction.hovered == 0 && interaction.wantsMouse);
        UI::DrawList list(font);
        Interface::Draw(document, list, min, max, {.interaction = &interaction});
        frame({100.0f, 165.0f}, true, true, false);
        CHECK(interaction.changed == dropdown.id && interaction.openList == 0);
        CHECK(Interface::GetDropdownChoice(*Interface::Find(document, dropdown.id)) == 1);
        frame({100.0f, 165.0f}, false, false, true);
        CHECK(interaction.clicked == 0); // le clic était pour la liste, pas pour le bouton dessous

        // Échap replie la liste sans fermer la fenêtre ; un clic ailleurs aussi, sans rien choisir.
        click({100.0f, 80.0f});
        frame({100.0f, 80.0f}, false, false, false, true);
        CHECK(interaction.openList == 0 && interaction.escapeUsed && Interface::Find(document, window.id)->visible);
        click({100.0f, 80.0f});
        click({1000.0f, 800.0f});
        CHECK(interaction.openList == 0 && Interface::GetDropdownChoice(*Interface::Find(document, dropdown.id)) == 1);

        // Choix fait ramené dans les choix ; sans choix, aucun (et la liste ne se déplie pas).
        Interface::Element alone = Interface::MakeDefault(Interface::ElementType::Dropdown);
        alone.value = 7.0f;
        CHECK(Interface::GetDropdownChoice(alone) == static_cast<int>(alone.options.size()) - 1);
        alone.options.clear();
        CHECK(Interface::GetDropdownChoice(alone) == -1);

        // Fichier : choix et choix fait gardés.
        const auto reread = Interface::LoadFromString(Interface::SaveToString(document));
        CHECK(reread.has_value());
        const Interface::Element* loaded = Interface::Find(*reread, dropdown.id);
        CHECK(loaded && loaded->type == Interface::ElementType::Dropdown && loaded->options == dropdown.options);
        CHECK(loaded && Interface::GetDropdownChoice(*loaded) == 1);
        return true;
    }
    // Champ de texte : un clic lui donne le clavier (le jeu ne reçoit plus les touches), les caractères s'ajoutent
    // jusqu'à la limite, l'effacement retire le dernier (un caractère accentué entier), Entrée ou un clic ailleurs le
    // rendent, Échap aussi sans fermer la fenêtre ; texte et indication passent par le fichier.
    bool RunTextFieldTests(const UI::Font& font) {
        Interface::Document document;
        Interface::Element window = Interface::MakeElement(document, Interface::ElementType::Window);
        window.anchor = Interface::Anchor::TopLeft;
        window.size = {600.0f, 400.0f};
        window.closeOnEscape = true;
        Interface::Element field = Interface::MakeElement(document, Interface::ElementType::TextField);
        field.anchor = Interface::Anchor::TopLeft;
        field.position = {20.0f, 60.0f};
        field.size = {300.0f, 40.0f};
        field.maximum = 5.0f;
        field.placeholder = "Ton nom";
        window.children = {field};
        document.roots.push_back(window);
        const Vector2f min{0.0f, 0.0f};
        const Vector2f max{1920.0f, 1080.0f};
        const Vector2f inside{100.0f, 80.0f};

        Interface::Interaction interaction;
        const auto frame = [&](Vector2f mouse, bool pressed, std::string_view typed = {}, bool backspace = false,
                               bool enter = false, bool escape = false) {
            Interface::Update(document, interaction, min, max,
                              {.position = mouse, .down = pressed, .pressed = pressed, .released = false, .enabled = true,
                               .escape = escape, .wheel = 0.0f, .typed = typed, .backspace = backspace, .enter = enter});
        };
        const auto text = [&] { return Interface::Find(document, field.id)->text; };

        frame(inside, false, "x");
        CHECK(text().empty() && !interaction.wantsKeyboard); // pas encore pris : rien n'y entre
        frame(inside, true);
        CHECK(interaction.focused == field.id && interaction.wantsKeyboard);
        frame(inside, false, "Zoé");
        CHECK(text() == "Zoé" && interaction.changed == field.id);
        frame(inside, false, "\tabcd"); // la tabulation n'entre pas ; au plus 5 caractères
        CHECK(text() == "Zoéab");
        frame(inside, false, {}, true);
        frame(inside, false, {}, true);
        frame(inside, false, {}, true);
        CHECK(text() == "Zo"); // « é » retiré en entier (deux octets)
        UI::DrawList list(font);
        Interface::Draw(document, list, min, max, {.interaction = &interaction});
        frame(inside, false, {}, false, true);
        CHECK(interaction.focused == 0 && !interaction.wantsKeyboard);

        // Échap rend le clavier sans fermer la fenêtre ; un clic ailleurs aussi.
        frame(inside, true);
        frame(inside, false, {}, false, false, true);
        CHECK(interaction.focused == 0 && interaction.escapeUsed && Interface::Find(document, window.id)->visible);
        frame(inside, true);
        frame({1000.0f, 800.0f}, true);
        CHECK(interaction.focused == 0);
        // Fenêtre fermée : le champ perd le clavier.
        frame(inside, true);
        Interface::SetWindowOpen(document, window.name, false);
        frame(inside, false, "z");
        CHECK(interaction.focused == 0 && text() == "Zo");

        const auto reread = Interface::LoadFromString(Interface::SaveToString(document));
        CHECK(reread.has_value());
        const Interface::Element* loaded = Interface::Find(*reread, field.id);
        CHECK(loaded && loaded->type == Interface::ElementType::TextField && loaded->text == "Zo"
              && loaded->placeholder == "Ton nom" && loaded->maximum == 5.0f);
        return true;
    }
}

bool RunInterfaceTests() {
    auto font = UI::Font::Load(Platform::GetExecutableDirectory() / "assets" / "fonts" / "Arimo.ttf");
    if (!font) {
        std::printf("ÉCHEC : police introuvable (%s)\n", font.error().c_str());
        return false;
    }
    return RunLayoutTests() && RunDocumentTests() && RunInteractionTests(**font) && RunWindowTests() && RunTabsTests() && RunBindingTests()
        && RunScrollTests() && RunDropdownTests(**font) && RunTextFieldTests(**font) && RunDrawingTests(**font) && RunHorizonTests(**font);
}
