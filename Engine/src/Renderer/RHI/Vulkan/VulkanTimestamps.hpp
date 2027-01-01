#pragma once

#include "Flux/Renderer/RHI/RHITypes.hpp"
#include "Flux/Renderer/RHI/CommandList.hpp"
#include "Flux/Renderer/RHI/Device.hpp"
#include "Renderer/RHI/Vulkan/TimestampClock.hpp"
#include "Renderer/RHI/Vulkan/Vulkan.hpp"
#include "Renderer/RHI/Vulkan/VulkanDevice.hpp"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <span>

namespace Flux::Vk {
    // Cases d'heures écrites par une image (bit i : case i).
    using TimestampMask = std::bitset<RHI::MaxTimestamps>;

    // Heures du GPU (CommandList::WriteTimestamp) : une réserve de RHI::MaxTimestamps requêtes par image en vol,
    // relues quand le GPU a fini l'image. Facultatives : sans heures sur la file graphique, rien n'est noté.
    // À leur suite, le début et la fin de chaque morceau soumis et la fin des copies attendues, ramenés à l'horloge du
    // CPU (ReadTimeline) : de quoi dire pourquoi le GPU s'est arrêté.
    class Timestamps {
        public:
        explicit Timestamps(const Device& device);
        ~Timestamps();

        Timestamps(const Timestamps&) = delete;
        Timestamps& operator=(const Timestamps&) = delete;

        static constexpr std::uint32_t CopyQuery = RHI::MaxTimestamps + 2 * RHI::MaxSubmitParts;
        static constexpr std::uint32_t QueryCount = CopyQuery + 1;
        static constexpr std::uint32_t GetPartQuery(std::uint32_t part, bool end) { return RHI::MaxTimestamps + 2 * part + (end ? 1 : 0); }

        // VK_NULL_HANDLE : pas d'heures (le GPU ne les note pas sur cette file).
        VkQueryPool GetPool(std::uint32_t frame) const { return m_pools[frame]; }
        // Relit les cases écrites (bit i : case i) par l'image `frame`, que le GPU vient de finir : pas d'attente.
        void Read(std::uint32_t frame, const TimestampMask& written);
        // Millisecondes depuis la case 0 ; négatif pour une case non écrite.
        std::span<const double> Get() const { return {m_values.data(), m_count}; }

        // Case de la fin des copies, remise à zéro (le GPU a fini cette image) ; pool nul si la file de copie n'a pas d'heures.
        Transfer::CopyStamp BeginCopyStamp(std::uint32_t frame) const;
        // Morceaux `parts` de l'image `frame`, finie, à l'heure du CPU. timeline.count reste à 0 s'il en manque une, ou si
        // le pilote ne relie pas les deux horloges.
        void ReadTimeline(std::uint32_t frame, std::span<const Device::SubmitPart> parts, bool copiesStamped,
                          RHI::FrameTimeline& timeline);

        private:
        // Relie les deux horloges de temps en temps : elles dérivent de quelques millionièmes. Faux : pas (encore) reliées.
        bool Calibrate();

        const Device& m_owner;
        PFN_vkGetCalibratedTimestampsKHR m_getCalibrated = nullptr;
        TimestampClock m_clock;
        double m_clockError = -1.0;      // ms ; négatif : jamais reliées
        double m_lastCalibration = -1.0; // ms de steady_clock, essais ratés compris
        bool m_copyStamps = false;
        VkDevice m_device = VK_NULL_HANDLE;
        double m_period = 0.0; // nanosecondes par tic ; 0 : pas d'heures du GPU
        std::array<VkQueryPool, RHI::FramesInFlight> m_pools{};
        std::array<double, RHI::MaxTimestamps> m_values{};
        std::size_t m_count = 0;
    };
}
