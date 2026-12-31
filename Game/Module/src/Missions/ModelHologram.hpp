#pragma once

#include <Flux/Graphics/Camera.hpp>
#include <Flux/Math/Box3.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components/Core.hpp>
#include <Flux/Scene/Scene.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <future>
#include <map>
#include <optional>
#include <string>

namespace Flux {
    class Engine;
}

namespace Game {
    // Portraits en hologramme des objets de la scène (donneur, station, ennemi) : chacun est photographié une fois, dans une
    // petite vue à part, puis teinté et gardé. Ainsi l'image suit toujours le vrai modèle, sans fichier de plus à refaire.
    // Coût : une vue de 384 pixels pendant une seconde environ par portrait, un à la fois ; rien ensuite.
    class ModelHolograms {
        public:
        enum class Framing : std::uint8_t {
            Whole, // le modèle entier, de trois quarts, sur fond transparent
            Face,  // tête et épaules d'un personnage, de face, sur fond sombre
        };

        ModelHolograms() = default;
        ~ModelHolograms();
        ModelHolograms(const ModelHolograms&) = delete;
        ModelHolograms& operator=(const ModelHolograms&) = delete;

        // À chaque image où il est montré : le portrait du modèle de l'entité (ou de son premier enfant qui en a un) ; nullopt
        // tant qu'il n'est pas prêt, ou sans modèle. Des objets au même modèle partagent le leur.
        std::optional<Flux::UI::TextureInfo> Get(Flux::Engine& engine, Flux::Entity entity, Framing framing);
        // À chaque image, après les Get et avant le rendu : avance le portrait en cours.
        void Update(Flux::Engine& engine);

        private:
        enum class Step : std::uint8_t { Idle, Bounds, Draw, Read };

        void Start(const Flux::Math::Box3f& bounds);
        void Finish(std::optional<Flux::ImageData> image);

        Step m_step = Step::Idle;
        // Portraits finis, par modèle et cadrage ; nullopt : en cours, ou impossible (pas redemandé).
        std::map<std::string, std::optional<Flux::UI::TextureInfo>> m_images;
        std::string m_key; // celui en cours
        Framing m_framing = Framing::Whole;
        float m_height = 1.8f; // du personnage
        std::future<std::expected<Flux::Math::Box3f, std::string>> m_bounds;
        Flux::Renderer* m_renderer = nullptr; // celui de la vue ; vit plus longtemps que les systèmes du jeu
        std::optional<Flux::Renderer::ViewId> m_view;
        Flux::Scene m_scene;
        Flux::Camera m_camera;
        int m_frames = 0;
        int m_settledFrames = 0;
        std::chrono::steady_clock::time_point m_idleSince;
    };

    // Teinte bleu-vert d'une photo : la clarté devient celle de l'hologramme, étirée pour que toute photo ressorte ; cutout :
    // le noir devient transparent. Modifie l'image.
    void TintHologram(Flux::ImageData& image, bool cutout);
}
