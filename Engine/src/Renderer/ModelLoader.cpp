#include "Renderer/ModelLoader.hpp"

#include "Assets/TextureCache.hpp"

#include "Flux/Assets/LayeredMaterial.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <algorithm>
#include <iterator>

namespace Flux {
    namespace {
        // Alpha à 255 partout : pas de hauteur rangée dans une carte de normales (relief creusé).
        bool IsOpaque(const ImageData& image) {
            for (std::size_t i = 3; i < image.rgba.size(); i += 4) {
                if (image.rgba[i] != 255) {
                    return false;
                }
            }
            return true;
        }

        // Deux fils : un gros modèle n'empêche pas les petits d'arriver, sans décoder trop d'images 4096 à la fois
        // (64 Mo chacune en mémoire).
        constexpr unsigned MaxThreads = 2;
        // Début de chaque image dans la mémoire d'envoi : optimalBufferCopyOffsetAlignment (au plus 256 sur PC).
        constexpr std::uint64_t ImageAlignment = 256;
    }

    ModelLoader::ModelLoader(RHI::Device& device, SharedImageQuery isShared)
        : m_device(device), m_isShared(std::move(isShared)),
          m_cacheDirectory(device.HasTextureCompressionBC() ? Platform::GetExecutableDirectory() / "Cache" / "Modeles"
                                                            : std::filesystem::path()) {
        const unsigned count = std::clamp(std::thread::hardware_concurrency() / 2, 1u, MaxThreads);
        for (unsigned i = 0; i < count; ++i) {
            m_threads.emplace_back([this](std::stop_token stop) { Run(stop); });
        }
    }

    void ModelLoader::Request(std::string key, std::filesystem::path path, std::filesystem::path assetsDirectory,
                              std::shared_ptr<const MaterialPreviews> previews, MaterialList overrides) {
        {
            const std::scoped_lock lock(m_mutex);
            m_queue.push_back({std::move(key), std::move(path), std::move(assetsDirectory), std::move(previews), std::move(overrides)});
            ++m_pending;
        }
        m_wake.notify_one();
    }

    void ModelLoader::TakeFinished(std::vector<Result>& results) {
        const std::scoped_lock lock(m_mutex);
        if (m_finished.empty()) {
            return;
        }
        m_pending -= m_finished.size();
        results.insert(results.end(), std::make_move_iterator(m_finished.begin()), std::make_move_iterator(m_finished.end()));
        m_finished.clear();
    }

    std::size_t ModelLoader::GetPending() const {
        const std::scoped_lock lock(m_mutex);
        return m_pending;
    }

    void ModelLoader::Run(std::stop_token stop) {
        while (true) {
            Job job;
            {
                std::unique_lock lock(m_mutex);
                if (!m_wake.wait(lock, stop, [this] { return !m_queue.empty(); })) {
                    return; // arrêt demandé
                }
                job = std::move(m_queue.front());
                m_queue.pop_front();
            }
            // Couches posées avant la préparation : elle réunit les matériaux identiques, noms perdus.
            Result result{std::move(job.key), LoadModelFile(job.path, true, false), nullptr, {}, {}, {}, {}, {}};
            if (result.data) {
                for (const ModelMaterial& material : result.data->materials) {
                    result.materialNames.push_back(material.name);
                }
                ApplyLayeredMaterials(*result.data, job.path, job.assetsDirectory, result.dependencies, job.previews.get(),
                                      m_isShared, job.overrides);
                PrepareModel(*result.data);
            }
            // Aperçu d'un matériau en cours de réglage dans l'éditeur : images laissées en RGBA8, chaque essai
            // arrive sans attendre la compression ; le modèle est relu compressé une fois le matériau enregistré.
            Stage(result, !m_cacheDirectory.empty() && !job.previews);
            const std::scoped_lock lock(m_mutex);
            m_finished.push_back(std::move(result));
        }
    }

    std::vector<float> ModelLoader::GetMaskedCutoffs(const ModelData& data) {
        std::vector<float> cutoffs(data.images.size(), 0.0f);
        for (const ModelMaterial& material : data.materials) {
            const int image = material.baseColorImage;
            if (material.alphaCutoff > 0.0f && !material.blend && image >= 0 && static_cast<std::size_t>(image) < cutoffs.size()
                && cutoffs[static_cast<std::size_t>(image)] == 0.0f) {
                cutoffs[static_cast<std::size_t>(image)] = material.alphaCutoff; // le premier matériau qui la lit
            }
        }
        return cutoffs;
    }

    std::vector<ModelLoader::ImageUse> ModelLoader::GetImageUses(const ModelData& data) {
        std::vector<ImageUse> uses(data.images.size());
        const auto mark = [&](int index, bool ImageUse::*use) {
            if (index >= 0 && static_cast<std::size_t>(index) < uses.size()) {
                uses[static_cast<std::size_t>(index)].*use = true;
            }
        };
        for (const ModelMaterial& source : data.materials) {
            mark(source.baseColorImage, &ImageUse::color);
            mark(source.emissiveImage, &ImageUse::color);
            mark(source.metallicRoughnessImage, &ImageUse::data);
            mark(source.normalImage, &ImageUse::normal);
            mark(source.occlusionImage, &ImageUse::data);
            mark(source.layerMaskImage, &ImageUse::data);
            for (const ModelMaterialLayer& layer : source.layers) {
                mark(layer.colorImage, &ImageUse::color);
                mark(layer.dataImage, &ImageUse::data);
            }
        }
        return uses;
    }

    void ModelLoader::Stage(Result& result, bool compress) {
        if (!result.data || result.data->images.empty()) {
            return;
        }
        std::vector<ImageData>& images = result.data->images;
        // Mips du feuillage calculés ici, sur le fil de lecture (quelques dizaines de ms pour une 4096).
        const std::vector<float> cutoffs = GetMaskedCutoffs(*result.data);
        const std::vector<ImageUse> uses = GetImageUses(*result.data);
        // Compression : la moitié des cœurs, l'autre reste au jeu qui tourne pendant le chargement.
        const unsigned threads = std::max(std::thread::hardware_concurrency() / 2, 1u);
        std::vector<std::vector<std::uint8_t>> chains(images.size());
        result.imageLevels.assign(images.size(), 1);
        result.imageOffsets.assign(images.size(), NoImage);
        result.imageCompressed.assign(images.size(), 0);
        std::uint64_t size = 0;
        for (std::size_t i = 0; i < images.size(); ++i) {
            const ImageData& image = images[i];
            std::uint64_t bytes = std::uint64_t(std::max(image.size.x, 0)) * std::uint64_t(std::max(image.size.y, 0)) * 4;
            if (bytes == 0 || image.rgba.size() != bytes) {
                continue;
            }
            // BC7 : une image lue comme couleur et comme donnée (rare) est compressée en couleur ; les mêmes blocs
            // sont envoyés une seconde fois en non-sRGB (ModelCache). BC5 : carte de normales lue pour ça seul et
            // sans hauteur dans l'alpha (le bleu et l'alpha seraient perdus).
            if (compress && (uses[i].color || uses[i].normal || uses[i].data)) {
                const bool bc5 = uses[i].normal && !uses[i].color && !uses[i].data && IsOpaque(image);
                const TextureUse use = uses[i].color ? TextureUse::Color : bc5 ? TextureUse::Normal : TextureUse::Data;
                CompressedTexture compressed = CompressTexture(image, use, uses[i].color ? cutoffs[i] : 0.0f, m_cacheDirectory,
                                                               threads);
                if (!compressed.blocks.empty()) {
                    chains[i] = std::move(compressed.blocks);
                    result.imageLevels[i] = compressed.levels;
                    result.imageCompressed[i] = bc5 ? CompressedBC5 : CompressedBC7;
                    bytes = chains[i].size();
                }
            }
            if (!result.imageCompressed[i] && cutoffs[i] > 0.0f) {
                std::uint32_t levels = 0;
                chains[i] = BuildMipChain(image, cutoffs[i], levels);
                if (levels > 1) {
                    result.imageLevels[i] = levels;
                    bytes = chains[i].size();
                } else {
                    chains[i] = {};
                }
            }
            result.imageOffsets[i] = size;
            size = (size + bytes + ImageAlignment - 1) / ImageAlignment * ImageAlignment;
        }
        if (size == 0) {
            result.imageOffsets.clear();
            result.imageLevels.clear();
            result.imageCompressed.clear();
            return;
        }
        auto staging = m_device.CreateStagingBuffer(size);
        if (!staging) {
            // Les pixels restent dans les images : le fil de l'image les copiera (plus lent, mais affiché).
            Log::Warning("modèle : mémoire d'envoi de {} Mo refusée ({}), images copiées au chargement", size >> 20, staging.error());
            result.imageOffsets.clear();
            result.imageLevels.clear();
            result.imageCompressed.clear();
            return;
        }
        for (std::size_t i = 0; i < images.size(); ++i) {
            if (result.imageOffsets[i] == NoImage) {
                continue;
            }
            const std::vector<std::uint8_t>& pixels = chains[i].empty() ? images[i].rgba : chains[i];
            (*staging)->Write(result.imageOffsets[i], pixels.data(), pixels.size());
            images[i].rgba = {}; // rendue tout de suite : une 4096 pèse 64 Mo
            chains[i] = {};
        }
        result.staging = std::move(*staging);
    }
}
