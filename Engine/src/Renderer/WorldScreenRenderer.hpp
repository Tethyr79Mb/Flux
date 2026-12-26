#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Vector2.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Flux/Scene/Components/Interface.hpp"
#include "Flux/UI/DrawList.hpp"
#include "Renderer/ModelCache.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>

namespace Flux {
    class OverlayRenderer;

    // Écrans posés dans la scène (WorldScreenComponent). Le moteur dessine l'interface de chaque écran dans sa liste
    // (BeginScreen), passée dans une texture à mips par le pipeline de l'overlay (une petite passe par écran). L'écran
    // lui-même est un rectangle envoyé comme un modèle fixe dont l'image émissive est cette texture : MeshRenderer le
    // dessine, l'éclaire (reflets sur sa vitre) et l'ombre comme les autres objets, avec son mouvement pour
    // l'anticrénelage. Seuls les écrans dans le champ sont redessinés ; les autres gardent leur dernière image.
    class FLUX_API WorldScreenRenderer { // exporté pour les tests (Tests/src/WorldScreenTests.cpp)
        public:
        // sRGB : les couleurs de l'interface sont encodées à l'écriture et relues en linéaire, comme les images.
        static constexpr RHI::Format Format = RHI::Format::RGBA8Srgb;
        // Lignes de pixels permises : en deçà, texte illisible ; au-delà, inutile pour un écran de cockpit.
        static constexpr std::int32_t MinResolution = 64;
        static constexpr std::int32_t MaxResolution = 2048;

        // Taille de la texture d'un écran : `resolution` lignes, colonnes selon ses proportions (bornées aux mêmes
        // limites).
        static Math::Vector2i GetPixelSize(const WorldScreenComponent& screen);
        // Rectangle de l'écran (une primitive, son image émissive en case 0), face vers +z, UV (0, 0) en haut à gauche.
        static ModelData BuildQuad(const WorldScreenComponent& screen);

        WorldScreenRenderer(ModelCache& models, const UI::Font& font) : m_models(models), m_font(font) {}
        ~WorldScreenRenderer();

        WorldScreenRenderer(const WorldScreenRenderer&) = delete;
        WorldScreenRenderer& operator=(const WorldScreenRenderer&) = delete;

        // Liste où dessiner l'interface de l'écran à cette image, en pixels de sa texture (GetPixelSize), vidée ;
        // nullptr quand l'écran n'était pas dans le champ à l'image précédente et que sa texture a déjà une image
        // (rien à calculer pour un écran qu'on ne voit pas).
        UI::DrawList* BeginScreen(Entity entity);
        // Rectangle de l'écran à dessiner (MeshRenderer), une fois sa texture remplie ; nullptr avant. Recrée
        // texture et rectangle quand le composant change.
        const GpuModel* Find(Entity entity, const WorldScreenComponent& screen);
        // L'écran est dans le champ de la caméra à cette image (MeshRenderer, après Find).
        void SetVisible(Entity entity);
        // Sommets des listes à dessiner envoyés au GPU (buffer de l'image frameIndex), après MeshRenderer::Prepare.
        bool Upload(std::uint32_t frameIndex);
        bool HasPending() const { return m_pendingCount > 0; }
        // Les listes dans leurs textures, puis leurs mips ; les textures finissent lues par les shaders. Hors d'une passe.
        void Draw(RHI::CommandList& commands, const OverlayRenderer& overlay, std::uint32_t frameIndex);
        // Après l'image : écrans des entités disparues (ni BeginScreen ni Find) rendus.
        void EndFrame();

        private:
        // Ce qui oblige à refaire texture et rectangle.
        struct Key
        {
            Math::Vector2i pixels;
            float width = 0.0f;
            float height = 0.0f;
            float luminance = 0.0f;
            float roughness = 0.0f;

            bool operator==(const Key&) const = default;
        };
        // Une texture et le rectangle qui la montre. Remplacés ensemble : la case de la table des images d'un modèle
        // dessiné ne change jamais (le GPU la lit peut-être encore).
        struct Version
        {
            Key key;
            std::unique_ptr<RHI::Texture> texture;
            GpuModel model;
            std::uint64_t ticket = 0; // envoi du rectangle
            bool drawn = false;       // la texture a reçu une image
        };
        struct Screen
        {
            std::unique_ptr<UI::DrawList> list;
            std::unique_ptr<Version> current; // dessiné par MeshRenderer
            std::unique_ptr<Version> next;    // réglages changés : remplace current une fois sa texture remplie
            bool filled = false;      // liste remplie à cette image
            bool visible = false;     // dans le champ à cette image
            bool wasVisible = false;  // à l'image précédente
            bool seen = false;        // demandé à cette image
            bool pending = false;     // à dessiner à cette image (Upload)
            std::optional<Key> failed; // réglages dont la création a échoué : pas réessayée à chaque image
            std::uint32_t firstVertex = 0;
        };

        // Version où dessiner la liste : la prochaine si elle existe.
        static Version* Target(Screen& screen) { return screen.next ? screen.next.get() : screen.current.get(); }
        std::unique_ptr<Version> Create(const WorldScreenComponent& screen, const Key& key);
        void Retire(std::unique_ptr<Version> version);

        ModelCache& m_models;
        const UI::Font& m_font;
        std::unordered_map<Entity, Screen> m_screens;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_buffers;
        std::uint32_t m_pendingCount = 0;
        std::uint32_t m_frameIndex = 0;
    };
}
