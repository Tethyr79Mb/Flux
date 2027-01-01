#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Color.hpp"
#include "Flux/Math/Vector2.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Platform/Input.hpp"
#include "Flux/UI/DrawList.hpp"
#include "Flux/UI/Icons.hpp"

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace Flux {
    class Input;
}

namespace Flux::UI {
    class DrawList;
    class Font;

    using WidgetId = std::uint64_t;

    struct Rect
    {
        Math::Vector2f min;
        Math::Vector2f max;

        Math::Vector2f GetSize() const { return max - min; }
    };

    // Zone d'ancrage : index dans la disposition, valable jusqu'à la prochaine SplitDock ou ClearDockLayout.
    using DockId = int;
    enum class DockSide { Left, Right, Top, Bottom };

    // Thèmes de couleurs prêts à l'emploi (Style::FromTheme), dans l'ordre de GetThemeNames.
    enum class Theme : std::uint8_t { Dark, Light, Graphite, ArsSolaris, Count };

    // Volume donné aux fenêtres, boutons et cartes. Tout à zéro (l'éditeur) : des aplats, sans rien de plus à dessiner.
    struct Relief
    {
        Math::LinearColor highlight{0.0f, 0.0f, 0.0f, 0.0f}; // arête éclairée en haut de ce qui dépasse
        Math::LinearColor drop{0.0f, 0.0f, 0.0f, 0.0f};      // ombre portée des boutons et des cartes
        Math::LinearColor hollow{0.0f, 0.0f, 0.0f, 0.0f};    // ombre dans les creux (listes, jauges)
        float dropSize = 0.0f;                               // flou de l'ombre portée, pixels
        float hollowSize = 0.0f;                             // profondeur de l'ombre des creux, pixels
        float gradient = 0.0f;      // boutons et cartes : part de lumière perdue du haut au bas (0 à 1)
        float panelGradient = 0.0f; // idem pour le fond des fenêtres
        Math::LinearColor outline{0.0f, 0.0f, 0.0f, 0.0f}; // contour des boutons et des cartes
    };

    struct FLUX_API Style
    {
        float fontSize = 15.0f;
        float panelPadding = 10.0f;          // marge intérieure des panneaux
        Math::Vector2f framePadding{7.0f, 5.0f}; // autour du texte dans les boutons et les champs
        float itemSpacing = 5.0f;            // entre deux widgets
        float labelFraction = 0.38f;         // part de la largeur réservée aux libellés des champs
        // Rayon des coins ; 0 : droits, négatif : coupés en biais.
        float panelRounding = 6.0f;          // panneaux (flottants, ancrés) et menus
        float frameRounding = 4.0f;          // boutons, champs et cases
        float shadowSize = 14.0f;            // flou de l'ombre (ou du halo) sous les panneaux flottants ; 0 : aucune

        // Police des titres, des boutons et des nombres mis en avant (Stat) ; font nul : celle du texte.
        FontRef titleFont{};
        float titleScale = 1.0f;     // taille de titleFont par rapport au texte (les polices étroites paraissent plus petites)
        float panelTitleSize = 0.0f; // taille du titre des fenêtres, donc hauteur de leur barre ; 0 : celle du texte
        bool collapsible = true;     // un clic sur la barre de titre replie la fenêtre (une flèche le montre)
        Relief relief{};
        // Décor propre à qui fournit le style, ajouté au fond des fenêtres flottantes min-max, dont il peut déborder ; nul : aucun.
        void (*decorate)(DrawList& list, Math::Vector2f min, Math::Vector2f max) = nullptr;

        Math::LinearColor text;
        Math::LinearColor textDisabled;
        Math::LinearColor windowBackground; // derrière les panneaux ancrés : barre de menus, onglets, séparateurs
        Math::LinearColor panelBackground;
        Math::LinearColor panelBorder;
        Math::LinearColor titleBackground;
        Math::LinearColor titleBackgroundActive;
        Math::LinearColor frame;
        Math::LinearColor frameHovered;
        Math::LinearColor frameActive;
        Math::LinearColor button;
        Math::LinearColor buttonHovered;
        Math::LinearColor buttonActive;
        Math::LinearColor header;        // titres de section repliables (composants de l'inspecteur)
        Math::LinearColor headerHovered;
        Math::LinearColor checkMark;     // aussi la couleur d'accent : onglet affiché, case cochée
        Math::LinearColor selection;
        Math::LinearColor separator;
        Math::LinearColor axisX;
        Math::LinearColor axisY;
        Math::LinearColor axisZ;
        Math::LinearColor card{1.0f, 1.0f, 1.0f, 0.05f}; // fond d'une carte (BeginCard, ActionRow), posé sur celui de la fenêtre
        Math::LinearColor accentText{0.0f, 0.0f, 0.0f};  // texte d'un bouton de la couleur d'accent
        Math::LinearColor shadow; // ombre des panneaux flottants (un halo coloré avec une couleur claire)

        static Style Dark();       // gris bleuté, accents bleus (le thème d'origine)
        static Style Light();      // fond clair, texte sombre
        static Style Graphite();   // gris neutres, accents orange
        static Style ArsSolaris(); // bleu nuit, accents cyan
        static Style FromTheme(Theme theme);
        // Mêmes couleurs, tailles d'un éditeur dense (texte 13 px, marges et espacements réduits) : deux fois plus de
        // réglages visibles. À appliquer avant Scaled.
        Style Compact() const;
        // Mêmes couleurs, tailles (texte, marges, arrondis, ombre) multipliées par scale : interface plus grande ou
        // plus petite. Les largeurs données par l'appelant (panneaux, vignettes) ne suivent pas.
        Style Scaled(float scale) const;
    };

    // Noms affichés des thèmes (« Sombre », « Clair »...), indexés par Theme ; aussi ceux enregistrés dans les
    // fichiers de réglages. ThemeFromName retourne Theme::Count pour un nom inconnu.
    FLUX_API std::span<const std::string_view> GetThemeNames();
    FLUX_API Theme ThemeFromName(std::string_view name);

    // Interface en mode immédiat : les widgets sont décrits à chaque frame par du code ordinaire,
    //     if (ui.Button("Sauver")) { ... }
    //     ui.Checkbox("V-Sync", vsync);
    // et lisent / modifient directement les variables du programme. Aucun arbre d'objets à synchroniser :
    // FluxUI ne garde que l'état qui ne peut pas vivre dans le programme (position des panneaux, champ en édition...).
    //
    // Chaque widget est identifié par son libellé, dans la portée du panneau et des PushId en cours.
    // Deux widgets de même libellé dans un panneau : ajouter un suffixe caché, "Position##soleil".
    class FLUX_API Context {
        public:
        explicit Context(const Font& font, const Style& style = Style::Dark());
        ~Context();

        Context(const Context&) = delete;
        Context& operator=(const Context&) = delete;

        // mouseEnabled false : la souris sert à autre chose (caméra en vol libre), l'UI l'ignore.
        void BeginFrame(const Input& input, Math::Vector2f screenSize, double deltaSeconds, bool mouseEnabled = true);
        // Ajoute les panneaux de la frame à output, du plus lointain au plus proche.
        void EndFrame(DrawList& output);

        // Vrai si la souris survole un panneau, une zone ancrée (hors zone centrale) ou manipule un widget :
        // le reste du programme doit l'ignorer.
        bool WantsMouse() const;
        // Vrai pendant la saisie dans un champ : les raccourcis clavier du jeu et de la caméra doivent se taire.
        bool WantsKeyboard() const;
        // Vrai tant qu'un widget est tenu (valeur glissée, bouton enfoncé, panneau déplacé) ou qu'un champ est en
        // saisie : une modification en cours n'est pas finie (annuler / refaire en fait un seul pas).
        bool IsInteracting() const;
        // Vrai tant que le dernier widget décrit (bouton...) est tenu : sert à commencer un glisser-déposer.
        bool IsItemActive() const;
        // Rectangle du dernier widget interactif décrit, et souris au-dessus de lui même si un autre widget est tenu
        // (cible d'un glisser-déposer).
        Rect GetItemRect() const;
        bool IsMouseOverItem() const;
        // Position de la souris si elle est sur area, dans la partie visible du panneau en cours : pour lire la valeur
        // survolée d'un dessin (Canvas). Vide sinon.
        std::optional<Math::Vector2f> GetMouseOver(const Rect& area) const;
        // Vrai si la souris est sur le panneau en cours (entre BeginPanel et EndPanel), sans rien par-dessus : ses
        // raccourcis (Ctrl+Z...) passent avant ceux du reste du programme.
        bool IsPanelHovered() const;
        // Liste de dessin du contenu du panneau en cours (repères de glisser-déposer...), ou nullptr hors panneau.
        DrawList* GetPanelDrawList();

        // Panneau déplaçable (par sa barre de titre), repliable (clic sur la barre) et redimensionnable (bords et
        // coins, une fois flottant). height 0 : hauteur ajustée au contenu ; sinon hauteur fixe, avec défilement
        // (molette ou barre) si le contenu dépasse. initialPosition et width ne servent qu'à la première apparition ;
        // height sert tant que l'utilisateur n'a pas changé la hauteur à la souris (elle devient alors fixe).
        // open : avec une croix dans la barre de titre, qui le met à false (le panneau est encore décrit dans
        // cette frame ; à l'appelant de ne plus l'afficher ensuite).
        // Retourne false si le panneau est replié : inutile alors de décrire son contenu. EndPanel doit être appelé
        // dans tous les cas.
        bool BeginPanel(std::string_view title, Math::Vector2f initialPosition, float width = 320.0f, float height = 0.0f,
                        bool* open = nullptr);
        void EndPanel();
        // Pictogramme du prochain panneau (BeginPanel), devant son titre et dans son onglet.
        void SetNextPanelIcon(Icon icon);

        // Widgets : seulement entre BeginPanel et EndPanel.
        void Text(std::string_view text);
        void TextDisabled(std::string_view text);
        // Entre BeginDisabled et EndDisabled (imbricables), les widgets sont affichés en grisé et ne réagissent pas :
        // valeurs visibles mais non modifiables (la scène en mode Jouer).
        void BeginDisabled(bool disabled = true);
        void EndDisabled();
        // Libellé à gauche, texte à droite, alignés comme les champs.
        void LabelText(std::string_view label, std::string_view text);
        // Comme LabelText, mais la valeur est un bouton (la touche d'une action : un clic pour la changer).
        // highlighted : bordure d'accent (en attente d'une touche). Vrai au clic.
        bool LabelButton(std::string_view label, std::string_view text, bool highlighted = false);
        // Titre de page (fenêtre Paramètres) : plus grand que le texte, pictogramme devant.
        void Heading(std::string_view text, Icon icon = Icon::None);
        // Ligne de titre d'un objet (haut de l'inspecteur) : pictogramme, titre, et detail en grisé aligné à droite (son
        // genre) ; le titre est coupé avant le détail s'il est trop long.
        void TitleLine(std::string_view title, Icon icon, std::string_view detail = {});
        // Titre d'un groupe de réglages : couleur d'accent, trait fin dessous, de l'air au-dessus.
        void SectionTitle(std::string_view text);
        // Aide sous un réglage : plus petite, grisée, renvoyée à la ligne à la largeur de la zone, collée au widget
        // précédent.
        void HelpText(std::string_view text);
        // Texte ordinaire, renvoyé à la ligne de même.
        void Paragraph(std::string_view text);
        // Vrai au clic (bouton relâché sur le widget).
        bool Button(std::string_view label);
        // Bouton avec un pictogramme devant le libellé ; fullWidth : toute la largeur de la ligne, libellé centré.
        bool Button(std::string_view label, Icon icon, bool fullWidth = false);
        // Bouton de l'action principale, de la couleur d'accent ; grisé (BeginDisabled), un bouton ordinaire. Vrai au clic.
        bool AccentButton(std::string_view label);
        // Bouton teinté de color : une action qui engage (rouge pour abandonner ou supprimer). Grisé, un bouton ordinaire.
        bool TintedButton(std::string_view label, Math::LinearColor color);
        // Onglet : bouton de la couleur d'accent s'il est choisi. Les suivants avec SameLine. Vrai au clic.
        bool Tab(std::string_view label, Icon icon, bool selected);
        // Ligne d'une liste sur toute la largeur (un objet à poser, un élément à choisir) : pictogramme et libellé à
        // gauche, fond au survol, en couleur de sélection si selected. Vrai au clic ; IsItemActive pour un glisser.
        bool Selectable(std::string_view label, Icon icon = Icon::None, bool selected = false);
        // Chemin cliquable (fil d'Ariane, comme dans un explorateur) : les segments séparés par des chevrons, le dernier
        // en clair. Retourne l'index du segment cliqué, ou -1.
        int Breadcrumb(std::string_view id, std::span<const std::string> segments);
        // Bouton à deux états (un filtre) : enfoncé tant que value est vrai, un clic l'inverse. Vrai au clic.
        bool ToggleButton(std::string_view label, Icon icon, bool& value);

        // Cartes : un groupe de widgets sur son propre fond, en relief, de la hauteur de son contenu (connue à la frame
        // suivante : le fond manque à la toute première). sunken : en creux, sur la couleur des champs.
        void BeginCard(std::string_view id, bool sunken = false);
        void EndCard();
        // Section : une carte bordée, title dans son bandeau (aussi son identifiant). color : sa teinte, sinon l'accent.
        void BeginSection(std::string_view title, std::optional<Math::LinearColor> color = {});
        void EndSection();
        // Ligne d'une liste de choses à faire : case, texte, valeur à droite. En cours, elle ressort en color.
        enum class TaskState : std::uint8_t { Pending, Active, Done };
        void TaskRow(std::string_view text, std::string_view value, TaskState state, Math::LinearColor color);
        // Place pour un dessin de l'appelant (emblème, courbe) ; size.x <= 0 : toute la ligne. Donne le rectangle dans area ;
        // la liste ne sert que jusqu'au prochain widget, nulle hors d'un panneau.
        DrawList* Canvas(Math::Vector2f size, Rect& area);
        // Nom à gauche en grisé, valeur mise en avant à droite (titleFont) ; color : celle de la valeur.
        void Stat(std::string_view label, std::string_view value, std::optional<Math::LinearColor> color = {});
        // Jauge en creux sur toute la ligne, remplie de la couleur d'accent ; fraction de 0 à 1.
        void ProgressBar(float fraction);
        // Une chose et ce qu'on peut en faire : nom, détail dessous, bouton à droite (accent : de la couleur d'accent).
        // Sur sa propre carte, sauf dans un BeginCard. Entre BeginDisabled et EndDisabled, le bouton n'est qu'un texte.
        // name sert aussi d'identifiant. Vrai au clic.
        bool ActionRow(std::string_view name, std::string_view detail, std::string_view button, bool accent = false);
        // Info-bulle du dernier widget décrit : apparaît quand la souris reste un instant dessus.
        //     ui.Button("Effacer"); ui.SetItemTooltip("Vide la console");
        void SetItemTooltip(std::string_view text);
        // Onglet d'une rangée (les suivants avec SameLine) : l'appelant garde l'onglet affiché.
        //     if (ui.Tab("Graphiques", tab == 0)) tab = 0;
        // Vrai au clic.
        bool Tab(std::string_view label, bool selected);
        // Onglet vertical à pictogramme (colonne d'onglets à gauche d'un panneau, comme les Propriétés de Blender) :
        // un carré sur toute la largeur de la zone en cours, le libellé en info-bulle. Les suivants dessous.
        //     ui.BeginChild("onglets", ui.GetIconTabWidth(), 0.0f);
        //     if (ui.IconTab("Relief", Icon::Mountain, tab == 0)) tab = 0;
        //     ui.EndChild();
        //     ui.SameLine();
        //     ui.BeginChild("réglages", 0.0f, 0.0f, false); ... ui.EndChild();
        // Vrai au clic.
        bool IconTab(std::string_view label, Icon icon, bool selected);
        // Largeur d'une zone (BeginChild) qui tient une colonne d'IconTab.
        float GetIconTabWidth() const;
        // Retourne true quand la valeur vient de changer.
        bool Checkbox(std::string_view label, bool& value);

        // Champs numériques : glisser horizontalement pour changer la valeur (Maj : x10, Ctrl : /10),
        // ou cliquer pour la taper (Entrée valide, Échap annule ; la virgule est acceptée).
        // speed : variation par pixel ; decimals : chiffres affichés. Retournent true quand la valeur change.
        // SetNextUnit : unité affichée en grisé après la valeur dans le prochain champ (« m », « °/s »), si elle tient.
        void SetNextUnit(std::string_view unit);
        static constexpr double NoMin = std::numeric_limits<double>::lowest();
        static constexpr double NoMax = std::numeric_limits<double>::max();
        bool DragFloat(std::string_view label, float& value, float speed = 0.01f, double min = NoMin, double max = NoMax,
                       int decimals = 3);
        bool DragDouble(std::string_view label, double& value, double speed = 0.01, double min = NoMin, double max = NoMax,
                        int decimals = 3);
        bool DragFloat3(std::string_view label, Math::Vector3f& value, float speed = 0.01f, double min = NoMin,
                        double max = NoMax, int decimals = 3);
        bool DragFloat2(std::string_view label, Math::Vector2f& value, float speed = 0.01f, double min = NoMin,
                        double max = NoMax, int decimals = 3);
        bool DragDouble3(std::string_view label, Math::Vector3d& value, double speed = 0.01, double min = NoMin,
                         double max = NoMax, int decimals = 3);

        // Champ texte : cliquer pour éditer, Entrée ou clic ailleurs valide, Échap annule.
        // Retourne true quand une nouvelle valeur vient d'être validée (pas à chaque touche).
        bool InputText(std::string_view label, std::string& value);
        // Champ texte suivi d'un bouton « ... » (choisir un fichier) : browse devient true au clic sur le bouton,
        // à l'appelant d'ouvrir le choix et de modifier value.
        bool InputTextBrowse(std::string_view label, std::string& value, bool& browse);

        // Couleur linéaire éditée en sRGB 0-255 (les valeurs d'un sélecteur de couleur), avec un aperçu ;
        // un clic sur l'aperçu ouvre le sélecteur de couleur (SetColorPicker), s'il y en a un.
        bool ColorEdit3(std::string_view label, Math::LinearColor& color);
        // Idem, plus l'opacité (alpha, 0 : invisible, 255 : opaque), linéaire.
        bool ColorEdit4(std::string_view label, Math::LinearColor& color);

        // Entiers : même principe que les champs numériques, sans décimales.
        bool DragInt(std::string_view label, std::int32_t& value, float speed = 0.2f, double min = NoMin, double max = NoMax);
        // Entiers 64 bits (secteurs).
        bool DragInt3(std::string_view label, Math::Vector3i64& value, float speed = 0.2f);

        // Champ de recherche : une loupe, hint en grisé tant qu'il est vide, une croix pour l'effacer. Contrairement
        // à InputText, value change à chaque touche (le filtre suit la frappe) ; Échap l'efface. Retourne true quand
        // value change. width <= 0 : tout le reste de la ligne.
        bool SearchField(std::string_view id, std::string& value, std::string_view hint = "Rechercher...",
                         float width = 0.0f);

        // Choix parmi quelques valeurs (énumération) : un clic ouvre la liste sous le champ, un clic sur une valeur
        // la choisit. Retourne true quand index change.
        bool Choice(std::string_view label, int& index, std::span<const std::string_view> options);

        // Titre de section repliable (un composant dans l'inspecteur). Retourne true si la section est dépliée ;
        // pas de TreePop. defaultOpen ne sert qu'à la première apparition. icon : pictogramme devant le titre.
        // remove : une croix au bout du titre, qui le met à true (retirer le composant). menu : trois points au bout du
        // titre, qui le mettent à true ; OpenPopupMenu, appelé juste après (avant d'autres widgets), ouvre alors le menu
        // sous le titre.
        bool CollapsingHeader(std::string_view label, bool defaultOpen = true, Icon icon = Icon::None, bool* remove = nullptr,
                              bool* menu = nullptr);

        // Barre de menus en haut de l'écran, au-dessus de tous les panneaux (qui ne peuvent plus passer dessous) :
        //     if (ui.BeginMainMenuBar()) {
        //         if (ui.BeginMenu("Fichier")) {
        //             if (ui.MenuItem("Enregistrer", "Ctrl+S")) { ... }
        //             ui.EndMenu();
        //         }
        //         ui.EndMainMenuBar();
        //     }
        // Hors de tout panneau. Un clic sur un titre ouvre son menu ; un clic ailleurs ou Échap le referme.
        bool BeginMainMenuBar();
        void EndMainMenuBar();
        // Vrai si ce menu est ouvert : décrire ses éléments puis appeler EndMenu.
        bool BeginMenu(std::string_view label);
        void EndMenu();
        // Menu contextuel du dernier widget décrit, ouvert par un clic droit sur lui ; id le distingue des autres.
        // Vrai s'il est ouvert : décrire ses éléments (MenuItem) puis appeler EndMenu.
        // Un seul menu s'ouvre par clic : celui du premier widget décrit sous la souris (une vignette avant le fond
        // de sa zone).
        bool BeginContextMenu(std::string_view id = "contexte");
        // Menu ouvert par le programme (un bouton « Ajouter ») sous le dernier widget décrit :
        //     if (ui.Button("Ajouter")) ui.OpenPopupMenu("ajouter");
        //     if (ui.BeginPopupMenu("ajouter")) { if (ui.MenuItem(...)) ...; ui.EndMenu(); }
        void OpenPopupMenu(std::string_view id);
        bool BeginPopupMenu(std::string_view id);
        // Idem à cette position (sous la souris), aussi hors de tout panneau : un menu sur la vue centrale.
        void OpenPopupMenu(std::string_view id, Math::Vector2f position);
        // Vrai au clic, qui referme le menu. shortcut n'est qu'affiché : le raccourci reste à gérer par l'appelant.
        bool MenuItem(std::string_view label, std::string_view shortcut = {}, bool enabled = true, Icon icon = Icon::None);
        // Bouton dans la barre de menus (après les menus, ou à la position donnée par SetMenuBarCursor) ;
        // highlighted : dessiné comme enfoncé (mode en cours). Vrai au clic.
        // icon : pictogramme devant le libellé (libellé vide : le pictogramme seul).
        bool MenuBarButton(std::string_view label, bool highlighted = false, Icon icon = Icon::None);
        // Bouton couleur de la barre : un carré de la couleur (opaque) ; un clic ouvre le sélecteur de couleur
        // (SetColorPicker), sans lui le bouton est inerte. Retourne true quand color change.
        bool MenuBarColorButton(std::string_view label, Math::LinearColor& color);
        // Texte dans la barre (de menus ou d'état), avec un pictogramme devant s'il y en a un ; disabled : grisé.
        void MenuBarText(std::string_view text, Icon icon = Icon::None, bool disabled = false);
        // Position horizontale du prochain élément de la barre (pour centrer des boutons, par exemple).
        void SetMenuBarCursor(float x);
        // Taille d'un texte dans la police de l'interface.
        Math::Vector2f MeasureText(std::string_view text) const;
        // Barre d'outils sous la barre de menus (décrite après elle), plus haute : des boutons à pictogramme
        // (MenuBarButton, avec SetItemTooltip pour leur nom), rangés en groupes par ToolBarSeparator. Hors de tout
        // panneau.
        bool BeginToolBar();
        void EndToolBar();
        void ToolBarSeparator();
        // Hauteur des éléments de la barre en cours : un MenuBarButton à pictogramme seul est un carré de ce côté dans
        // la barre d'outils (pour centrer des boutons ou les aligner à droite).
        float GetBarItemHeight() const;
        // Hauteur de la barre de menus et de la barre d'outils (0 sans barre) : la place à laisser en haut de l'écran.
        float GetMenuBarHeight() const;
        // Barre d'état en bas de l'écran, au-dessus des panneaux : même contenu que la barre de menus (MenuBarButton,
        // MenuBarText, SetMenuBarCursor), sans menus. Hors de tout panneau.
        bool BeginStatusBar();
        void EndStatusBar();
        // Hauteur de la barre d'état (0 sans barre) : la place à laisser en bas de l'écran.
        float GetStatusBarHeight() const;

        // Ancrage : une zone de l'écran découpée en rectangles par des séparateurs à glisser. Chaque rectangle
        // accueille un ou plusieurs panneaux (en onglets s'ils sont plusieurs) ; le rectangle central reste libre
        // (la vue 3D de l'éditeur). Construction, une fois :
        //     const DockId root = ui.ClearDockLayout();           // tout l'espace, central
        //     const auto [left, rest] = ui.SplitDock(root, DockSide::Left, 0.2f);
        //     ui.DockPanel("Hiérarchie", left);                   // rest reste central
        // puis à chaque frame, avant les panneaux :
        //     const Rect view = ui.DockSpace(zone);
        // Un panneau ancré garde son BeginPanel / EndPanel : sa position et sa taille viennent de sa zone, et
        // BeginPanel retourne false quand un autre onglet est affiché. Sans DockSpace dans la frame (Ars Solaris.exe),
        // tous les panneaux flottent.
        struct DockSplit
        {
            DockId side; // la nouvelle zone, du côté demandé
            DockId rest; // le reste, qui garde les panneaux (et le rôle central) de la zone découpée
        };
        // Vide la disposition ; retourne la zone unique, centrale, qui couvre tout l'espace.
        DockId ClearDockLayout();
        // fraction : part de la zone donnée au côté demandé (entre 0 et 1).
        DockSplit SplitDock(DockId zone, DockSide side, float fraction);
        // Ajoute un panneau (par son titre, ##suffixe compris) aux onglets d'une zone non centrale.
        void DockPanel(std::string_view title, DockId zone);
        // Ajoute le panneau aux onglets de la zone de neighbour s'il n'est encore nulle part (ni ancré, ni flottant
        // connu) : un panneau nouveau trouve sa place dans une disposition enregistrée sans lui. true s'il a été ancré.
        bool DockPanelNextTo(std::string_view title, std::string_view neighbour);
        // Affiche l'onglet du panneau dans sa zone (dès qu'il est décrit), ou le met au premier plan s'il flotte.
        void FocusPanel(std::string_view title);
        // Pose la disposition sur min-max (sous la barre de menus, en général), gère séparateurs et onglets.
        // Retourne le rectangle central.
        Rect DockSpace(Math::Vector2f min, Math::Vector2f max);
        // Disposition en JSON (proportions, panneaux et onglet affiché de chaque zone, place et taille des panneaux
        // flottants), pour la retrouver au prochain lancement. Load retourne false (disposition inchangée) si le
        // texte n'est pas valide ; les panneaux flottants reprennent leur place à leur prochaine apparition.
        std::string SaveDockLayout() const;
        bool LoadDockLayout(std::string_view json);

        // Nœud d'arbre (hiérarchie) : flèche pour déplier, clic sur le libellé pour sélectionner,
        // double-clic pour déplier aussi. Quand open est vrai, décrire les enfants puis appeler TreePop.
        struct TreeNodeResult
        {
            bool open = false;
            bool clicked = false;
            bool doubleClicked = false;
            bool buttonClicked = false; // bouton du bout de la ligne (SetNextTreeNodeExtras)
        };
        // defaultOpen ne sert qu'à la première apparition du nœud.
        // icon : pictogramme devant le nom (type de l'objet...).
        TreeNodeResult TreeNode(std::string_view label, bool selected, bool leaf = false, bool defaultOpen = false,
                                Icon icon = Icon::None);
        void TreePop();
        // Force l'état déplié du prochain TreeNode (pour montrer une sélection faite ailleurs, par exemple).
        void SetNextTreeNodeOpen(bool open);
        // Pictogrammes au bout de la prochaine ligne d'arbre, contre le bord droit : button, cliquable (l'œil de
        // visibilité ; buttonDim : grisé, comme un objet caché), puis badge à sa gauche, une simple marque (prefab).
        // Icon::None : rien à cette place.
        void SetNextTreeNodeExtras(Icon button, bool buttonDim, Icon badge = Icon::None);

        // Vignette d'une grille (explorateur de fichiers) : une icône, une bande de couleur portant badge (court texte
        // du type : « 3D », « Image » ; pas de bande s'il est vide), le nom dessous (raccourci s'il déborde).
        // image : icône à dessiner (celle du système) à la place du pictogramme icon.
        // Les suivantes avec SameLine tant que GetAvailableWidth le permet.
        struct TileResult
        {
            bool clicked = false;
            bool doubleClicked = false;
        };
        TileResult Tile(std::string_view label, Icon icon, std::string_view badge, Math::LinearColor badgeColor, bool selected,
                        float width, const TextureInfo* image = nullptr);
        // Liste en colonnes (explorateur en mode liste) : ListHeader puis une ListRow par élément. Le nom prend la place
        // qui reste à gauche ; les colonnes suivent, chacune de sa largeur. Celles qui ne tiennent pas (le nom réduit à
        // moins de huit fois la taille du texte) sont cachées en partant de la dernière, dans l'en-tête comme dans les
        // lignes. Clic et double-clic comme Tile ; image : remplace le pictogramme, comme pour Tile.
        struct ListColumn
        {
            std::string_view text;
            float width = 0.0f;
        };
        void ListHeader(std::string_view name, std::span<const ListColumn> columns);
        TileResult ListRow(std::string_view label, Icon icon, std::span<const ListColumn> columns, bool selected,
                           const TextureInfo* image = nullptr);
        // Molette de la souris pas encore prise par une zone qui défile, retirée : la suite de la frame ne la voit plus
        // (Ctrl + molette pour la taille des vignettes, par exemple). 0 si rien.
        float TakeWheel();

        // Zone de taille donnée dans le panneau, avec son propre défilement (molette au-dessus d'elle) : deux
        // colonnes qui défilent chacune de leur côté, par exemple. width ou height <= 0 : tout ce qui reste de la
        // ligne ou du panneau. Décrire son contenu puis appeler EndChild ; elle compte ensuite comme un widget
        // (SameLine, BeginContextMenu pour un clic droit dans son fond).
        // background false : pas de fond (la zone prolonge le panneau).
        void BeginChild(std::string_view id, float width, float height, bool background = true);
        void EndChild();
        // La zone en cours (BeginChild) défilera jusqu'en bas : une console qui suit ses nouvelles lignes.
        void SetScrollToEnd();
        // Largeur libre de la ligne en cours (panneau ou zone), pour ranger des vignettes en grille.
        float GetAvailableWidth() const;
        // Hauteur libre sous le dernier widget jusqu'au bas du panneau ; 0 si sa hauteur suit son contenu.
        float GetAvailableHeight() const;

        void Separator();
        // Le prochain widget se place à droite du précédent au lieu d'en dessous.
        void SameLine();

        // Portée d'identifiants : pour des widgets répétés dans une boucle (une ligne par entité, par exemple).
        void PushId(std::string_view id);
        void PushId(std::uint64_t id);
        void PopId();

        const Style& GetStyle() const;
        // Change les couleurs et les tailles (un autre thème, par exemple), dès la frame suivante ; hors des panneaux.
        void SetStyle(const Style& style);
        // Style propre à une fenêtre : PushStyle avant son BeginPanel, PopStyle après son EndPanel. Le jeu habille ainsi ses
        // fenêtres sans toucher au thème de l'éditeur, qui les affiche dans la même interface. style est copié.
        void PushStyle(const Style& style);
        void PopStyle();

        // Curseur voulu par l'interface pour cette frame (double flèche au bord d'un panneau ou sur un séparateur) :
        // Engine le donne à la fenêtre après EndFrame.
        MouseCursor GetMouseCursor() const;
        // Curseur voulu par le programme pour cette frame (poignée sous la souris dans une vue), si l'interface n'en
        // demande pas un autre.
        void SetMouseCursor(MouseCursor cursor);

        // Sélecteur de couleur ouvert par l'aperçu de ColorEdit3 (Engine y branche celui du système) :
        // modifie la couleur et retourne true, ou retourne false si l'utilisateur annule.
        using ColorPicker = std::function<bool(Math::LinearColor& color)>;
        void SetColorPicker(ColorPicker picker);

        private:
        bool ColorEdit(std::string_view label, Math::LinearColor& color, bool alpha);

        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
