#include "Renderer/RHI/Vulkan/VulkanRhiDevice.hpp"

#include "Flux/Core/Log.hpp"
#include "Renderer/RHI/Vulkan/VulkanRhiBuffer.hpp"
#include "Renderer/RHI/Vulkan/VulkanTypes.hpp"

#include <array>
#include <chrono>
#include <utility>

// RhiDevice, partie images : soumissions, swapchain, envois asynchrones et libérations différées. La création des
// ressources est dans VulkanRhiDevice.cpp.
namespace Flux::Vk {
    void RhiDevice::ReleaseStaging(std::unique_ptr<RHI::StagingBuffer> staging) {
        // Sans fenêtre, les copies sont déjà finies (envois attendus) : rendue tout de suite.
        if (staging && m_swapchain) {
            m_device->GetTransfer().KeepUntilCopied(static_cast<RhiStagingBuffer&>(*staging).Take());
        }
    }

    void RhiDevice::BeginAsyncUploads() {
        // Sans fenêtre, chaque envoi est attendu tout de suite : rien à différer.
        m_asyncUploads = m_swapchain != nullptr;
        if (m_asyncUploads) {
            m_device->GetTransfer().BeginAsync();
        }
    }

    std::uint64_t RhiDevice::EndAsyncUploads() {
        if (!std::exchange(m_asyncUploads, false)) {
            return 0;
        }
        return m_device->GetTransfer().EndAsync();
    }

    bool RhiDevice::IsUploadReady(std::uint64_t ticket) const {
        return m_device->GetTransfer().IsReady(ticket);
    }

    void RhiDevice::Retire(std::move_only_function<void()> release) {
        if (!m_swapchain) {
            // Sans fenêtre, chaque soumission est attendue : le GPU ne se sert plus de rien.
            release();
            return;
        }
        m_retired.push_back({m_device->GetTransfer().GetMarks(), std::move(release)});
    }

    void RhiDevice::RunRetired(bool all) {
        const Vk::Transfer& transfer = m_device->GetTransfer();
        // Dans l'ordre : les marques ne font que croître. Retirée avant l'appel, qui peut en ajouter.
        while (!m_retired.empty() && (all || transfer.IsDone(m_retired.front().marks))) {
            std::move_only_function<void()> release = std::move(m_retired.front().release);
            m_retired.pop_front();
            release();
        }
    }

    void RhiDevice::ResolveRetired() {
        const std::uint64_t submitted = m_device->GetGraphicsQueue().GetSubmitted();
        for (auto retired = m_retired.rbegin();
             retired != m_retired.rend() && retired->marks.graphics == Vk::Transfer::NextSubmission; ++retired) {
            retired->marks.graphics = submitted;
        }
    }

    void RhiDevice::WaitIdle() {
        m_device->WaitIdle();
        RunRetired(true);
    }

    bool RhiDevice::Submit(const std::function<void(RHI::CommandList&)>& record) {
        // Le lot de Submit est libre : la soumission précédente a été attendue.
        const CommandTarget first = m_submitBatch->Begin();
        if (first.buffer == VK_NULL_HANDLE) {
            return false;
        }
        m_submitList.Begin(first, VK_NULL_HANDLE, VK_NULL_HANDLE, {}, VK_NULL_HANDLE, *m_submitBatch);
        record(m_submitList);
        const bool recorded = m_submitBatch->End(m_submitList);
        const bool submitted = m_device->SubmitAndWait(m_submitBatch->GetParts(), recorded);
        RunRetired(false);
        return submitted;
    }

    bool RhiDevice::ResizeSwapchain(const RHI::SwapchainDesc& swapchain) {
        if (!m_swapchain) {
            return false;
        }
        const VkExtent2D current = m_swapchain->GetExtent();
        // La taille se compare à celle obtenue (le pilote peut l'ajuster), le reste à ce qui a été demandé.
        RHI::SwapchainDesc obtained = m_swapchainDesc;
        obtained.extent = {current.width, current.height};
        if (swapchain == obtained) {
            return true;
        }
        m_swapchainDesc = swapchain;
        return RecreateSwapchain();
    }

    bool RhiDevice::RecreateSwapchain() {
        m_device->WaitIdle();
        const RHI::SwapchainDesc& desc = m_swapchainDesc;
        return m_swapchain->Recreate({desc.extent.width, desc.extent.height}, desc.vsync, desc.images);
    }

    RHI::Extent RhiDevice::GetSwapchainExtent() const {
        if (!m_swapchain) {
            return {};
        }
        const VkExtent2D extent = m_swapchain->GetExtent();
        return {extent.width, extent.height};
    }

    RHI::Format RhiDevice::GetSwapchainFormat() const {
        return m_swapchain ? FromVulkan(m_swapchain->GetFormat()) : RHI::Format::Undefined;
    }

    RHI::PresentMode RhiDevice::GetPresentMode() const {
        if (!m_swapchain) {
            return RHI::PresentMode::Other;
        }
        return FromVulkan(m_swapchain->GetPresentMode());
    }

    RHI::FrameStatus RhiDevice::BeginFrame() {
        if (!m_swapchain) {
            return RHI::FrameStatus::Error; // sans fenêtre : Submit seulement
        }
        using Clock = std::chrono::steady_clock;
        const auto milliseconds = [](Clock::duration duration) { return std::chrono::duration<double, std::milli>(duration).count(); };
        const Clock::time_point waitStart = Clock::now();
        if (!m_crash->Check(m_frames->Wait(m_frameIndex), "vkWaitSemaphores")) {
            return RHI::FrameStatus::Error;
        }
        const Clock::time_point acquireStart = Clock::now();
        m_waitTimes.frame = milliseconds(acquireStart - waitStart);
        FinishTimeline();
        RHI::FrameTimeline& timeline = m_timelines[m_frameIndex].timeline;
        timeline.begin = milliseconds(waitStart.time_since_epoch());
        timeline.waitEnd = milliseconds(acquireStart.time_since_epoch());
        if (m_pendingCapture && m_pendingCapture->frameIndex == m_frameIndex) {
            ReadCapture();
        }
        m_timestamps->Read(m_frameIndex, m_writtenTimestamps[m_frameIndex]);
        m_device->GetTransfer().Collect();
        RunRetired(false);

        const Frames::Frame& frame = m_frames->Get(m_frameIndex);
        timeline.acquireBegin = milliseconds(Clock::now().time_since_epoch());
        const VkResult acquire = m_swapchain->Acquire(frame.imageAvailable, m_imageIndex);
        const Clock::time_point acquireEnd = Clock::now();
        timeline.acquireEnd = milliseconds(acquireEnd.time_since_epoch());
        m_waitTimes.acquire = milliseconds(acquireEnd - acquireStart);
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
            return RecreateSwapchain() ? RHI::FrameStatus::Skip : RHI::FrameStatus::Error; // on retentera à l'image suivante
        }
        if (!m_crash->Check(acquire, "vkAcquireNextImageKHR")) {
            return RHI::FrameStatus::Error;
        }

        CommandBatch& batch = *m_batches[m_frameIndex];
        const CommandTarget first = batch.Begin(m_timestamps->GetPool(m_frameIndex));
        if (first.buffer == VK_NULL_HANDLE) {
            return RHI::FrameStatus::Error;
        }
        m_commandList.Begin(first, m_swapchain->GetImage(m_imageIndex), m_swapchain->GetImageView(m_imageIndex),
                            m_swapchain->GetExtent(), m_timestamps->GetPool(m_frameIndex), batch);
        m_crash->BeginFrame(m_frameIndex, m_commandList);
        return RHI::FrameStatus::Ready;
    }

    void RhiDevice::FinishTimeline() {
        PendingTimeline& pending = m_timelines[m_frameIndex];
        m_finishedTimeline = pending.timeline;
        m_finishedTimeline.count = 0;
        if (pending.submitted) { // non : image sautée, ses heures sont celles d'avant
            m_timestamps->ReadTimeline(m_frameIndex, m_batches[m_frameIndex]->GetParts(), pending.copiesStamped, m_finishedTimeline);
        }
        pending = {};
    }

    bool RhiDevice::EndFrame() {
        const Frames::Frame& frame = m_frames->Get(m_frameIndex);
        m_commandList.EndStep();
        if (m_captureRequested && !m_pendingCapture) {
            // Un buffer le temps d'une capture : rare (outil), pas la peine de le garder.
            m_captureRequested = false;
            const VkExtent2D extent = m_swapchain->GetExtent();
            auto buffer = Buffer::Create(m_device->GetAllocator(), VkDeviceSize{extent.width} * extent.height * 4,
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT, Buffer::Memory::Readback);
            if (buffer) {
                m_commandList.CopyImageToReadback(buffer->GetHandle());
                m_pendingCapture.emplace(PendingCapture{std::move(*buffer), m_frameIndex, extent, m_swapchain->GetFormat()});
            } else {
                Log::Error("capture d'écran : {}", buffer.error());
            }
        }
        m_commandList.TransitionToPresent();
        CommandBatch& batch = *m_batches[m_frameIndex];
        if (!batch.End(m_commandList)) {
            return false;
        }
        m_writtenTimestamps[m_frameIndex] = batch.GetWrittenTimestamps(m_commandList);

        VkSemaphoreSubmitInfo waitInfo{};
        waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        waitInfo.semaphore = frame.imageAvailable;
        waitInfo.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

        // Le timeline de la file graphique est signalé en plus par Queue::Submit (attente de cette image en vol).
        VkSemaphoreSubmitInfo renderFinished{};
        renderFinished.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        renderFinished.semaphore = m_swapchain->GetRenderFinishedSemaphore(m_imageIndex);
        renderFinished.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

        // Image de la swapchain attendue avant tout le reste, rendue par le dernier morceau.
        PendingTimeline& pending = m_timelines[m_frameIndex];
        pending.timeline.otherWork = m_device->GetGraphicsQueue().GetSubmitted() != m_lastFrameSubmission;
        Transfer::CopyStamp copies = m_timestamps->BeginCopyStamp(m_frameIndex);
        if (!m_crash->Check(m_device->Submit(batch.GetParts(), {&waitInfo, 1}, {&renderFinished, 1}, &copies), "vkQueueSubmit2")) {
            return false;
        }
        m_lastFrameSubmission = m_device->GetGraphicsQueue().GetSubmitted();
        pending.timeline.serial = ++m_frameSerial;
        pending.timeline.copies = copies.copies;
        pending.timeline.preparesImages = copies.images;
        pending.copiesStamped = copies.written;
        pending.submitted = true;
        ResolveRetired();
        m_frames->Submitted(m_frameIndex, m_device->GetGraphicsQueue().GetSubmitted());
        m_crash->Submitted(m_frameIndex);

        const auto presentStart = std::chrono::steady_clock::now();
        const auto toMilliseconds = [](auto duration) { return std::chrono::duration<double, std::milli>(duration).count(); };
        pending.timeline.submitted = toMilliseconds(presentStart.time_since_epoch());
        const VkResult present = m_swapchain->Present(m_device->GetPresentQueue(), m_imageIndex);
        const auto presentEnd = std::chrono::steady_clock::now();
        m_waitTimes.present = toMilliseconds(presentEnd - presentStart);
        pending.timeline.presentEnd = toMilliseconds(presentEnd.time_since_epoch());

        m_frameIndex = (m_frameIndex + 1) % RHI::FramesInFlight;

        if (present == VK_ERROR_OUT_OF_DATE_KHR || present == VK_SUBOPTIMAL_KHR) {
            return RecreateSwapchain();
        }
        return m_crash->Check(present, "vkQueuePresentKHR");
    }

    bool RhiDevice::RequestCapture() {
        if (!m_swapchain || !m_swapchain->IsCopyable()) {
            return false;
        }
        m_captureRequested = true;
        return true;
    }

    std::optional<ImageData> RhiDevice::TakeCapture() {
        return std::exchange(m_capture, std::nullopt);
    }

    void RhiDevice::ReadCapture() {
        PendingCapture pending = std::move(*m_pendingCapture);
        m_pendingCapture.reset();
        // Formats 8 bits seulement (ceux que la swapchain demande) ; l'alpha de la fenêtre ne veut rien dire.
        const bool bgra = pending.format == VK_FORMAT_B8G8R8A8_SRGB || pending.format == VK_FORMAT_B8G8R8A8_UNORM;
        const bool rgba = pending.format == VK_FORMAT_R8G8B8A8_SRGB || pending.format == VK_FORMAT_R8G8B8A8_UNORM;
        if (!bgra && !rgba) {
            Log::Error("capture d'écran : format de la fenêtre non géré ({})", static_cast<int>(pending.format));
            return;
        }
        ImageData image;
        image.size = {static_cast<int>(pending.extent.width), static_cast<int>(pending.extent.height)};
        image.rgba.resize(static_cast<std::size_t>(pending.buffer.GetSize()));
        pending.buffer.Read(image.rgba.data(), pending.buffer.GetSize());
        for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
            if (bgra) {
                std::swap(image.rgba[i], image.rgba[i + 2]);
            }
            image.rgba[i + 3] = 255;
        }
        m_capture = std::move(image);
    }
}
