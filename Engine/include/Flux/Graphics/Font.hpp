#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Vector2.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Flux::UI {
    // Métriques d'un glyphe, en « em » (1.0 = taille de la police), y vers le bas, origine sur la ligne de base.
    struct Glyph
    {
        Math::Vector2f planeMin;
        Math::Vector2f planeMax;
        Math::Vector2f uvMin;
        Math::Vector2f uvMax;
        float advance = 0.0f;
        bool visible = false; // false pour l'espace : avance seulement
    };

    struct FontAtlasSettings
    {
        float pixelsPerEm = 32.0f;   // résolution des glyphes dans l'atlas
        float distanceRange = 4.0f;  // étendue du champ de distance, en pixels d'atlas
        int atlasWidth = 512;
        // Police des pictogrammes (Icons.ttf : icône n° i = U+E000 + i), rendue dans le même atlas ; vide : aucune.
        std::filesystem::path icons;
        float iconPixelsPerEm = 48.0f; // plus fin que le texte : traits de 1/12 em
    };

    // Police chargée par FreeType et convertie en atlas MSDF (texte net à toutes les tailles).
    // Couvre le Latin-1 (ASCII et accents français) et ExtraCodepoints. Côté CPU seulement : le renderer envoie l'atlas au GPU.
    class FLUX_API Font {
        public:
        static std::expected<std::unique_ptr<Font>, std::string> Load(const std::filesystem::path& path,
                                                                      const FontAtlasSettings& settings = {});

        static constexpr char32_t LastLatin1 = 255;
        // Hors Latin-1 : ce qu'écrivent le français soigné, les noms d'Europe de l'Ouest et les nombres. Croissant. Une liste
        // plutôt qu'une plage entière : chaque glyphe coûte au lancement.
        static constexpr std::array<char32_t, 31> ExtraCodepoints{
            U'Œ', U'œ', U'Š', U'š', U'Ÿ', U'Ž', U'ž', U'–', U'—', U'‘', U'’', U'‚', U'“', U'”', U'„', U'†',
            U'‡', U'•', U'…', U'‰', U'‹', U'›', U'€', U'™', U'←', U'→', U'−', U'≈', U'≠', U'≤', U'≥'};

        // Le glyphe du caractère ; s'il manque à la police, celui d'un caractère proche (tiret, apostrophe, espace
        // insécable fine...). nullptr sans l'un ni l'autre.
        const Glyph* FindGlyph(char32_t codepoint) const;

        static constexpr char32_t FirstIconCodepoint = 0xE000;
        static constexpr int MaxIcons = 256;
        // Pictogramme n° index (FontAtlasSettings::icons), métriques en em dans le carré [0, 1] x [-1, 0] (y vers le
        // bas, ligne de base en 0) ; nullptr sans police d'icônes ou sans ce numéro.
        const Glyph* FindIcon(int index) const;

        float GetAscender() const { return m_ascender; }
        float GetLineHeight() const { return m_lineHeight; }

        Math::Vector2i GetAtlasSize() const { return m_atlasSize; }
        std::span<const std::uint8_t> GetAtlasPixels() const { return m_atlasPixels; } // RGBA8, ligne 0 en haut
        float GetDistanceRange() const { return m_distanceRange; }

        // UV d'un bloc plein : sert à dessiner des rectangles avec le même shader que le texte.
        Math::Vector2f GetSolidUV() const { return m_solidUV; }

        private:
        Font() = default;

        static constexpr std::size_t GlyphCount = LastLatin1 + 1 + ExtraCodepoints.size();
        std::array<Glyph, GlyphCount> m_glyphs{}; // le Latin-1, puis ExtraCodepoints
        std::array<bool, GlyphCount> m_hasGlyph{};
        std::array<Glyph, MaxIcons> m_icons{};
        float m_ascender = 0.0f;
        float m_lineHeight = 0.0f;

        Math::Vector2i m_atlasSize;
        std::vector<std::uint8_t> m_atlasPixels;
        float m_distanceRange = 0.0f;
        Math::Vector2f m_solidUV;
    };
}
