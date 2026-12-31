#pragma once

#include "Flux/Graphics/Sky.hpp"
#include "Flux/Math/Color.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Renderer/EnvironmentRenderer.hpp"
#include "Renderer/Exposure.hpp"
#include "Planetology/AtmosphereGpu.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <map>
#include <optional>
#include <vector>

namespace Flux {
    struct Camera;
    class JobSystem;

    // Ce que le ciel donne à l'éclairage des maillages (MeshRenderer) pour une image.
    struct SkyLighting
    {
        Math::Vector3f toSun;       // unitaire
        Math::Vector3f sunColor;    // couleur x intensité
        float sunRadius = 0.0f;     // rayon apparent du disque du soleil (radians) : largeur de la pénombre des ombres
        float ambient = 1.0f;       // multiplie les textures de l'environnement (lumière ambiante et reflets)
        // Multiplie la lumière écrite dans l'image de la scène (pré-exposition : Radiance dans shaders/Mesh.slang).
        float preExposure = 1.0f;
        // Occlusion ambiante du ciel de la scène (SkyComponent::occlusionRadius et suivants ; sans ciel, leurs valeurs
        // par défaut).
        float occlusionRadius = 2.0f;
        float occlusionIntensity = 1.0f;
        float occlusionFalloff = 0.6f;
        // Ombres de contact (SkyComponent::contactShadowLength et contactShadowThickness).
        float contactShadowLength = 0.3f;
        float contactShadowThickness = 0.05f;
        // D'où l'environnement tire sa lumière (EnvironmentRenderer::Prepare).
        EnvironmentSource environmentSource;
        // Textures de l'environnement, remplies par le Renderer (EnvironmentRenderer) : reflets et leur nombre de
        // niveaux de mip, lumière diffuse.
        const RHI::Texture* environment = nullptr;
        const RHI::Texture* irradiance = nullptr;
        const RHI::Sampler* environmentSampler = nullptr;
        std::uint32_t environmentMips = 1;
        // Atmosphère de la planète la plus proche (aucune : mie[3] à 0).
        Planetology::AtmosphereGpu atmosphere;
        // Table de l'air entre la caméra et ce qu'elle voit (shaders/Atmosphere.slang), remplie par BakeTables quand la caméra
        // est dans l'air (atmosphere.scale[1]) ; jamais nulles.
        const RHI::Texture* airRayleigh = nullptr;
        const RHI::Texture* airMie = nullptr;
        const RHI::Sampler* airSampler = nullptr;
        // Diffusion multiple de cet air (Planetology::ComputeAtmosphereMultiple), lue avec airSampler ; jamais nulle.
        const RHI::Texture* atmosphereMultiple = nullptr;
    };

    // Ciel de la scène (SkyComponent) : le fond, dessiné après les opaques là où rien ne l'a été, et de quoi en tirer
    // la lumière ambiante et les reflets (SkyLighting::environmentSource). Sans SkyComponent : pas de fond (la couleur
    // d'effacement), un dégradé gris pour la lumière ambiante et le soleil par défaut, l'éclairage d'avant le ciel.
    // Près d'une planète à atmosphère (PlanetComponent), le fond montre aussi son air : ciel bleu vu du sol, halo vu de
    // l'espace (même sans SkyComponent, sur un fond noir).
    class SkyRenderer {
        public:
        // `motionFormat` : seconde cible de la passe de la scène (PostRenderer::MotionFormat), laissée telle quelle ;
        // `sunFormat` : sa troisième avec le ray tracing (MeshRenderer::SunFormat), laissée à 0, sinon Undefined.
        static std::expected<std::unique_ptr<SkyRenderer>, std::string> Create(RHI::Device& device, RHI::Format colorFormat,
                                                                                RHI::Format motionFormat, RHI::Format depthFormat,
                                                                                RHI::Format sunFormat = RHI::Format::Undefined);

        // Après Device::BeginFrame : les ressources de l'image frameIndex sont libres. `viewportHeight` en pixels.
        // Pas de décalage d'un sous-pixel (TemporalView::jitter), contrairement au reste de la scène : les étoiles, d'un
        // pixel, étalées par l'anticrénelage sur ceux d'à côté, pâliraient ; le fond, lui, est déjà lisse.
        // `preExposure` : multiplie la lumière écrite dans l'image de la scène (Radiance dans shaders/Mesh.slang).
        SkyLighting Prepare(const Scene& scene, const Camera& camera, float aspect, float viewportHeight,
                            const std::filesystem::path& assetsDirectory, float preExposure, std::uint32_t frameIndex);
        // Fils pour la table de la diffusion multiple (quand l'air change) ; nul : tout sur le fil qui prépare.
        void SetJobSystem(JobSystem* jobs) { m_jobs = jobs; }
        // Réglages de l'exposition du Ciel de la scène ; sans Ciel, exposition fixe de 1. Lus avant Prepare : la
        // pré-exposition de l'image en dépend.
        static FLUX_API Exposure::Settings GetExposureSettings(const Scene& scene, const Camera& camera); // exporté pour ExposureTests
        // Part de l'espace là où est la caméra : 1 hors de l'air de toute planète, 0 au sol d'une planète qui en a.
        static float GetSpaceWeight(const Scene& scene, const Camera& camera);
        // Réglages de l'œil de l'Intérieur où se trouve la caméra : `weight` 1 dans sa boîte, fondu dehors sur son
        // `fade`, 0 au-delà ; `compensation` déjà multipliée par `weight`.
        struct InteriorExposure
        {
            float weight = 0.0f;
            float compensation = 0.0f; // stops
            float minEv100 = 0.0f;
            float maxEv100 = 0.0f;
        };
        static FLUX_API InteriorExposure GetInteriorExposure(const Scene& scene, const Camera& camera); // exporté pour ExposureTests
        // Tables de l'air à remplir à cette image : caméra dans l'air d'une planète, ou jamais remplies (les shaders
        // les déclarent, elles doivent être lisibles).
        bool TablesPending() const { return m_tablesWanted || !m_tablesFilled; }
        // Hors de toute passe et avant la passe principale, quand TablesPending ; les quatre tables déjà cibles.
        void BakeTables(RHI::CommandList& commands, std::uint32_t frameIndex);
        // Caméra sous la mer (OceanSurface::GetUnderwaterFrame) : le fond prend la couleur de l'eau.
        void SetUnderwater(std::uint32_t frameIndex, const std::array<std::array<float, 4>, 3>& underwater);
        // Nébuleuse du ciel généré à recalculer (nouveau ciel, réglage changé), demandée par Prepare.
        bool BackgroundPending() const { return m_bakePending; }
        // Hors de toute passe et avant la passe principale, quand BackgroundPending ; GetBackground déjà cible.
        void BakeBackground(RHI::CommandList& commands, std::uint32_t frameIndex);
        // Textures que les passes ci-dessus écrivent et que la scène lit (le graphe de rendu en pose les barrières).
        const RHI::Texture& GetBackground() const { return *m_background; }
        const RHI::Texture& GetSkyRayleigh() const { return *m_skyRayleigh; }
        const RHI::Texture& GetSkyMie() const { return *m_skyMie; }
        const RHI::Texture& GetAirRayleigh() const { return *m_airRayleigh; }
        const RHI::Texture& GetAirMie() const { return *m_airMie; }
        // Dans la passe de la scène, après les opaques et avant les transparents : le fond puis le soleil.
        void Draw(RHI::CommandList& commands, std::uint32_t frameIndex) const;

        private:
        // Image panoramique chargée, gardée jusqu'à la fermeture.
        struct Panorama
        {
            std::unique_ptr<RHI::Texture> texture; // nul : fichier illisible
        };

        explicit SkyRenderer(RHI::Device& device) : m_device(device) {}
        const Panorama& LoadPanorama(const std::filesystem::path& path);

        // Atmosphère de la planète la plus proche de la caméra, et sa lumière ambiante (refaite quand elle change).
        Planetology::AtmosphereGpu PrepareAtmosphere(const Scene& scene, const Camera& camera, const Math::Vector3f& sunColor);

        RHI::Device& m_device;
        std::optional<Planetology::AtmosphereParameters> m_ambientParameters;
        Math::Vector3f m_ambientSunColor;
        std::array<Math::Vector3f, Planetology::AtmosphereAmbientSize> m_ambientTable{};
        // Diffusion multiple de l'air m_ambientParameters (une texture noire avant la première atmosphère), refaite avec
        // la lumière ambiante quand l'air change ; l'ancienne rendue par Device::Retire.
        Planetology::AtmosphereMultipleTable m_multipleTable{};
        std::unique_ptr<RHI::Texture> m_multiple;
        std::optional<Planetology::AtmosphereParameters> m_multipleParameters;
        std::array<const RHI::Texture*, RHI::FramesInFlight> m_boundMultiple{};
        JobSystem* m_jobs = nullptr;
        std::unique_ptr<RHI::Pipeline> m_pipeline;
        std::unique_ptr<RHI::Pipeline> m_sunPipeline; // shaders/Sun.slang, après le fond
        std::unique_ptr<RHI::BindGroupLayout> m_layout;
        std::unique_ptr<RHI::Sampler> m_panoramaSampler;
        std::unique_ptr<RHI::Sampler> m_cubeSampler;
        std::unique_ptr<RHI::Texture> m_black; // à la place du panorama pour le ciel généré
        // Une par image en vol : les données du shader, le groupe et le panorama lié.
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_buffers;
        std::array<std::unique_ptr<RHI::BindGroup>, RHI::FramesInFlight> m_groups;
        std::array<const RHI::Texture*, RHI::FramesInFlight> m_boundPanorama{};
        bool m_visible = false; // un SkyComponent dans la scène : le fond est dessiné

        // Fond du ciel généré (nébuleuse, bande galactique), calculé par le GPU dans m_background pour les réglages
        // m_bakedParameters ; refait quand ils changent, au plus tous les MinRebuildInterval (réglage qu'on glisse).
        // Jamais lu avant d'être calculé : m_blackCube à sa place.
        std::unique_ptr<RHI::Pipeline> m_bakePipeline;
        std::unique_ptr<RHI::Texture> m_background;
        std::unique_ptr<RHI::Texture> m_blackCube;
        std::optional<SkyParameters> m_bakedParameters;
        bool m_bakePending = false;
        std::chrono::steady_clock::time_point m_lastBake;
        std::uint64_t m_backgroundRevision = 0; // EnvironmentSource::revision : un par nouveau calcul du fond
        std::array<const RHI::Texture*, RHI::FramesInFlight> m_boundBackground{};

        // Tables de l'air (shaders/Atmosphere.slang) : le ciel vu de la caméra et l'air jusqu'à ce qu'elle voit, deux
        // textures chacune. Une seule pour les deux images en vol : refaites en début d'image, lues dans la même image
        // (la barrière attend que l'image d'avant ait fini de les lire). Remplies au moins une fois avant d'être lues.
        std::unique_ptr<RHI::Pipeline> m_skyTablePipeline;
        std::unique_ptr<RHI::Pipeline> m_airTablePipeline;
        std::unique_ptr<RHI::Texture> m_skyRayleigh;
        std::unique_ptr<RHI::Texture> m_skyMie;
        std::unique_ptr<RHI::Texture> m_airRayleigh;
        std::unique_ptr<RHI::Texture> m_airMie;
        bool m_tablesWanted = false; // caméra dans l'air cette image
        bool m_tablesFilled = false;

        std::map<std::filesystem::path, Panorama> m_panoramas;
    };
}
