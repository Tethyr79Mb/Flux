#include "Panels/SceneViewport.hpp"

#include "Panels/GroundSnap.hpp"
#include "Panels/Mounts.hpp"
#include "Panels/SceneEditor.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components/Audio.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Interface.hpp>
#include <Flux/Scene/Components/Physics.hpp>
#include <Flux/Scene/Components/Planet.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Components/Sky.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/UI/DrawList.hpp>
#include <Flux/UI/Icons.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <string>

namespace FluxEditor {
    using namespace Flux;
    using Math::Vector2f;
    using Math::Vector3d;

    namespace {
        constexpr float ArrowPixels = 100.0f;   // longueur des flèches du gizmo à l'écran
        constexpr float HeadLength = 14.0f;      // pointe de flèche
        constexpr float HeadHalfWidth = 6.0f;
        constexpr float GrabPixels = 7.0f;       // distance de saisie d'une flèche
        constexpr float MinVisiblePixels = 12.0f; // axe pointé vers la caméra : trop court, masqué
        constexpr float ScaleBoxHalf = 5.0f;     // carré au bout d'un axe d'échelle
        constexpr float CenterHalf = 7.0f;       // carré du centre : échelle des trois axes
        constexpr float RingPixels = 90.0f;      // rayon des anneaux de rotation à l'écran
        constexpr int RingSegments = 48;
        constexpr float RadiansPerPixel = 0.5f * std::numbers::pi_v<float> / 180.0f; // 0,5° par pixel glissé
        constexpr float MinScale = 0.001f;       // comme l'inspecteur
        constexpr float MaxScale = 1.0e6f;
        constexpr float UniformScalePixels = 200.0f; // glisser de 200 pixels multiplie l'échelle par e
        constexpr Vector3d Axes[3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
        constexpr float LightIconSize = 24.0f;   // ampoule qui montre une lumière (invisible sinon), cliquable
        constexpr int CircleSegments = 48;       // cercles de la portée d'une lumière

        // Boutons de mode en pictogrammes, en haut à gauche de la vue ; le nom du survolé s'affiche à côté.
        struct ToolbarButton
        {
            SceneViewport::GizmoMode mode;
            UI::Icon icon;
            const char* label;
        };
        constexpr ToolbarButton ToolbarButtons[3] = {{SceneViewport::GizmoMode::Move, UI::Icon::Move, "Déplacer (W)"},
                                                     {SceneViewport::GizmoMode::Rotate, UI::Icon::Rotate, "Tourner (E)"},
                                                     {SceneViewport::GizmoMode::Scale, UI::Icon::Scale, "Échelle (R)"}};
        // Après les trois modes, un peu à l'écart : afficher ou cacher la grille au sol ; puis l'aimantation de
        // chaque mode (un bouton pour l'activer, un pour choisir son pas) ; enfin la pose au sol.
        constexpr int GridButton = 3;
        constexpr int FirstSnapButton = 4; // 4 et 5 : déplacement ; 6 et 7 : rotation ; 8 et 9 : échelle
        constexpr int GroundButton = 10;
        constexpr int ToolbarButtonCount = 11;
        constexpr float ToolbarGroupGap = 10.0f;
        constexpr float StepButtonWidth = 58.0f;
        constexpr float StepRowHeight = 24.0f;

        // Pas proposés pour chaque mode, comme dans Unreal : en mètres, en degrés, en facteur d'échelle.
        struct SnapStep
        {
            double value;
            const char* label;
        };
        constexpr SnapStep MoveSteps[] = {{0.01, "1 cm"}, {0.05, "5 cm"}, {0.1, "10 cm"}, {0.25, "25 cm"},
                                          {0.5, "50 cm"}, {1.0, "1 m"}, {5.0, "5 m"}, {10.0, "10 m"}};
        constexpr SnapStep RotateSteps[] = {{5.0, "5°"}, {10.0, "10°"}, {15.0, "15°"}, {22.5, "22,5°"},
                                            {30.0, "30°"}, {45.0, "45°"}, {90.0, "90°"}};
        constexpr SnapStep ScaleSteps[] = {{0.0625, "0,0625"}, {0.125, "0,125"}, {0.25, "0,25"},
                                           {0.5, "0,5"}, {1.0, "1"}, {10.0, "10"}};
        constexpr std::span<const SnapStep> SnapSteps[3] = {MoveSteps, RotateSteps, ScaleSteps};
        constexpr const char* SnapLabels[3][2] = {{"Aimanter le déplacement à la grille", "Ne plus aimanter le déplacement"},
                                                  {"Tourner par pas", "Ne plus tourner par pas"},
                                                  {"Mettre à l'échelle par pas", "Ne plus mettre à l'échelle par pas"}};
        constexpr const char* StepLabels[3] = {"Pas du déplacement", "Pas de la rotation", "Pas de l'échelle"};
        constexpr float ToolbarTextSize = 14.0f;
        constexpr float ToolbarButtonSize = 30.0f;
        constexpr float ToolbarIconSize = 18.0f;
        constexpr Vector2f ToolbarMargin{8.0f, 8.0f};

        float& Component(Math::Vector3f& v, int axis) {
            return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
        }

        double& Component(Vector3d& v, int axis) {
            return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
        }

        float Length(Vector2f v) {
            return std::sqrt(v.x * v.x + v.y * v.y);
        }

        float DistanceToSegment(Vector2f p, Vector2f a, Vector2f b) {
            const Vector2f ab = b - a;
            const float lengthSquared = ab.x * ab.x + ab.y * ab.y;
            const float t = lengthSquared > 0.0f
                                ? std::clamp(((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / lengthSquared, 0.0f, 1.0f)
                                : 0.0f;
            return Length(p - (a + ab * t));
        }

        // Flèche d'un axe à l'écran : de l'origine du gizmo à la pointe.
        struct Arrow
        {
            bool visible = false;
            Vector2f start;
            Vector2f end;  // base de la pointe
            Vector2f tip;
            Vector2f normal; // demi-largeur de la pointe
        };

        // Flèches du gizmo placé en origin (relatif à la caméra), le long des axes tournés par rotation ; nullopt s'il
        // est derrière la caméra.
        std::optional<std::array<Arrow, 3>> ProjectGizmo(const ScreenProjection& projection, const Vector3d& origin,
                                                         const Math::Quaternionf& rotation = {}) {
            const std::optional<Vector2f> start = projection.ToScreen(origin);
            if (!start) {
                return std::nullopt;
            }
            const double length = projection.PixelsToMeters(ArrowPixels, projection.GetDepth(origin));
            std::array<Arrow, 3> arrows;
            for (int axis = 0; axis < 3; ++axis) {
                Arrow& arrow = arrows[axis];
                Vector2f a;
                Vector2f b;
                if (!projection.ProjectSegment(origin, origin + rotation.Rotate(Axes[axis]) * length, a, b)) {
                    continue;
                }
                const float pixels = Length(b - *start);
                if (pixels < MinVisiblePixels) {
                    continue;
                }
                const Vector2f direction = (b - *start) * (1.0f / pixels);
                arrow.visible = true;
                arrow.start = *start;
                arrow.end = b;
                arrow.tip = b + direction * HeadLength;
                arrow.normal = Vector2f{-direction.y, direction.x} * HeadHalfWidth;
            }
            return arrows;
        }

        // Ce qu'un clic dans la vue sélectionne quand il touche l'entité : une pièce fixe d'un vaisseau (coque, paroi,
        // console) sélectionne le vaisseau entier, qu'on déplace d'un bloc ; un personnage ou un objet simulé à bord se
        // sélectionne lui-même. Les pièces restent accessibles dans l'onglet Scènes.
        Entity SelectableOf(const Scene& scene, Entity entity) {
            if (entity == NullEntity || scene.TryGet<CharacterComponent>(entity)) {
                return entity;
            }
            if (const auto* collider = scene.TryGet<ColliderComponent>(entity); collider && collider->simulatePhysics) {
                return entity;
            }
            const Entity ship = scene.GetShip(entity);
            return ship != NullEntity ? ship : entity;
        }

        // Cercle de centre center dans le plan (u, v) (unitaires, perpendiculaires), en segments à l'écran.
        void DrawCircle(UI::DrawList& list, const ScreenProjection& projection, const Vector3d& center, const Vector3d& u,
                        const Vector3d& v, double radius, Math::LinearColor color) {
            for (int i = 0; i < CircleSegments; ++i) {
                const double a0 = 2.0 * std::numbers::pi * i / CircleSegments;
                const double a1 = 2.0 * std::numbers::pi * (i + 1) / CircleSegments;
                Vector2f p0;
                Vector2f p1;
                if (projection.ProjectSegment(center + (u * std::cos(a0) + v * std::sin(a0)) * radius,
                                              center + (u * std::cos(a1) + v * std::sin(a1)) * radius, p0, p1)) {
                    list.AddLine(p0, p1, color, 1.5f);
                }
            }
        }

        // Portée de la lumière sélectionnée : trois cercles pour une ponctuelle (la sphère qu'elle éclaire), le cône et
        // son fond pour un spot.
        void DrawLightRange(UI::DrawList& list, const ScreenProjection& projection, const RelativeTransform& transform,
                            const LightComponent& light, Math::LinearColor color) {
            const Vector3d center = transform.position;
            const double range = light.range;
            if (light.type == LightType::Point) {
                DrawCircle(list, projection, center, Axes[0], Axes[1], range, color);
                DrawCircle(list, projection, center, Axes[1], Axes[2], range, color);
                DrawCircle(list, projection, center, Axes[2], Axes[0], range, color);
                return;
            }
            const Vector3d axis = transform.rotation.Rotate(Vector3d{0.0, 0.0, -1.0});
            const Vector3d u = transform.rotation.Rotate(Axes[0]);
            const Vector3d v = transform.rotation.Rotate(Axes[1]);
            const double half = 0.5 * std::clamp(static_cast<double>(light.angle), 1.0, 179.0) * std::numbers::pi / 180.0;
            // Le fond du cône sur la sphère de portée : à range x cos devant, de rayon range x sin.
            const Vector3d baseCenter = center + axis * (range * std::cos(half));
            const double baseRadius = range * std::sin(half);
            DrawCircle(list, projection, baseCenter, u, v, baseRadius, color);
            for (const Vector3d& side : {u, -u, v, -v}) {
                Vector2f a;
                Vector2f b;
                if (projection.ProjectSegment(center, baseCenter + side * baseRadius, a, b)) {
                    list.AddLine(a, b, color, 1.5f);
                }
            }
        }

        // Anneau de rotation d'un axe du monde : cercle dans le plan perpendiculaire, découpé en segments à l'écran.
        struct Ring
        {
            std::array<std::pair<Vector2f, Vector2f>, RingSegments> segments;
            int count = 0;
        };

        std::array<Ring, 3> ProjectRings(const ScreenProjection& projection, const Vector3d& origin) {
            const double radius = projection.PixelsToMeters(RingPixels, projection.GetDepth(origin));
            std::array<Ring, 3> rings;
            for (int axis = 0; axis < 3; ++axis) {
                const Vector3d u = Axes[(axis + 1) % 3] * radius;
                const Vector3d v = Axes[(axis + 2) % 3] * radius;
                Vector3d previous = origin + u;
                for (int i = 1; i <= RingSegments; ++i) {
                    const double angle = 2.0 * std::numbers::pi * i / RingSegments;
                    const Vector3d next = origin + u * std::cos(angle) + v * std::sin(angle);
                    Vector2f a;
                    Vector2f b;
                    if (projection.ProjectSegment(previous, next, a, b)) {
                        rings[axis].segments[rings[axis].count++] = {a, b};
                    }
                    previous = next;
                }
            }
            return rings;
        }

        float DistanceToRing(Vector2f p, const Ring& ring) {
            float closest = std::numeric_limits<float>::max();
            for (int i = 0; i < ring.count; ++i) {
                closest = std::min(closest, DistanceToSegment(p, ring.segments[i].first, ring.segments[i].second));
            }
            return closest;
        }

        bool IsInSquare(Vector2f p, Vector2f center, float half) {
            return std::abs(p.x - center.x) <= half && std::abs(p.y - center.y) <= half;
        }

        // Les 12 arêtes du cube unité placé par transform.
        void DrawBoxEdges(UI::DrawList& list, const ScreenProjection& projection, const RelativeTransform& transform,
                          const Math::Box3f& box, Math::LinearColor color) {
            std::array<Vector3d, 8> corners;
            for (int i = 0; i < 8; ++i) {
                const Vector3d local{(i & 1 ? box.max.x : box.min.x) * transform.scale.x,
                                     (i & 2 ? box.max.y : box.min.y) * transform.scale.y,
                                     (i & 4 ? box.max.z : box.min.z) * transform.scale.z};
                corners[i] = transform.position + transform.rotation.Rotate(local);
            }
            // Arêtes : coins qui ne diffèrent que d'un bit (un seul axe).
            for (int i = 0; i < 8; ++i) {
                for (const int bit : {1, 2, 4}) {
                    if ((i & bit) == 0) {
                        Vector2f a;
                        Vector2f b;
                        if (projection.ProjectSegment(corners[i], corners[i | bit], a, b)) {
                            list.AddLine(a, b, color, 2.0f);
                        }
                    }
                }
            }
        }

        // Point du repère de l'entité (échelle comprise) dans l'espace relatif à la caméra.
        Vector3d ToView(const RelativeTransform& transform, const Math::Vector3f& local) {
            const Vector3d scaled{local.x * transform.scale.x, local.y * transform.scale.y, local.z * transform.scale.z};
            return transform.position + transform.rotation.Rotate(scaled);
        }

        void DrawLocalLine(UI::DrawList& list, const ScreenProjection& projection, const RelativeTransform& transform,
                           const Math::Vector3f& a, const Math::Vector3f& b, Math::LinearColor color) {
            Vector2f screenA;
            Vector2f screenB;
            if (projection.ProjectSegment(ToView(transform, a), ToView(transform, b), screenA, screenB)) {
                list.AddLine(screenA, screenB, color, 1.5f);
            }
        }

        // Cercle (ou arc de first à last, en radians) de centre center dans le plan des axes u et v.
        void DrawLocalArc(UI::DrawList& list, const ScreenProjection& projection, const RelativeTransform& transform,
                          const Math::Vector3f& center, const Math::Vector3f& u, const Math::Vector3f& v, float first,
                          float last, Math::LinearColor color) {
            constexpr int Segments = 32;
            Math::Vector3f previous = center + u * std::cos(first) + v * std::sin(first);
            for (int i = 1; i <= Segments; ++i) {
                const float angle = first + (last - first) * static_cast<float>(i) / Segments;
                const Math::Vector3f next = center + u * std::cos(angle) + v * std::sin(angle);
                DrawLocalLine(list, projection, transform, previous, next, color);
                previous = next;
            }
        }

        // Capsule debout (axe y) : cylindre de demi-hauteur halfCylinder, extrémités de rayon radius.
        void DrawCapsule(UI::DrawList& list, const ScreenProjection& projection, const RelativeTransform& transform,
                         const Math::Vector3f& center, float radius, float halfCylinder, Math::LinearColor color) {
            constexpr float Pi = std::numbers::pi_v<float>;
            const Math::Vector3f top = center + Math::Vector3f{0.0f, halfCylinder, 0.0f};
            const Math::Vector3f bottom = center - Math::Vector3f{0.0f, halfCylinder, 0.0f};
            const Math::Vector3f x{radius, 0.0f, 0.0f};
            const Math::Vector3f y{0.0f, radius, 0.0f};
            const Math::Vector3f z{0.0f, 0.0f, radius};
            DrawLocalArc(list, projection, transform, top, x, z, 0.0f, 2.0f * Pi, color);
            DrawLocalArc(list, projection, transform, bottom, x, z, 0.0f, 2.0f * Pi, color);
            for (const Math::Vector3f& side : {x, -x, z, -z}) {
                DrawLocalLine(list, projection, transform, top + side, bottom + side, color);
            }
            DrawLocalArc(list, projection, transform, top, x, y, 0.0f, Pi, color);
            DrawLocalArc(list, projection, transform, top, z, y, 0.0f, Pi, color);
            DrawLocalArc(list, projection, transform, bottom, x, y, Pi, 2.0f * Pi, color);
            DrawLocalArc(list, projection, transform, bottom, z, y, Pi, 2.0f * Pi, color);
        }

        // Forme de collision (et capsule de personnage) de l'entité, en fil de fer.
        void DrawColliderEdges(UI::DrawList& list, const ScreenProjection& projection, const Scene& scene,
                               const RelativeTransform& transform, Math::LinearColor color) {
            if (const auto* character = scene.TryGet<CharacterComponent>(transform.entity)) {
                const float radius = character->radius;
                const float halfCylinder = std::max(character->height * 0.5f - radius, 0.0f);
                DrawCapsule(list, projection, transform, {0.0f, halfCylinder + radius, 0.0f}, radius, halfCylinder, color);
                return;
            }
            const auto* collider = scene.TryGet<ColliderComponent>(transform.entity);
            if (!collider) {
                return;
            }
            switch (collider->shape) {
                case ColliderShape::Box: {
                    const Math::Vector3f half = collider->size * 0.5f;
                    DrawBoxEdges(list, projection, transform, {collider->center - half, collider->center + half}, color);
                    break;
                }
                case ColliderShape::Sphere: {
                    const float r = collider->radius;
                    const Math::Vector3f c = collider->center;
                    constexpr float Turn = 2.0f * std::numbers::pi_v<float>;
                    DrawLocalArc(list, projection, transform, c, {r, 0, 0}, {0, r, 0}, 0.0f, Turn, color);
                    DrawLocalArc(list, projection, transform, c, {r, 0, 0}, {0, 0, r}, 0.0f, Turn, color);
                    DrawLocalArc(list, projection, transform, c, {0, r, 0}, {0, 0, r}, 0.0f, Turn, color);
                    break;
                }
                case ColliderShape::Capsule:
                    DrawCapsule(list, projection, transform, collider->center, collider->radius,
                                std::max(collider->height * 0.5f - collider->radius, 0.0f), color);
                    break;
                case ColliderShape::Mesh:
                    break; // des milliers de triangles : le contour orange du modèle suffit
            }
        }
    }

    void SceneViewport::UpdateScreenDrag(Engine& engine, Entity selected, const UI::Rect& view) {
        Scene& scene = engine.GetScene();
        const std::optional<ScreenUi::Offset> offset = selected == NullEntity ? std::nullopt : ScreenUi::FindOffset(scene, selected);
        if (!offset || scene.GetId(selected) != m_screenDrag.entity) {
            m_screenDrag.active = false; // élément supprimé, composant retiré ou sélection changée ailleurs
            return;
        }
        const Input& input = engine.GetWindow().GetInput();
        float x = m_screenDrag.startOffsetX;
        float y = m_screenDrag.startOffsetY;
        if (input.WasKeyPressed(Key::Escape) && !engine.GetUi().WantsKeyboard()) {
            m_screenDrag.active = false; // annulé : retour au point de départ
        } else {
            // Pixels de la vue ramenés en pixels de référence ; décalage arrondi, comme dans l'inspecteur.
            const float scale = ScreenUi::GetScale(view.min, view.max);
            const Vector2f moved = input.GetMousePosition() - m_screenDrag.startMouse;
            x = std::round(x + moved.x / scale);
            y = std::round(y + moved.y / scale);
            if (!input.IsMouseButtonDown(MouseButton::Left)) {
                m_screenDrag.active = false;
            }
        }
        if (x != *offset->x || y != *offset->y) {
            *offset->x = x;
            *offset->y = y;
            m_modified = true;
        }
    }

    // W, E, R : déplacer, tourner, mettre à l'échelle (par la lettre de la touche, comme Ctrl+Z). Pas pendant une
    // saisie, un raccourci Ctrl ou le vol libre (ZQSD).
    void SceneViewport::HandleShortcuts(Engine& engine) {
        const Input& input = engine.GetWindow().GetInput();
        if (engine.GetUi().WantsKeyboard() || input.IsControlDown() || engine.GetCameraController().IsActive()) {
            return;
        }
        if (input.WasLetterPressed('W')) {
            m_mode = GizmoMode::Move;
        } else if (input.WasLetterPressed('E')) {
            m_mode = GizmoMode::Rotate;
        } else if (input.WasLetterPressed('R')) {
            m_mode = GizmoMode::Scale;
        } else if (input.WasLetterPressed('G')) {
            m_grid = !m_grid;
        }
    }

    // F : aller voir l'objet sélectionné (mêmes conditions que W, E, R ; pas en mode Jouer, où F fait s'asseoir). Une planète ou un soleil peuvent être à des
    // millions de km : sans cela, impossible de les rejoindre en vol libre.
    bool SceneViewport::WantsFocus(Engine& engine) const {
        const Input& input = engine.GetWindow().GetInput();
        return engine.GetGameState() == GameState::Stopped && !engine.GetUi().WantsKeyboard() && !input.IsControlDown()
            && !engine.GetCameraController().IsActive() && input.WasLetterPressed('F');
    }

    void SceneViewport::FocusOn(Engine& engine, const Scene& scene, Entity entity) {
        // Recul selon la taille : une planète en entier, un vaisseau en entier, sinon quelques mètres.
        double distance = 8.0;
        if (const auto* planet = scene.TryGet<PlanetComponent>(entity)) {
            distance = 3.0 * static_cast<double>(planet->radius);
        } else if (scene.TryGet<SunComponent>(entity)) {
            distance = 1.0e9; // son disque garde la même taille apparente : seulement ne pas être dessus
        } else if (scene.TryGet<ShipComponent>(entity)) {
            distance = 32.0;
        }
        Camera& camera = engine.GetCamera();
        Math::WorldPosition position = scene.GetWorldPosition(entity);
        position += Vector3d(camera.GetForward()) * -distance;
        camera.position = position;
    }

    namespace {
        // Rectangle du bouton index de la barre : les boutons d'un groupe se touchent, les groupes sont espacés.
        UI::Rect ToolbarRect(const UI::Rect& view, int index) {
            float x = 0.0f;
            for (int i = 0; i < index; ++i) {
                x += (i >= FirstSnapButton && i < GroundButton && (i - FirstSnapButton) % 2 == 1 ? StepButtonWidth
                                                                                                 : ToolbarButtonSize) + 2.0f;
                if (i + 1 == GridButton || i + 1 == FirstSnapButton || i + 1 == GroundButton) {
                    x += ToolbarGroupGap;
                }
            }
            const bool step = index >= FirstSnapButton && index < GroundButton && (index - FirstSnapButton) % 2 == 1;
            const Vector2f min = view.min + ToolbarMargin + Vector2f{x, 0.0f};
            return {min, min + Vector2f{step ? StepButtonWidth : ToolbarButtonSize, ToolbarButtonSize}};
        }

        // Ligne du pas `step` dans la liste ouverte sous le bouton de pas du mode `mode`.
        UI::Rect StepRowRect(const UI::Rect& view, int mode, int step) {
            const UI::Rect button = ToolbarRect(view, FirstSnapButton + 2 * mode + 1);
            const Vector2f min{button.min.x, button.max.y + 6.0f + static_cast<float>(step) * StepRowHeight};
            return {min, min + Vector2f{StepButtonWidth, StepRowHeight}};
        }

        bool Contains(const UI::Rect& rect, Vector2f point) {
            return point.x >= rect.min.x && point.x < rect.max.x && point.y >= rect.min.y && point.y < rect.max.y;
        }
    }

    bool SceneViewport::UpdateToolbar(Engine& engine, const UI::Rect& view, bool mouseInView) {
        const Input& input = engine.GetWindow().GetInput();
        const Vector2f mouse = input.GetMousePosition();
        const bool clicked = input.WasMouseButtonPressed(MouseButton::Left);
        m_hoveredButton = -1;
        m_hoveredStep = -1;
        if (m_openSnapList >= 0) {
            // Liste des pas ouverte : un clic sur un pas le choisit, ailleurs il la ferme (et ne fait rien d'autre).
            const int count = static_cast<int>(SnapSteps[m_openSnapList].size());
            for (int i = 0; mouseInView && i < count; ++i) {
                if (Contains(StepRowRect(view, m_openSnapList, i), mouse)) {
                    m_hoveredStep = i;
                }
            }
            if (clicked || input.WasKeyPressed(Key::Escape)) {
                if (m_hoveredStep >= 0) {
                    m_snaps[m_openSnapList] = {true, m_hoveredStep};
                }
                m_openSnapList = -1;
                return clicked;
            }
            return false;
        }
        for (int i = 0; mouseInView && i < ToolbarButtonCount; ++i) {
            if (Contains(ToolbarRect(view, i), mouse)) {
                m_hoveredButton = i;
            }
        }
        if (m_hoveredButton < 0 || !clicked) {
            return false;
        }
        if (m_hoveredButton == GridButton) {
            m_grid = !m_grid;
        } else if (m_hoveredButton == GroundButton) {
            m_dropToGround = !m_dropToGround;
        } else if (m_hoveredButton >= FirstSnapButton) {
            const int mode = (m_hoveredButton - FirstSnapButton) / 2;
            if ((m_hoveredButton - FirstSnapButton) % 2 == 0) {
                m_snaps[mode].enabled = !m_snaps[mode].enabled;
            } else {
                m_openSnapList = mode;
            }
        } else {
            m_mode = ToolbarButtons[m_hoveredButton].mode;
        }
        return true;
    }

    void SceneViewport::DrawToolbar(Engine& engine, const UI::Rect& view) {
        UI::DrawList& list = engine.GetRenderer().GetOverlay();
        const UI::Style& style = engine.GetUi().GetStyle();
        list.SetClipRect(view.min, view.max);
        const Vector2f inset{3.0f, 3.0f};
        Math::LinearColor back = style.panelBackground;
        back.a = 0.85f;
        // Chaque groupe dans une barre arrondie, posée sur la vue ; ce qui est actif en couleur de sélection.
        const std::pair<int, int> groups[] = {{0, 2}, {GridButton, GridButton}, {FirstSnapButton, GroundButton - 1},
                                              {GroundButton, GroundButton}};
        for (const auto& [first, last] : groups) {
            const Vector2f min = ToolbarRect(view, first).min - inset;
            const Vector2f max = ToolbarRect(view, last).max + inset;
            list.AddShadow(min, max, style.shadow, style.panelRounding, 8.0f);
            list.AddRoundedRect(min, max, back, style.panelRounding);
        }
        const float iconInset = std::round(0.5f * (ToolbarButtonSize - ToolbarIconSize));
        for (int i = 0; i < ToolbarButtonCount; ++i) {
            const UI::Rect rect = ToolbarRect(view, i);
            const int snap = i >= FirstSnapButton && i < GroundButton ? (i - FirstSnapButton) / 2 : -1;
            const bool stepButton = snap >= 0 && (i - FirstSnapButton) % 2 == 1;
            bool current = false;
            UI::Icon icon = UI::Icon::None;
            if (i == GridButton) {
                current = m_grid;
                icon = UI::Icon::Grid;
            } else if (i == GroundButton) {
                current = m_dropToGround;
                icon = UI::Icon::DropToGround;
            } else if (snap >= 0) {
                current = !stepButton && m_snaps[snap].enabled;
                icon = snap == 0 ? UI::Icon::Grid : snap == 1 ? UI::Icon::Rotate : UI::Icon::Scale;
            } else {
                current = ToolbarButtons[i].mode == m_mode;
                icon = ToolbarButtons[i].icon;
            }
            if (current || i == m_hoveredButton || (stepButton && snap == m_openSnapList)) {
                list.AddRoundedRect(rect.min, rect.max, current ? style.selection : style.buttonHovered, style.frameRounding);
            }
            if (stepButton) {
                // Le pas choisi, en clair ; grisé quand l'aimantation de ce mode est coupée.
                const char* label = SnapSteps[snap][static_cast<std::size_t>(m_snaps[snap].step)].label;
                const Vector2f size = list.MeasureText(label, ToolbarTextSize);
                list.AddText({std::round(0.5f * (rect.min.x + rect.max.x - size.x)), std::round(0.5f * (rect.min.y + rect.max.y - size.y))},
                             label, ToolbarTextSize, m_snaps[snap].enabled ? style.text : style.textDisabled);
            } else {
                UI::DrawIcon(list, icon, rect.min + Vector2f{iconInset, iconInset}, ToolbarIconSize);
            }
        }
        const UI::Rect first = ToolbarRect(view, 0);
        const UI::Rect last = ToolbarRect(view, ToolbarButtonCount - 1);
        if (m_openSnapList >= 0) {
            // Liste des pas sous son bouton, le pas en cours en couleur de sélection.
            const std::span<const SnapStep> steps = SnapSteps[m_openSnapList];
            const UI::Rect top = StepRowRect(view, m_openSnapList, 0);
            const UI::Rect bottom = StepRowRect(view, m_openSnapList, static_cast<int>(steps.size()) - 1);
            list.AddShadow(top.min - inset, bottom.max + inset, style.shadow, style.panelRounding, 8.0f);
            list.AddRoundedRect(top.min - inset, bottom.max + inset, back, style.panelRounding);
            for (int i = 0; i < static_cast<int>(steps.size()); ++i) {
                const UI::Rect row = StepRowRect(view, m_openSnapList, i);
                if (i == m_snaps[m_openSnapList].step || i == m_hoveredStep) {
                    list.AddRoundedRect(row.min, row.max, i == m_snaps[m_openSnapList].step ? style.selection : style.buttonHovered,
                                        style.frameRounding);
                }
                const Vector2f size = list.MeasureText(steps[static_cast<std::size_t>(i)].label, ToolbarTextSize);
                list.AddText({row.min.x + 8.0f, std::round(0.5f * (row.min.y + row.max.y - size.y))},
                             steps[static_cast<std::size_t>(i)].label, ToolbarTextSize, style.text);
            }
        } else if (m_hoveredButton >= 0) {
            // Nom et raccourci du bouton survolé, à droite de la barre.
            const char* label = nullptr;
            if (m_hoveredButton == GridButton) {
                label = m_grid ? "Cacher la grille (G)" : "Afficher la grille (G)";
            } else if (m_hoveredButton == GroundButton) {
                label = m_dropToGround ? "Ne plus poser au sol (Fin : poser la sélection)"
                                       : "Poser au sol (Fin : poser la sélection)";
            } else if (m_hoveredButton >= FirstSnapButton) {
                const int snap = (m_hoveredButton - FirstSnapButton) / 2;
                label = (m_hoveredButton - FirstSnapButton) % 2 == 1 ? StepLabels[snap]
                                                                     : SnapLabels[snap][m_snaps[snap].enabled ? 1 : 0];
            } else {
                label = ToolbarButtons[m_hoveredButton].label;
            }
            const Vector2f padding{8.0f, 4.0f};
            const Vector2f size = list.MeasureText(label, ToolbarTextSize) + padding * 2.0f;
            const Vector2f min{last.max.x + inset.x + 6.0f, std::round(0.5f * (first.min.y + first.max.y - size.y))};
            list.AddRoundedRect(min, min + size, back, style.frameRounding);
            list.AddText(min + padding, label, ToolbarTextSize, style.text);
        }
        list.ResetClipRect();
    }

    bool SceneViewport::IsSnapping(Engine& engine, GizmoMode mode) const {
        return m_snaps[static_cast<std::size_t>(mode)].enabled != engine.GetWindow().GetInput().IsControlDown();
    }

    double SceneViewport::GetSnapStep(GizmoMode mode) const {
        const Snap& snap = m_snaps[static_cast<std::size_t>(mode)];
        return SnapSteps[static_cast<std::size_t>(mode)][static_cast<std::size_t>(snap.step)].value;
    }

    void SceneViewport::DropToGround(Engine& engine, Entity selected, const RelativeTransform& selectedTransform,
                                     const RelativeTransform* parentTransform) {
        if (!PrepareGround(engine, selected, engine.GetCamera().position, m_transforms, selectedTransform.position, m_ground)) {
            return;
        }
        const std::optional<double> height = FindGround(m_ground, selectedTransform.position);
        if (!height || *height == selectedTransform.position.y) {
            return;
        }
        // Descente dans le monde, ramenée dans l'espace du parent (comme un déplacement au gizmo).
        Vector3d move{0.0, *height - selectedTransform.position.y, 0.0};
        if (parentTransform) {
            const Vector3d scale(parentTransform->scale);
            const Vector3d rotated = parentTransform->rotation.Conjugate().Rotate(move);
            move = {scale.x != 0.0 ? rotated.x / scale.x : 0.0, scale.y != 0.0 ? rotated.y / scale.y : 0.0,
                    scale.z != 0.0 ? rotated.z / scale.z : 0.0};
        }
        engine.GetScene().Get<TransformComponent>(selected).position += move;
        m_modified = true;
    }

    void SceneViewport::UpdateDrag(Engine& engine, Entity selected, RelativeTransform& selectedTransform,
                                   const RelativeTransform* parentTransform, const Ray& ray) {
        Scene& scene = engine.GetScene();
        const Input& input = engine.GetWindow().GetInput();
        TransformComponent& local = scene.Get<TransformComponent>(selected);
        const auto apply = [&](const Vector3d& position, const Math::Quaternionf& rotation, const Math::Vector3f& scale) {
            if (position != local.position || !(rotation == local.rotation) || scale != local.scale) {
                local.position = position;
                local.rotation = rotation;
                local.scale = scale;
                m_modified = true;
            }
        };
        if (input.WasKeyPressed(Key::Escape) && !engine.GetUi().WantsKeyboard()) {
            // Annulé : retour à l'état de départ.
            apply(m_drag.startLocalPosition, m_drag.startLocalRotation, m_drag.startLocalScale);
            m_drag.axis = -1;
            return;
        }
        // Origine du gizmo au départ, vue depuis la caméra actuelle.
        const Vector3d startPoint = m_drag.startPoint + Math::Delta(engine.GetCamera().position, m_drag.startCamera);
        const Vector2f mouse = input.GetMousePosition();
        switch (m_drag.mode) {
            case GizmoMode::Move: {
                // Le point de l'axe saisi suit le point de l'axe le plus proche de la souris.
                const Vector3d axis = Axes[m_drag.axis];
                Vector3d move{};
                if (const std::optional<double> t = ClosestPointOnLine(ray, startPoint, axis)) {
                    move = axis * (*t - m_drag.startParameter);
                }
                if (IsSnapping(engine, GizmoMode::Move)) {
                    // Sur la grille du monde : la coordonnée de l'origine le long de l'axe, multiple du pas. Le
                    // secteur (1e9 m) en est un multiple : seul le décalage dans le secteur de la caméra compte.
                    const double step = GetSnapStep(GizmoMode::Move);
                    Vector3d at = Vector3d(engine.GetCamera().position.offset) + startPoint + move;
                    const double world = Component(at, m_drag.axis);
                    Component(move, m_drag.axis) += std::round(world / step) * step - world;
                }
                if (m_drag.ground) {
                    // À l'horizontale, posé sur ce qui est dessous (boîtes relevées au départ, relatives à startCamera).
                    if (const std::optional<double> height = FindGround(m_ground, m_drag.startPoint + move)) {
                        move.y = *height - m_drag.startPoint.y;
                    }
                }
                // Déplacement dans le monde ramené dans l'espace du parent (sa rotation et son échelle).
                Vector3d localMove = move;
                if (parentTransform) {
                    const Vector3d scale(parentTransform->scale);
                    const Vector3d rotated = parentTransform->rotation.Conjugate().Rotate(move);
                    localMove = {scale.x != 0.0 ? rotated.x / scale.x : 0.0, scale.y != 0.0 ? rotated.y / scale.y : 0.0,
                                 scale.z != 0.0 ? rotated.z / scale.z : 0.0};
                }
                apply(m_drag.startLocalPosition + localMove, local.rotation, local.scale);
                selectedTransform.position = startPoint + move; // pour dessiner le gizmo sans décalage d'une frame
                break;
            }
            case GizmoMode::Rotate: {
                // Glisser le long de l'anneau (sa tangente au point saisi) : 0,5° par pixel, sans limite de tours.
                // Plus lent et plus régulier que de suivre l'angle de la souris autour du centre, trop vif près de lui.
                const Vector2f moved = mouse - m_drag.startMouse;
                const float turnedOnScreen = (moved.x * m_drag.tangent.x + moved.y * m_drag.tangent.y) * RadiansPerPixel;
                // Vu depuis la pointe de l'axe, un angle positif tourne dans le sens inverse des aiguilles d'une
                // montre ; à l'écran (y vers le bas), c'est un angle de souris qui diminue.
                const Vector3d axis = Axes[m_drag.axis];
                const bool facing = Math::Dot(axis, -startPoint) > 0.0;
                double turned = facing ? -turnedOnScreen : turnedOnScreen;
                if (IsSnapping(engine, GizmoMode::Rotate)) {
                    const double step = GetSnapStep(GizmoMode::Rotate) * std::numbers::pi / 180.0;
                    turned = std::round(turned / step) * step;
                }
                m_drag.applied = static_cast<float>(turned);
                // Rotation autour de l'axe du monde, ramenée dans l'espace du parent : local = P⁻¹ R P L.
                const Math::Quaternionf world = Math::Quaternionf::FromAxisAngle(Math::Vector3f(axis), static_cast<float>(turned));
                const Math::Quaternionf& parent = m_drag.parentRotation;
                apply(local.position, Math::Normalize(parent.Conjugate() * world * parent * m_drag.startLocalRotation),
                      local.scale);
                selectedTransform.rotation = Math::Normalize(world * m_drag.startRotation);
                break;
            }
            case GizmoMode::Scale: {
                Math::Vector3f scale = m_drag.startLocalScale;
                if (m_drag.axis == 3) {
                    // Carré du centre : vers la droite ou le haut, plus grand ; les trois axes ensemble.
                    const float pixels = (mouse.x - m_drag.startMouse.x) - (mouse.y - m_drag.startMouse.y);
                    scale = scale * std::exp(pixels / UniformScalePixels);
                } else {
                    // Axe de l'objet : le point saisi suit la souris le long de l'axe, l'échelle dans la même proportion.
                    const Vector3d axis = m_drag.startRotation.Rotate(Axes[m_drag.axis]);
                    if (const std::optional<double> t = ClosestPointOnLine(ray, startPoint, axis)) {
                        Component(scale, m_drag.axis) *= static_cast<float>(*t / m_drag.startParameter);
                    }
                }
                if (IsSnapping(engine, GizmoMode::Scale)) {
                    // Les axes changés, chacun sur un multiple du pas, jamais moins d'un pas.
                    const float step = static_cast<float>(GetSnapStep(GizmoMode::Scale));
                    for (int axis = 0; axis < 3; ++axis) {
                        if (m_drag.axis == 3 || axis == m_drag.axis) {
                            Component(scale, axis) = std::max(step, std::round(Component(scale, axis) / step) * step);
                        }
                    }
                }
                for (int axis = 0; axis < 3; ++axis) {
                    Component(scale, axis) = std::clamp(Component(scale, axis), MinScale, MaxScale);
                }
                // Échelle dans le monde : celle du parent fois la locale ; mise à jour pour le contour de cette frame.
                const Math::Vector3f parentScale = parentTransform ? parentTransform->scale : Math::Vector3f{1.0f, 1.0f, 1.0f};
                selectedTransform.scale = {parentScale.x * scale.x, parentScale.y * scale.y, parentScale.z * scale.z};
                apply(local.position, local.rotation, scale);
                break;
            }
        }
        if (!input.IsMouseButtonDown(MouseButton::Left)) {
            m_drag.axis = -1;
            if (m_drag.mode == GizmoMode::Move) {
                SnapToMount(engine, selected);
            }
        }
    }

    void SceneViewport::SnapToMount(Engine& engine, Entity part) {
        Scene& scene = engine.GetScene();
        const MountRule* rule = engine.GetEditorExtensions().FindMountRule(scene, part);
        const Entity mount = rule ? Mounts::FindNearby(scene, *rule, part) : NullEntity;
        if (mount == NullEntity) {
            return;
        }
        // Lâchée sans le vouloir près d'un support qui la refuse : un mot dans la console, pas une fenêtre.
        if (const std::string refusal = rule->refusal(scene, part, mount); !refusal.empty()) {
            Log::Warning("« {} » non fixée sur « {} » : {}", scene.Get<NameComponent>(part).name,
                         scene.Get<NameComponent>(mount).name, refusal);
            return;
        }
        if (Mounts::Mount(scene, part, mount)) {
            m_modified = true; // même geste que le déplacement : un seul Annuler
        }
    }

    void SceneViewport::Update(Engine& engine, SceneEditor& sceneEditor, const UI::Rect& view, bool clean) {
        UI::Context& ui = engine.GetUi();
        const Input& input = engine.GetWindow().GetInput();
        Scene& scene = engine.GetScene();
        const Camera& camera = engine.GetCamera();
        const Vector2f size = view.GetSize();
        // La grille sert à placer les objets : pas en mode Jouer, où la vue montre le jeu tel quel.
        engine.GetRenderer().SetGridVisible(m_grid && !clean && engine.GetGameState() == GameState::Stopped);
        if (size.x < 1.0f || size.y < 1.0f) {
            m_drag.axis = -1;
            m_screenDrag.active = false;
            m_screenRects.clear();
            return; // vue écrasée par les panneaux
        }
        if (engine.GetGameState() != GameState::Stopped) {
            // Mode Jouer : la vue montre le jeu tel quel, sans sélection ni gizmo ; le clic appartient au jeu.
            m_drag.axis = -1;
            m_screenDrag.active = false;
            m_hoveredAxis = -1;
            m_screenRects.clear();
            engine.SetHudView(view.min, view.max); // infos de vol, manche de la souris, missions : dans la vue
            ScreenUi::Draw(scene, engine.GetRenderer().GetOverlay(), view.min, view.max, engine.GetScreenUiOptions());
            return;
        }
        if (clean) {
            // Un glissement en cours est lâché tel quel (pas d'annulation : l'objet reste où la souris l'a mis).
            m_drag.axis = -1;
            m_screenDrag.active = false;
            m_hoveredAxis = -1;
            m_openSnapList = -1;
            m_screenRects.clear();
            // Textes et images de la scène comme dans le jeu, sans les cadres des éléments vides ; les interfaces
            // (.fluxui) restent à l'éditeur d'interfaces et au mode Jouer, comme dans la vue normale.
            ScreenUi::DrawOptions options = engine.GetScreenUiOptions();
            options.interfaces = {};
            ScreenUi::Draw(scene, engine.GetRenderer().GetOverlay(), view.min, view.max, options);
            return;
        }

        const ScreenProjection projection(camera, view.min, view.max);
        const Vector2f mouse = input.GetMousePosition();
        const Ray ray = projection.GetRay(mouse);
        scene.ComputeRelativeTransforms(camera.position, m_transforms);
        // Lumières et sons 3D : invisibles en eux-mêmes, une ampoule ou un haut-parleur à l'écran les montre et se
        // clique (un son posé sur un objet visible se sélectionne avec lui).
        m_lightIcons.clear();
        for (const RelativeTransform& transform : m_transforms) {
            UI::Icon icon = UI::Icon::None;
            if (scene.TryGet<LightComponent>(transform.entity)) {
                icon = UI::Icon::Light;
            } else if (const auto* sound = scene.TryGet<SoundComponent>(transform.entity);
                       sound && sound->spatial && !engine.GetMeshBounds(transform.entity)) {
                icon = UI::Icon::Sound;
            }
            if (icon != UI::Icon::None) {
                if (const std::optional<Vector2f> point = projection.ToScreen(transform.position)) {
                    m_lightIcons.push_back({transform.entity, *point, icon});
                }
            }
        }
        const auto findTransform = [&](Entity entity) -> RelativeTransform* {
            const auto found = std::ranges::find(m_transforms, entity, &RelativeTransform::entity);
            return found == m_transforms.end() ? nullptr : &*found;
        };
        const Entity selected = sceneEditor.GetSelection() ? scene.FindById(sceneEditor.GetSelection()) : NullEntity;
        RelativeTransform* selectedTransform = selected == NullEntity ? nullptr : findTransform(selected);
        // Un élément à l'écran n'est pas dans le monde : pas de gizmo, il se glisse directement.
        const bool selectedIsScreen = selected != NullEntity && ScreenUi::IsScreenElement(scene, selected);

        if (m_screenDrag.active) {
            UpdateScreenDrag(engine, selected, view);
        }

        const RelativeTransform* parentTransform = nullptr;
        if (selected != NullEntity) {
            if (const Entity parent = scene.GetParent(selected); parent != NullEntity) {
                parentTransform = findTransform(parent);
            }
        }
        if (m_drag.axis >= 0) {
            if (!selectedTransform || scene.GetId(selected) != m_drag.entity) {
                m_drag.axis = -1; // entité supprimée ou sélection changée ailleurs
            } else {
                UpdateDrag(engine, selected, *selectedTransform, parentTransform, ray);
            }
        }

        // La souris est à la vue : pas de panneau survolé ni de widget en main, pas de vol libre en cours.
        const bool mouseInView = mouse.x >= view.min.x && mouse.x < view.max.x && mouse.y >= view.min.y
                              && mouse.y < view.max.y && !ui.WantsMouse() && !engine.GetWindow().IsCursorLocked()
                              && !engine.GetCameraController().IsActive();
        if (m_drag.axis < 0) {
            HandleShortcuts(engine);
            if (selected != NullEntity && !selectedIsScreen && WantsFocus(engine)) {
                FocusOn(engine, scene, selected);
            }
            // Fin : poser la sélection au sol, comme dans Unreal (mêmes conditions que F), bouton enfoncé ou non.
            if (selectedTransform && !selectedIsScreen && !ui.WantsKeyboard() && !input.IsControlDown()
                && !engine.GetCameraController().IsActive() && input.WasKeyPressed(Key::End)) {
                DropToGround(engine, selected, *selectedTransform, parentTransform);
            }
        }
        const bool toolbarClicked = m_drag.axis < 0 && !m_screenDrag.active && UpdateToolbar(engine, view, mouseInView);

        // Poignées du gizmo à l'écran, selon le mode : flèches (déplacement, axes du monde), axes de l'objet
        // (échelle) ou anneaux (rotation, axes du monde).
        const bool showGizmo = selectedTransform && !selectedIsScreen;
        const std::optional<std::array<Arrow, 3>> arrows =
            showGizmo && m_mode != GizmoMode::Rotate
                ? ProjectGizmo(projection, selectedTransform->position,
                               m_mode == GizmoMode::Scale ? selectedTransform->rotation : Math::Quaternionf{})
                : std::nullopt;
        const std::optional<Vector2f> center = showGizmo ? projection.ToScreen(selectedTransform->position) : std::nullopt;
        std::array<Ring, 3> rings{};
        if (showGizmo && m_mode == GizmoMode::Rotate && center) {
            rings = ProjectRings(projection, selectedTransform->position);
        }

        if (m_drag.axis < 0 && !m_screenDrag.active && !toolbarClicked) {
            m_hoveredAxis = -1;
            if (mouseInView && center) {
                float closest = GrabPixels;
                if (m_mode == GizmoMode::Rotate) {
                    for (int axis = 0; axis < 3; ++axis) {
                        if (const float distance = DistanceToRing(mouse, rings[axis]); distance < closest) {
                            closest = distance;
                            m_hoveredAxis = axis;
                        }
                    }
                } else if (m_mode == GizmoMode::Scale && IsInSquare(mouse, *center, CenterHalf)) {
                    m_hoveredAxis = 3; // le centre passe avant les axes qui en partent
                } else if (arrows) {
                    for (int axis = 0; axis < 3; ++axis) {
                        const Arrow& arrow = (*arrows)[axis];
                        if (arrow.visible) {
                            const float distance = DistanceToSegment(mouse, arrow.start, arrow.tip);
                            if (distance < closest) {
                                closest = distance;
                                m_hoveredAxis = axis;
                            }
                        }
                    }
                }
            }
            if (mouseInView && input.WasMouseButtonPressed(MouseButton::Left)) {
                bool grabbed = false;
                if (m_hoveredAxis >= 0) {
                    const TransformComponent& local = scene.Get<TransformComponent>(selected);
                    Drag drag;
                    drag.axis = m_hoveredAxis;
                    drag.mode = m_mode;
                    drag.entity = scene.GetId(selected);
                    drag.startLocalPosition = local.position;
                    drag.startLocalRotation = local.rotation;
                    drag.startLocalScale = local.scale;
                    drag.startRotation = selectedTransform->rotation;
                    drag.parentRotation = parentTransform ? parentTransform->rotation : Math::Quaternionf{};
                    drag.startPoint = selectedTransform->position;
                    drag.startCamera = camera.position;
                    drag.startMouse = mouse;
                    // Glissé à l'horizontale (x ou z), l'objet suit le sol ; le long de y, il monte ou descend librement.
                    drag.ground = m_dropToGround && m_mode == GizmoMode::Move && (m_hoveredAxis == 0 || m_hoveredAxis == 2)
                               && PrepareGround(engine, selected, camera.position, m_transforms, selectedTransform->position, m_ground);
                    grabbed = true;
                    if (m_mode == GizmoMode::Rotate) {
                        // Tangente à l'anneau au point saisi, dans le sens où l'angle de la souris autour du centre
                        // augmente ; repli vers la droite si la souris est sur le centre.
                        const Vector2f radius = mouse - *center;
                        const float length = Length(radius);
                        drag.tangent = length > 1.0f ? Vector2f{-radius.y, radius.x} * (1.0f / length) : Vector2f{1.0f, 0.0f};
                    } else if (m_hoveredAxis < 3) {
                        const Vector3d axis = m_mode == GizmoMode::Scale ? selectedTransform->rotation.Rotate(Axes[m_hoveredAxis])
                                                                         : Axes[m_hoveredAxis];
                        const std::optional<double> t = ClosestPointOnLine(ray, selectedTransform->position, axis);
                        // Échelle : le point saisi sert de référence (facteur = distance actuelle / distance saisie).
                        grabbed = t && (m_mode == GizmoMode::Move || std::abs(*t) > 1.0e-9);
                        drag.startParameter = t.value_or(0.0);
                    }
                    if (grabbed) {
                        m_drag = drag;
                    }
                }
                // Élément à l'écran sous la souris (le dernier dessiné est au-dessus) : il passe avant les objets 3D
                // qu'il recouvre.
                const auto item = std::ranges::find_if(m_screenRects.rbegin(), m_screenRects.rend(), [&](const auto& rect) {
                    return scene.IsValid(rect.entity) && mouse.x >= rect.min.x && mouse.x < rect.max.x
                        && mouse.y >= rect.min.y && mouse.y < rect.max.y;
                });
                if (grabbed) {
                    // La poignée est saisie : ni sélection, ni élément à l'écran.
                } else if (item != m_screenRects.rend()
                           && (ScreenUi::IsScreenElement(scene, item->entity) || scene.TryGet<WorldLabelComponent>(item->entity))) {
                    // Une étiquette flottante sélectionne son objet, déplacé ensuite par le gizmo (FindOffset : rien).
                    sceneEditor.Select(scene, item->entity);
                    // Une image étirée ou qui couvre l'écran se sélectionne mais ne se déplace pas.
                    if (const std::optional<ScreenUi::Offset> offset = ScreenUi::FindOffset(scene, item->entity)) {
                        m_screenDrag = {true, scene.GetId(item->entity), *offset->x, *offset->y, mouse};
                    }
                } else if (const auto icon = std::ranges::find_if(m_lightIcons.rbegin(), m_lightIcons.rend(), [&](const auto& light) {
                               return std::abs(mouse.x - light.center.x) <= 0.5f * LightIconSize
                                   && std::abs(mouse.y - light.center.y) <= 0.5f * LightIconSize;
                           });
                           icon != m_lightIcons.rend()) {
                    sceneEditor.Select(scene, icon->entity);
                } else {
                    // Clic dans le vide : désélectionne.
                    sceneEditor.Select(scene, SelectableOf(scene, PickEntity(m_transforms, ray, [&engine](Entity entity) {
                                                               return engine.GetMeshBounds(entity);
                                                           })));
                }
            }
        }

        // Dessin, sous les panneaux (l'interface est ajoutée à l'overlay après) et découpé à la vue :
        // les textes et images de la scène comme dans le jeu, puis la sélection par-dessus. Les interfaces (.fluxui)
        // ne sont pas dessinées ici : elles couvriraient la scène ; on les voit dans leur éditeur et en mode Jouer.
        UI::DrawList& list = engine.GetRenderer().GetOverlay();
        m_screenRects.clear();
        ScreenUi::DrawOptions screenOptions = engine.GetScreenUiOptions();
        screenOptions.interfaces = {};
        screenOptions.rects = &m_screenRects;
        screenOptions.placeholders = true;
        ScreenUi::Draw(scene, list, view.min, view.max, screenOptions);
        list.SetClipRect(view.min, view.max);
        for (const LightIcon& icon : m_lightIcons) {
            const Vector2f half{0.5f * LightIconSize, 0.5f * LightIconSize};
            if (icon.entity == selected) {
                list.AddRectOutline(icon.center - half - Vector2f{2.0f, 2.0f}, icon.center + half + Vector2f{2.0f, 2.0f},
                                    Math::LinearColor::FromSrgb8(255, 165, 40), 2.0f);
            }
            UI::DrawIcon(list, icon.icon, icon.center - half, LightIconSize);
        }
        list.ResetClipRect();
        DrawToolbar(engine, view);
        if (!selectedTransform) {
            return;
        }
        list.SetClipRect(view.min, view.max);
        if (const auto* light = scene.TryGet<LightComponent>(selected)) {
            DrawLightRange(list, projection, *selectedTransform, *light, Math::LinearColor::FromSrgb8(250, 214, 90));
        }
        if (const auto* sound = scene.TryGet<SoundComponent>(selected); sound && sound->spatial) {
            // Portée du son : plein volume dans la petite sphère, silence hors de la grande.
            const Math::LinearColor color = Math::LinearColor::FromSrgb8(120, 200, 230);
            for (const double radius : {static_cast<double>(sound->minDistance), static_cast<double>(sound->maxDistance)}) {
                if (radius > 0.0) {
                    DrawCircle(list, projection, selectedTransform->position, Axes[0], Axes[2], radius, color);
                }
            }
        }
        if (selectedIsScreen) {
            // Le dernier rectangle de l'entité : son texte s'il y en a un (dessiné après l'image).
            const auto rect = std::ranges::find(m_screenRects.rbegin(), m_screenRects.rend(), selected, &ScreenUi::ItemRect::entity);
            if (rect != m_screenRects.rend()) {
                const Vector2f margin{4.0f, 2.0f};
                list.AddRectOutline(rect->min - margin, rect->max + margin, Math::LinearColor::FromSrgb8(255, 165, 40), 2.0f);
            }
        }
        const Math::LinearColor selectionColor = Math::LinearColor::FromSrgb8(255, 165, 40);
        if (const auto* thruster = scene.TryGet<ThrusterComponent>(selected)) {
            // Place de la flamme à pleine poussée : du fond de la tuyère à ce qui en dépasse, la sortie à l'origine.
            const float diameter = std::sqrt(thruster->width * thruster->height);
            const Math::Box3f flame{{-0.5f * thruster->width, -0.5f * thruster->height, -thruster->depth * diameter},
                                    {0.5f * thruster->width, 0.5f * thruster->height, thruster->reach * diameter}};
            DrawBoxEdges(list, projection, *selectedTransform, flame, Math::LinearColor::FromSrgb8(120, 200, 255));
        }
        if (const auto* decal = scene.TryGet<DecalComponent>(selected)) {
            // Boîte de la décalcomanie : l'image se pose le long de son z, sur ce qui la traverse.
            DrawBoxEdges(list, projection, *selectedTransform, {decal->size * -0.5f, decal->size * 0.5f},
                         Math::LinearColor::FromSrgb8(120, 200, 255));
        }
        if (const std::optional<Math::Box3f> box = engine.GetMeshBounds(selected)) {
            DrawBoxEdges(list, projection, *selectedTransform, *box, selectionColor);
        } else if (scene.TryGet<ShipComponent>(selected)) {
            // Vaisseau : sans maillage à lui, le contour de ses pièces (celles qu'un clic sélectionne avec lui).
            for (const RelativeTransform& transform : m_transforms) {
                if (scene.GetShip(transform.entity) == selected && SelectableOf(scene, transform.entity) == selected) {
                    if (const std::optional<Math::Box3f> part = engine.GetMeshBounds(transform.entity)) {
                        DrawBoxEdges(list, projection, transform, *part, selectionColor);
                    }
                }
            }
        }
        // La collision en vert, par-dessus : on voit si elle épouse l'objet.
        DrawColliderEdges(list, projection, scene, *selectedTransform, Math::LinearColor::FromSrgb8(80, 220, 120));
        if (center) {
            const UI::Style& style = ui.GetStyle();
            const Math::LinearColor colors[3] = {style.axisX, style.axisY, style.axisZ};
            const Math::LinearColor highlight = Math::LinearColor::FromSrgb8(255, 220, 60);
            const Math::LinearColor white = Math::LinearColor::FromSrgb8(235, 235, 235);
            const int active = m_drag.axis >= 0 ? m_drag.axis : m_hoveredAxis;
            // Pendant un glissement, seule la poignée saisie reste.
            const auto shown = [&](int axis) { return m_drag.axis < 0 || axis == m_drag.axis; };
            if (m_mode == GizmoMode::Rotate) {
                for (int axis = 0; axis < 3; ++axis) {
                    if (shown(axis)) {
                        const Math::LinearColor color = axis == active ? highlight : colors[axis];
                        for (int i = 0; i < rings[axis].count; ++i) {
                            list.AddLine(rings[axis].segments[i].first, rings[axis].segments[i].second, color, 2.5f);
                        }
                    }
                }
                if (m_drag.axis >= 0) {
                    // Angle tourné, près de la souris, et le rayon du centre vers elle.
                    list.AddLine(*center, mouse, highlight, 1.0f);
                    const double degrees = m_drag.applied * 180.0 / std::numbers::pi;
                    list.AddText(mouse + Vector2f{16.0f, 8.0f}, std::to_string(static_cast<int>(std::lround(degrees))) + "°",
                                 ToolbarTextSize, white);
                }
            } else if (arrows) {
                for (int axis = 0; axis < 3; ++axis) {
                    const Arrow& arrow = (*arrows)[axis];
                    if (!arrow.visible || !shown(axis)) {
                        continue;
                    }
                    const Math::LinearColor color = axis == active ? highlight : colors[axis];
                    list.AddLine(arrow.start, arrow.end, color, 3.0f);
                    if (m_mode == GizmoMode::Move) {
                        list.AddTriangle(arrow.tip, arrow.end + arrow.normal, arrow.end - arrow.normal, color);
                    } else {
                        const Vector2f half{ScaleBoxHalf, ScaleBoxHalf};
                        list.AddRect(arrow.end - half, arrow.end + half, color);
                    }
                }
            }
            if (m_mode == GizmoMode::Scale && shown(3)) {
                const Vector2f half{CenterHalf, CenterHalf};
                list.AddRectOutline(*center - half, *center + half, active == 3 ? highlight : white, 2.0f);
            } else {
                list.AddRect(*center - Vector2f{3.0f, 3.0f}, *center + Vector2f{3.0f, 3.0f}, white);
            }
        }
        list.ResetClipRect();
    }
}
