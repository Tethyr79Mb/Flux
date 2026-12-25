#include "Panels/ThumbnailAtlas.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Math/Color.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Renderer/Renderer.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>

namespace FluxEditor {
    using namespace Flux;
    namespace fs = std::filesystem;

    namespace {
        constexpr auto CheckInterval = std::chrono::seconds(1);       // date de la source relue au plus une fois par seconde
        constexpr auto UploadInterval = std::chrono::milliseconds(250); // planche renvoyée au plus 4 fois par seconde

        fs::file_time_type WriteTime(const fs::path& path) {
            std::error_code error;
            const fs::file_time_type time = fs::last_write_time(path, error);
            return error ? fs::file_time_type{} : time;
        }

        // sRGB 8 bits vers linéaire, par table : une image 4K en a 16 millions à convertir.
        const std::array<float, 256>& SrgbTable() {
            static const std::array<float, 256> table = [] {
                std::array<float, 256> values{};
                for (std::size_t i = 0; i < values.size(); ++i) {
                    values[i] = Math::LinearColor::SrgbToLinear(static_cast<float>(i) / 255.0f);
                }
                return values;
            }();
            return table;
        }
    }

    namespace {
        // Pas écrite (dossier en lecture seule...) : la vignette sert quand même, refaite au prochain lancement.
        void WriteCache(const fs::path& file, const ImageData& image) {
            if (file.empty()) {
                return;
            }
            const std::vector<std::uint8_t> png = EncodePng(image);
            std::error_code error;
            fs::create_directories(file.parent_path(), error);
            std::ofstream stream(file, std::ios::binary | std::ios::trunc);
            stream.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        }
    }

    bool ThumbnailAtlas::IsImage(const fs::path& path) {
        std::string extension = Platform::ToUtf8(path.extension());
        std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga" || extension == ".bmp";
    }

    ImageData ThumbnailAtlas::Shrink(const ImageData& image, int side) {
        const int largest = std::max(image.size.x, image.size.y);
        if (largest <= side) {
            return image;
        }
        ImageData out;
        out.size = {std::max(1, image.size.x * side / largest), std::max(1, image.size.y * side / largest)};
        out.rgba.resize(static_cast<std::size_t>(out.size.x) * static_cast<std::size_t>(out.size.y) * 4);
        const std::array<float, 256>& toLinear = SrgbTable();
        for (int y = 0; y < out.size.y; ++y) {
            const int y0 = y * image.size.y / out.size.y;
            const int y1 = std::max(y0 + 1, (y + 1) * image.size.y / out.size.y);
            for (int x = 0; x < out.size.x; ++x) {
                const int x0 = x * image.size.x / out.size.x;
                const int x1 = std::max(x0 + 1, (x + 1) * image.size.x / out.size.x);
                float sum[4] = {};
                for (int sy = y0; sy < y1; ++sy) {
                    const std::uint8_t* row = image.rgba.data() + (static_cast<std::size_t>(sy) * static_cast<std::size_t>(image.size.x)) * 4;
                    for (int sx = x0; sx < x1; ++sx) {
                        const std::uint8_t* pixel = row + static_cast<std::size_t>(sx) * 4;
                        const float alpha = static_cast<float>(pixel[3]) / 255.0f;
                        for (int c = 0; c < 3; ++c) {
                            sum[c] += toLinear[pixel[c]] * alpha;
                        }
                        sum[3] += alpha;
                    }
                }
                const auto count = static_cast<float>((x1 - x0) * (y1 - y0));
                std::uint8_t* target = out.rgba.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(out.size.x) + static_cast<std::size_t>(x)) * 4;
                for (int c = 0; c < 3; ++c) {
                    const float linear = sum[3] > 0.0f ? sum[c] / sum[3] : 0.0f;
                    target[c] = static_cast<std::uint8_t>(std::lround(Math::LinearColor::LinearToSrgb(std::clamp(linear, 0.0f, 1.0f)) * 255.0f));
                }
                target[3] = static_cast<std::uint8_t>(std::lround(sum[3] / count * 255.0f));
            }
        }
        return out;
    }

    ThumbnailAtlas::Result ThumbnailAtlas::Compute(Job job) {
        Result result{.key = job.key, .time = job.time};
        // Vignette du disque, si elle est plus récente que l'image.
        if (!job.cacheFile.empty() && WriteTime(job.cacheFile) >= job.time && job.time != fs::file_time_type{}) {
            if (auto cached = LoadImageFile(job.cacheFile); cached && std::max(cached->size.x, cached->size.y) <= SlotSize) {
                result.image = std::move(*cached);
                return result;
            }
        }
        if (job.kind != Kind::Image) {
            result.render = true; // à dessiner par le GPU, sur le fil principal
            result.job = std::move(job);
            return result;
        }
        auto image = LoadImageFile(job.source);
        if (!image || image->size.x <= 0 || image->size.y <= 0) {
            return result;
        }
        result.image = Shrink(*image, SlotSize);
        WriteCache(job.cacheFile, *result.image);
        return result;
    }

    const UI::TextureInfo* ThumbnailAtlas::GetImage(const fs::path& source, bool cache) {
        return Get(source, cache, Kind::Image);
    }

    const UI::TextureInfo* ThumbnailAtlas::GetModel(const fs::path& source) {
        return Get(source, true, Kind::Model);
    }

    const UI::TextureInfo* ThumbnailAtlas::GetMaterial(const fs::path& source) {
        return Get(source, true, Kind::Material);
    }

    std::optional<ThumbnailAtlas::RenderRequest> ThumbnailAtlas::TakeRenderRequest() {
        while (!m_renderQueue.empty()) {
            RenderRequest request = std::move(m_renderQueue.front());
            m_renderQueue.pop_front();
            // Encore utile : la case existe toujours (pas cédée) et le fichier n'a pas changé depuis.
            if (const auto found = m_slots.find(request.key); found != m_slots.end() && found->second.time == request.time) {
                return request;
            }
        }
        return std::nullopt;
    }

    void ThumbnailAtlas::Deliver(const RenderRequest& request, std::optional<ImageData> image) {
        if (image) {
            image = Shrink(*image, SlotSize);
            WriteCache(request.cacheFile, *image);
        }
        Store(request.key, request.time, std::move(image));
    }

    const UI::TextureInfo* ThumbnailAtlas::Get(const fs::path& source, bool cache, Kind kind) {
        const std::string key = Platform::ToGenericUtf8(source.lexically_normal());
        auto [found, created] = m_slots.try_emplace(key);
        Slot& slot = found->second;
        slot.lastUsed = m_frame;
        const auto now = std::chrono::steady_clock::now();
        if (created || now - slot.checked >= CheckInterval) {
            slot.checked = now;
            const fs::file_time_type time = WriteTime(source);
            const bool changed = created || time != slot.time;
            if (changed && !slot.queued) {
                slot.time = time;
                slot.failed = false;
                slot.queued = true;
                fs::path cacheFile;
                const fs::path relative = source.lexically_normal().lexically_relative(m_sourceRoot);
                if (cache && !m_cacheDirectory.empty() && !relative.empty() && *relative.begin() != "..") {
                    // Même chemin que dans les assets, suivi de « .png » (une image .jpg et une .png du même nom).
                    cacheFile = m_cacheDirectory / relative;
                    cacheFile += ".png";
                }
                m_queue.push_back({key, source, std::move(cacheFile), time, kind});
            }
        }
        if (slot.index < 0 || slot.info.id == UI::FontTexture) {
            return nullptr;
        }
        return &slot.info;
    }

    int ThumbnailAtlas::TakeSlot() {
        if (m_used < SlotCount) {
            return m_used++;
        }
        // Pleine : la vignette vue depuis le plus longtemps part (redemandée si elle revient à l'écran).
        auto oldest = m_slots.end();
        for (auto it = m_slots.begin(); it != m_slots.end(); ++it) {
            if (it->second.index >= 0 && (oldest == m_slots.end() || it->second.lastUsed < oldest->second.lastUsed)) {
                oldest = it;
            }
        }
        if (oldest == m_slots.end() || oldest->second.lastUsed == m_frame) {
            return -1; // toutes vues à cette image : plus de 256 vignettes à l'écran, la suivante attend
        }
        const int index = oldest->second.index;
        m_slots.erase(oldest);
        return index;
    }

    void ThumbnailAtlas::Place(Slot& slot, const ImageData& image) {
        if (m_pixels.rgba.empty()) {
            m_pixels.size = {AtlasSize, AtlasSize};
            m_pixels.rgba.assign(static_cast<std::size_t>(AtlasSize) * AtlasSize * 4, 0);
        }
        const int x0 = (slot.index % SlotsPerRow) * SlotSize;
        const int y0 = (slot.index / SlotsPerRow) * SlotSize;
        for (int y = 0; y < SlotSize; ++y) {
            std::uint8_t* row = m_pixels.rgba.data() + (static_cast<std::size_t>(y0 + y) * AtlasSize + static_cast<std::size_t>(x0)) * 4;
            if (y < image.size.y) {
                const std::size_t bytes = static_cast<std::size_t>(image.size.x) * 4;
                std::copy_n(image.rgba.data() + static_cast<std::size_t>(y) * bytes, bytes, row);
                std::fill(row + bytes, row + static_cast<std::size_t>(SlotSize) * 4, std::uint8_t{0});
            } else {
                std::fill(row, row + static_cast<std::size_t>(SlotSize) * 4, std::uint8_t{0});
            }
        }
        // Demi-texel retiré du bord : l'échantillonnage linéaire ne prend pas la case voisine.
        const float texel = 1.0f / static_cast<float>(AtlasSize);
        slot.info.size = image.size;
        slot.info.uvMin = {(static_cast<float>(x0) + 0.5f) * texel, (static_cast<float>(y0) + 0.5f) * texel};
        slot.info.uvMax = {(static_cast<float>(x0 + image.size.x) - 0.5f) * texel, (static_cast<float>(y0 + image.size.y) - 0.5f) * texel};
        slot.info.id = UI::FontTexture; // montrée après l'envoi de la planche
        m_dirty = true;
    }

    void ThumbnailAtlas::Store(const std::string& key, fs::file_time_type time, std::optional<ImageData> image) {
        const auto found = m_slots.find(key);
        if (found == m_slots.end()) {
            return; // case cédée entre-temps
        }
        Slot& slot = found->second;
        slot.queued = false;
        if (time != slot.time) {
            slot.checked = {}; // la source a encore changé pendant le calcul : redemandée au prochain Get
        } else if (!image) {
            slot.failed = true;
        } else {
            if (slot.index < 0) {
                slot.index = TakeSlot();
            }
            if (slot.index >= 0) {
                Place(slot, *image);
            } else {
                slot.checked = {}; // pas de case libre pour l'instant : redemandée plus tard
            }
        }
    }

    void ThumbnailAtlas::Update(Renderer& renderer) {
        ++m_frame;
        if (m_job.valid() && m_job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            Result done = m_job.get();
            if (done.render) {
                const Job& job = done.job;
                m_renderQueue.push_back({job.key, job.source, job.cacheFile, job.time, job.kind});
            } else {
                Store(done.key, done.time, std::move(done.image));
            }
        }
        // Suivante : la plus ancienne demande encore utile (une case vue récemment).
        while (!m_job.valid() && !m_queue.empty()) {
            Job job = std::move(m_queue.front());
            m_queue.pop_front();
            if (const auto found = m_slots.find(job.key); found != m_slots.end() && found->second.time == job.time) {
                m_job = std::async(std::launch::async, &ThumbnailAtlas::Compute, std::move(job));
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (!m_dirty || now - m_lastUpload < UploadInterval) {
            return;
        }
        m_lastUpload = now;
        m_dirty = false;
        if (!m_texture) {
            m_texture = renderer.CreateTexture(m_pixels);
            if (!m_texture) {
                Log::Warning("planche des vignettes non créée : aperçus sans images");
                return;
            }
        } else if (!renderer.UpdateTexture(m_texture->id, m_pixels)) {
            return;
        }
        for (auto& [key, slot] : m_slots) {
            if (slot.index >= 0) {
                slot.info.id = m_texture->id;
            }
        }
    }
}
