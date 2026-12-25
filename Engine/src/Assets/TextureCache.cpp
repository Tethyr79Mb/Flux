#include "Assets/TextureCache.hpp"

#include "Assets/TextureCompression.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <array>
#include <bit>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <thread>

namespace Flux {
    namespace {
        constexpr std::uint64_t CacheMagic = 0x3743425845545846; // « FXTEXBC7 »
        constexpr std::uint32_t CacheVersion = 1; // à changer avec la compression, les mips ou la disposition

        struct CacheHeader
        {
            std::uint64_t magic = CacheMagic;
            std::uint32_t version = CacheVersion;
            std::uint32_t width = 0;
            std::uint32_t height = 0;
            std::uint32_t levels = 0;
            std::array<std::uint64_t, 2> key{};
            std::uint64_t bytes = 0;
        };

        // Empreinte de 128 bits des pixels et des réglages, par mots de 8 octets (quelques ms pour une 4096) : deux
        // suites indépendantes, une collision (mauvaise texture affichée) reste hors de portée.
        std::array<std::uint64_t, 2> Fingerprint(const ImageData& image, TextureUse use, float alphaCutoff) {
            std::array<std::uint64_t, 2> hash{0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full};
            const auto mix = [&](std::uint64_t word) {
                hash[0] = std::rotl((hash[0] ^ word) * 0xFF51AFD7ED558CCDull, 29);
                hash[1] = std::rotl((hash[1] + word) * 0xC4CEB9FE1A85EC53ull, 31) ^ hash[0];
            };
            mix(static_cast<std::uint64_t>(CacheVersion) << 32 | static_cast<std::uint64_t>(use));
            mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(image.size.x)) << 32
                | static_cast<std::uint32_t>(image.size.y));
            mix(std::bit_cast<std::uint32_t>(alphaCutoff));
            const std::size_t words = image.rgba.size() / 8;
            for (std::size_t i = 0; i < words; ++i) {
                std::uint64_t word;
                std::memcpy(&word, image.rgba.data() + i * 8, 8);
                mix(word);
            }
            for (std::size_t i = words * 8; i < image.rgba.size(); ++i) {
                mix(image.rgba[i]);
            }
            for (std::uint64_t& h : hash) { // dernier brassage : chaque bit d'entrée touche tous ceux de sortie
                h ^= h >> 33;
                h *= 0xFF51AFD7ED558CCDull;
                h ^= h >> 33;
            }
            return hash;
        }

        bool ReadCache(const std::filesystem::path& path, const CacheHeader& wanted, CompressedTexture& texture) {
            std::vector<std::uint8_t> bytes;
            CacheHeader header;
            if (!Platform::ReadFileBytes(path, bytes) || bytes.size() < sizeof(header)) {
                return false;
            }
            std::memcpy(&header, bytes.data(), sizeof(header));
            if (header.magic != wanted.magic || header.version != wanted.version || header.key != wanted.key
                || header.width != wanted.width || header.height != wanted.height || header.levels != wanted.levels
                || header.bytes != wanted.bytes || bytes.size() != sizeof(header) + header.bytes) {
                return false;
            }
            texture.levels = header.levels;
            texture.blocks.assign(bytes.begin() + sizeof(header), bytes.end());
            return true;
        }

        // Écrit à côté puis renomme : un jeu fermé en pleine écriture ne laisse pas de cache tronqué qui passerait pour
        // bon. Nom provisoire propre au fil : deux modèles qui portent la même image peuvent l'écrire en même temps.
        void WriteCache(const std::filesystem::path& path, const CacheHeader& header, const CompressedTexture& texture) {
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            std::filesystem::path temporary = path;
            temporary += std::format(".{:x}.tmp", std::hash<std::thread::id>{}(std::this_thread::get_id()));
            {
                std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
                file.write(reinterpret_cast<const char*>(&header), sizeof(header));
                file.write(reinterpret_cast<const char*>(texture.blocks.data()), static_cast<std::streamsize>(texture.blocks.size()));
                if (!file) {
                    Log::Warning("textures compressées : cache {} non écrit", Platform::ToUtf8(path));
                    file.close();
                    std::filesystem::remove(temporary, error);
                    return;
                }
            }
            std::filesystem::rename(temporary, path, error);
            if (error) {
                Log::Warning("textures compressées : cache {} non écrit ({})", Platform::ToUtf8(path), error.message());
                std::filesystem::remove(temporary, error);
            }
        }
    }

    CompressedTexture CompressTexture(const ImageData& image, TextureUse use, float alphaCutoff,
                                      const std::filesystem::path& cacheDirectory, unsigned threads) {
        CompressedTexture texture;
        if (image.size.x <= 0 || image.size.y <= 0
            || image.rgba.size() != static_cast<std::size_t>(image.size.x) * static_cast<std::size_t>(image.size.y) * 4) {
            return texture;
        }
        const auto width = static_cast<std::uint32_t>(image.size.x);
        const auto height = static_cast<std::uint32_t>(image.size.y);
        const bool masked = use == TextureUse::Color && alphaCutoff > 0.0f;
        CacheHeader header;
        header.width = width;
        header.height = height;
        header.levels = MipLevelCount(width, height);
        header.bytes = BC7MipsSize(width, height, header.levels);
        std::filesystem::path path;
        if (!cacheDirectory.empty()) {
            header.key = Fingerprint(image, use, masked ? alphaCutoff : 0.0f);
            path = cacheDirectory / std::format("{:016x}{:016x}.bc7", header.key[0], header.key[1]);
            if (ReadCache(path, header, texture)) {
                return texture;
            }
        }

        std::vector<std::uint8_t> mips;
        if (masked) {
            std::uint32_t levels = 0;
            mips = BuildMipChain(image, alphaCutoff, levels);
            if (levels != header.levels) {
                return texture;
            }
        } else {
            mips = BuildMips(image.rgba, width, height, use == TextureUse::Color);
        }
        const BlockFormat format = use == TextureUse::Color ? BlockFormat::BC7Color
                                 : use == TextureUse::Normal ? BlockFormat::BC5
                                                             : BlockFormat::BC7Data;
        texture.blocks = CompressMips(mips, width, height, header.levels, format, threads);
        if (texture.blocks.size() != header.bytes) {
            texture.blocks.clear();
            return texture;
        }
        texture.levels = header.levels;
        if (!path.empty()) {
            WriteCache(path, header, texture);
        }
        return texture;
    }
}
