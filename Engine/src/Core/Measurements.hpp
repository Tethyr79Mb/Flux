#pragma once

// Mesures du panneau Moteur enregistrées pendant quelques secondes, puis écrites dans un fichier texte lisible
// (Mesures/ à côté de l'exécutable) : moyenne, minimum et maximum de chaque valeur, et la répartition des durées
// d'image. Un relevé qu'on peut comparer d'une version à l'autre ou envoyer, au lieu de captures d'écran.

#include "Flux/Renderer/Renderer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Flux {
    class MeasureRecorder {
        public:
        // Temps du CPU d'une image (ms, négatif : inconnu), dans l'ordre du panneau.
        enum Cpu : std::size_t {
            Update, Game, Prepare, PrepareSky, PrepareEntities, PrepareGround, PrepareGroundVisit, PrepareGroundTiles, PrepareTrees, PrepareUploads, Record,
            WaitGpu, WaitImage, CpuCount
        };

        // Ce qui décrit le relevé, en tête du fichier.
        struct Context
        {
            std::string_view device;
            std::string camera;     // position et direction
            std::uint32_t width = 0;
            std::uint32_t height = 0;
            bool vsync = false;
            std::uint32_t swapchainImages = 0; // obtenues du pilote
            bool temporalAA = false;
            Upscaling upscaling = Upscaling::Native;
            Math::Vector2i renderSize; // scène dessinée à cette taille, puis agrandie par FSR
            GroundDetail groundDetail = DefaultGroundDetail;
            CloudQuality cloudQuality = DefaultCloudQuality;
            VegetationDistance vegetationDistance = DefaultVegetationDistance;
            ModelDetail modelDetail = DefaultModelDetail;
            AmbientOcclusionQuality ambientOcclusion = DefaultAmbientOcclusionQuality;
            ContactShadowQuality contactShadows = DefaultContactShadowQuality;
            bool occlusionCulling = false;  // « Objets cachés écartés »
            bool groundGeometryOnly = false; // « Sol et herbe sans pixels »
            bool lightShadowGround = true;   // « Sol allégé dans les ombres »
            std::uint32_t groundMeshThreads = 0; // 0 : sol par les sommets
            bool modelMeshShaders = false;       // modèles fixes en mesh shaders
            bool rayTracing = false;             // GPU qui a le ray tracing (structures construites)
            std::uint32_t asyncPasses = 0;       // jouées pendant le dessin (Renderer::SetAsyncCompute)
        };

        void Start(double seconds);
        bool IsRecording() const { return m_recording; }
        double GetRemainingSeconds() const { return m_recording ? std::max(m_duration - m_elapsed, 0.0) : 0.0; }
        // Une image : sa durée (ms), ses mesures et ses pas de simulation (négatif : jeu arrêté). Retourne true quand la
        // durée demandée est atteinte (Write).
        bool Add(double frameMilliseconds, const std::array<double, CpuCount>& cpu, const RenderTimings& render, int steps);
        // Écrit le relevé dans `directory` (créé au besoin) et arrête l'enregistrement : chemin du fichier.
        std::expected<std::filesystem::path, std::string> Write(const std::filesystem::path& directory, const Context& context);

        private:
        struct Stat
        {
            std::string name;
            int depth = 0; // retrait dans le fichier (étape d'une passe du GPU)
            double sum = 0.0;
            double min = 0.0;
            double max = 0.0;
            int count = 0;
            void Add(double value);
        };
        // Une des images les plus longues, avec sa répartition : ce qui a coûté pendant un à-coup, qu'une moyenne
        // noierait.
        struct Spike
        {
            double at = 0.0; // secondes depuis le début du relevé
            double frame = 0.0;
            std::array<double, CpuCount> cpu{};
            int steps = -1;
            std::uint32_t computedTiles = 0;
            std::uint32_t sownPlains = 0;
        };
        static constexpr std::size_t SpikeCount = 12;
        static constexpr std::size_t StepSlots = 6; // 0 à 4 pas, puis « 5 et plus »
        Stat& GpuStat(std::size_t index, const RenderPassTiming& pass);
        void KeepSpike(const Spike& spike);
        void Reset();

        bool m_recording = false;
        double m_duration = 0.0;
        double m_elapsed = 0.0;
        // Gardées une à une pour la médiane et les pires (réservées au départ : pas d'allocation en cours de route
        // sous 64k images).
        std::vector<double> m_frames;
        std::array<Stat, CpuCount> m_cpu;
        // Arrêts du GPU : total, une ligne par GpuIdleCause, dessin en attente des calculs.
        std::array<Stat, GpuIdleCauseCount + 2> m_idle;
        double m_idlePeriod = 0.0; // somme des GpuIdleTimes::period
        std::vector<Stat> m_gpu; // passes et étapes, dans l'ordre de l'image
        static constexpr std::size_t CounterCount = 30;
        std::array<Stat, CounterCount> m_counters;
        std::array<Spike, SpikeCount> m_spikes{}; // triées de la plus longue à la plus courte
        std::size_t m_spikeCount = 0;
        // Images selon leur nombre de pas de simulation : 0 ou 2 pas répétés à cadence stable trahissent un rythme
        // irrégulier que l'interpolation doit rattraper.
        std::array<int, StepSlots> m_steps{};
        // Écart moyen d'une image à la suivante : une cadence qui hésite sans pic se voit ici.
        double m_jitterSum = 0.0;
    };
}
