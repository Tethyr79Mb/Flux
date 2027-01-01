#include "Renderer/RHI/Vulkan/VulkanTimestamps.hpp"

#include <algorithm>
#include <chrono>

namespace Flux::Vk {
    namespace {
        double NowMilliseconds() {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    }

    Timestamps::Timestamps(const Device& device) : m_owner(device), m_device(device.GetHandle()), m_period(device.GetTimestampPeriod()) {
        if (m_period <= 0.0) {
            return;
        }
        m_getCalibrated = device.GetAdapter().GetCalibratedTimestamps();
        m_clock.period = m_period;
        m_clock.validBits = device.GetAdapter().GetTimestampBits(device.GetGraphicsQueueFamily());
        m_copyStamps = device.GetAdapter().GetTimestampBits(device.GetTransfer().GetFamily()) > 0;
        for (VkQueryPool& pool : m_pools) {
            VkQueryPoolCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = QueryCount;
            if (vkCreateQueryPool(m_device, &info, nullptr, &pool) != VK_SUCCESS) {
                pool = VK_NULL_HANDLE; // l'image se dessine sans
            }
        }
    }

    Timestamps::~Timestamps() {
        for (VkQueryPool pool : m_pools) {
            vkDestroyQueryPool(m_device, pool, nullptr);
        }
    }

    void Timestamps::Read(std::uint32_t frame, const TimestampMask& written) {
        m_count = 0;
        const VkQueryPool pool = m_pools[frame];
        if (pool == VK_NULL_HANDLE || written.none()) {
            return;
        }
        // Valeur et disponibilité par case ; le GPU a fini l'image (barrière attendue) : pas d'attente ici.
        std::array<std::uint64_t, 2 * RHI::MaxTimestamps> values{};
        const VkResult result = vkGetQueryPoolResults(m_device, pool, 0, RHI::MaxTimestamps, sizeof(values), values.data(),
                                                      2 * sizeof(std::uint64_t),
                                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (result != VK_SUCCESS && result != VK_NOT_READY) {
            return;
        }
        const bool firstReady = written[0] && values[1] != 0;
        for (std::uint32_t slot = 0; slot < RHI::MaxTimestamps; ++slot) {
            const bool ready = firstReady && written[slot] && values[2 * slot + 1] != 0;
            m_values[slot] = ready ? static_cast<double>(values[2 * slot] - values[0]) * m_period * 1.0e-6 : -1.0;
            if (ready) {
                m_count = slot + 1;
            }
        }
    }

    Transfer::CopyStamp Timestamps::BeginCopyStamp(std::uint32_t frame) const {
        Transfer::CopyStamp stamp;
        if (m_copyStamps && m_pools[frame] != VK_NULL_HANDLE) {
            stamp.pool = m_pools[frame];
            stamp.query = CopyQuery;
            vkResetQueryPool(m_device, stamp.pool, CopyQuery, 1);
        }
        return stamp;
    }

    bool Timestamps::Calibrate() {
        constexpr double Interval = 250.0;      // ms : la dérive d'ici là reste de quelques microsecondes
        constexpr double GoodError = 0.02;      // ms
        constexpr double AcceptedError = 0.2;   // ms : au-delà, l'ancienne mesure vaut mieux
        constexpr int Attempts = 3;             // le fil peut être interrompu entre les deux lectures
        const double now = NowMilliseconds();
        if (m_lastCalibration >= 0.0 && now - m_lastCalibration < Interval) {
            return m_clockError >= 0.0;
        }
        m_lastCalibration = now;
        std::array<VkCalibratedTimestampInfoKHR, 2> infos{};
        infos[0].sType = infos[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
        infos[0].timeDomain = VK_TIME_DOMAIN_DEVICE_KHR;
        infos[1].timeDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
        double best = AcceptedError;
        for (int attempt = 0; attempt < Attempts && best > GoodError; ++attempt) {
            std::array<std::uint64_t, 2> ticks{};
            std::uint64_t deviation = 0; // nanosecondes
            if (m_getCalibrated(m_device, 2, infos.data(), ticks.data(), &deviation) != VK_SUCCESS) {
                break;
            }
            // steady_clock n'a pas forcément la même origine que le compteur : les deux lus à la suite.
            LARGE_INTEGER counter{};
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            QueryPerformanceCounter(&counter);
            const double steady = NowMilliseconds();
            const double error = static_cast<double>(deviation) * 1.0e-6;
            if (error >= best) {
                continue;
            }
            best = error;
            const auto since = static_cast<double>(counter.QuadPart - static_cast<LONGLONG>(ticks[1]));
            m_clock.ticks = ticks[0];
            m_clock.milliseconds = steady - 1000.0 * since / static_cast<double>(frequency.QuadPart);
            m_clockError = error;
        }
        return m_clockError >= 0.0;
    }

    void Timestamps::ReadTimeline(std::uint32_t frame, std::span<const Device::SubmitPart> parts, bool copiesStamped,
                                  RHI::FrameTimeline& timeline) {
        timeline.count = 0;
        const VkQueryPool pool = m_pools[frame];
        const bool computeMissing = !m_owner.HasComputeTimestamps()
                                 && std::ranges::any_of(parts, [](const Device::SubmitPart& part) { return part.compute; });
        if (pool == VK_NULL_HANDLE || !m_getCalibrated || parts.empty() || parts.size() > RHI::MaxSubmitParts || computeMissing
            || !Calibrate()) {
            return;
        }
        std::array<std::uint64_t, 2 * 2 * RHI::MaxSubmitParts> values{}; // heure et disponibilité
        const auto count = static_cast<std::uint32_t>(2 * parts.size());
        constexpr VkQueryResultFlags Flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
        if (vkGetQueryPoolResults(m_device, pool, GetPartQuery(0, false), count, sizeof(values), values.data(),
                                  2 * sizeof(std::uint64_t), Flags) != VK_SUCCESS) {
            return; // VK_NOT_READY compris : il en manque une
        }
        for (std::size_t p = 0; p < parts.size(); ++p) {
            timeline.spans[p] = {parts[p].compute, m_clock.ToMilliseconds(values[4 * p]), m_clock.ToMilliseconds(values[4 * p + 2])};
        }
        timeline.count = static_cast<std::uint32_t>(parts.size());
        timeline.clockError = m_clockError;
        std::array<std::uint64_t, 2> copies{};
        if (copiesStamped
            && vkGetQueryPoolResults(m_device, pool, CopyQuery, 1, sizeof(copies), copies.data(), sizeof(copies), Flags) == VK_SUCCESS) {
            timeline.copiesEnd = m_clock.ToMilliseconds(copies[0]);
        }
    }
}
