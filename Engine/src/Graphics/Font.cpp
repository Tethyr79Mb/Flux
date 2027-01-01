#include "Flux/Graphics/Font.hpp"

#include "Flux/Platform/Filesystem.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include <msdfgen.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <optional>

namespace Flux::UI {
    namespace {
        // Taille du bloc plein réservé en haut à gauche de l'atlas.
        constexpr int SolidBlockSize = 4;

        struct FreeTypeLibrary {
            FT_Library handle = nullptr;
            ~FreeTypeLibrary() { if (handle) FT_Done_FreeType(handle); }
        };

        struct FreeTypeFace {
            FT_Face handle = nullptr;
            ~FreeTypeFace() { if (handle) FT_Done_Face(handle); }
        };

        // Conversion du contour FreeType (unités de la police, y vers le haut) en forme msdfgen.
        struct OutlineContext {
            msdfgen::Shape* shape = nullptr;
            msdfgen::Contour* contour = nullptr;
            msdfgen::Point2 position{};
        };

        msdfgen::Point2 ToPoint(const FT_Vector& vector) {
            return {static_cast<double>(vector.x), static_cast<double>(vector.y)};
        }

        int MoveTo(const FT_Vector* to, void* user) {
            auto* context = static_cast<OutlineContext*>(user);
            if (!(context->contour && context->contour->edges.empty())) {
                context->contour = &context->shape->addContour();
            }
            context->position = ToPoint(*to);
            return 0;
        }

        int LineTo(const FT_Vector* to, void* user) {
            auto* context = static_cast<OutlineContext*>(user);
            const msdfgen::Point2 end = ToPoint(*to);
            if (end != context->position) {
                context->contour->addEdge(msdfgen::EdgeHolder(context->position, end));
                context->position = end;
            }
            return 0;
        }

        int ConicTo(const FT_Vector* control, const FT_Vector* to, void* user) {
            auto* context = static_cast<OutlineContext*>(user);
            const msdfgen::Point2 end = ToPoint(*to);
            if (end != context->position) {
                context->contour->addEdge(msdfgen::EdgeHolder(context->position, ToPoint(*control), end));
                context->position = end;
            }
            return 0;
        }

        int CubicTo(const FT_Vector* control1, const FT_Vector* control2, const FT_Vector* to, void* user) {
            auto* context = static_cast<OutlineContext*>(user);
            const msdfgen::Point2 end = ToPoint(*to);
            if (end != context->position
                || msdfgen::crossProduct(ToPoint(*control1) - end, ToPoint(*control2) - end) != 0.0) {
                context->contour->addEdge(msdfgen::EdgeHolder(context->position, ToPoint(*control1), ToPoint(*control2), end));
                context->position = end;
            }
            return 0;
        }

        bool LoadShape(FT_Outline* outline, msdfgen::Shape& shape) {
            OutlineContext context{.shape = &shape};
            FT_Outline_Funcs functions{};
            functions.move_to = MoveTo;
            functions.line_to = LineTo;
            functions.conic_to = ConicTo;
            functions.cubic_to = CubicTo;
            if (FT_Outline_Decompose(outline, &functions, &context) != 0) {
                return false;
            }
            if (!shape.contours.empty() && shape.contours.back().edges.empty()) {
                shape.contours.pop_back();
            }
            return true;
        }

        static_assert(std::ranges::is_sorted(Font::ExtraCodepoints)); // recherche par dichotomie

        // Place du caractère dans m_glyphs ; nullopt s'il n'y est pas.
        std::optional<std::size_t> GetGlyphSlot(char32_t codepoint) {
            if (codepoint <= Font::LastLatin1) {
                return codepoint;
            }
            const auto found = std::ranges::lower_bound(Font::ExtraCodepoints, codepoint);
            if (found == Font::ExtraCodepoints.end() || *found != codepoint) {
                return std::nullopt;
            }
            return Font::LastLatin1 + 1 + static_cast<std::size_t>(found - Font::ExtraCodepoints.begin());
        }

        // Caractère du Latin-1 le plus proche, pour une police qui n'a pas le vrai ; 0 : aucun.
        char32_t GetSubstitute(char32_t codepoint) {
            switch (codepoint) {
                case U'\u2010': case U'\u2011': // traits d'union, l'insécable compris
                case U'–': case U'—': case U'−': return U'-';
                case U'‘': case U'’': case U'‚': return U'\'';
                case U'“': case U'”': case U'„': return U'"';
                case U'\u2009': case U'\u202F': return U' '; // espaces fines, l'insécable compris
                case U'•': return U'·';
                case U'‹': return U'<';
                case U'›': return U'>';
                default: return 0;
            }
        }

        // Emplacement d'un glyphe rendu, avant empaquetage dans l'atlas.
        struct PendingGlyph {
            char32_t codepoint = 0;
            std::size_t slot = 0; // dans m_glyphs, ou numéro de l'icône
            int width = 0;
            int height = 0;
            msdfgen::Bitmap<float, 3> bitmap;
            int x = 0;
            int y = 0;
            bool icon = false;
        };

        std::uint8_t ToByte(float value) {
            return static_cast<std::uint8_t>(std::clamp(value * 255.0f + 0.5f, 0.0f, 255.0f));
        }

        // Police lue en mémoire plutôt que par FT_New_Face : son chemin en char* ne passe pas les accents sous Windows.
        // FreeType lit dans bytes tant que face existe : face, déclaré après, est détruit avant.
        struct LoadedFace {
            std::vector<std::uint8_t> bytes;
            FreeTypeFace face;
        };

        std::expected<std::unique_ptr<LoadedFace>, std::string> OpenFace(FT_Library library, const std::filesystem::path& path) {
            auto loaded = std::make_unique<LoadedFace>();
            if (!Platform::ReadFileBytes(path, loaded->bytes) || loaded->bytes.empty()) {
                return std::unexpected("police introuvable ou illisible : " + Platform::ToUtf8(path));
            }
            if (FT_New_Memory_Face(library, loaded->bytes.data(), static_cast<FT_Long>(loaded->bytes.size()), 0,
                                   &loaded->face.handle) != 0) {
                return std::unexpected("police illisible : " + Platform::ToUtf8(path));
            }
            return loaded;
        }

        // Rend le glyphe du caractère en MSDF à pixelsPerEm ; métriques en em, y vers le bas (écran). Faux si la police
        // ne l'a pas ; vrai sans rien dans rendered pour un glyphe sans forme (espace).
        // orient : remet les contours dans le sens attendu par msdfgen (la police Lucide les a à l'envers : le glyphe
        // sortirait en négatif). Inutile pour une police de texte ordinaire.
        bool RenderGlyph(FT_Face face, char32_t codepoint, double pixelsPerEm, double distanceRange, bool orient, Glyph& glyph,
                         std::optional<PendingGlyph>& rendered) {
            const FT_UInt index = FT_Get_Char_Index(face, codepoint);
            if (index == 0 || FT_Load_Glyph(face, index, FT_LOAD_NO_SCALE) != 0) {
                return false;
            }
            const double unitsPerEm = face->units_per_EM;
            const double scale = pixelsPerEm / unitsPerEm; // unités de police → pixels d'atlas
            const double padding = distanceRange;          // pixels autour de chaque glyphe
            glyph.advance = static_cast<float>(face->glyph->metrics.horiAdvance / unitsPerEm);

            msdfgen::Shape shape;
            if (!LoadShape(&face->glyph->outline, shape) || shape.contours.empty()) {
                return true; // espace et caractères invisibles
            }
            shape.normalize();
            if (orient) {
                shape.orientContours();
            }
            msdfgen::edgeColoringSimple(shape, 3.0);

            double left = 0, bottom = 0, right = 0, top = 0;
            shape.bound(left, bottom, right, top);
            const int width = static_cast<int>(std::ceil((right - left) * scale + 2.0 * padding));
            const int height = static_cast<int>(std::ceil((top - bottom) * scale + 2.0 * padding));

            // Coin bas-gauche du bitmap, en unités de police.
            const double originX = left - padding / scale;
            const double originY = bottom - padding / scale;

            rendered.emplace(PendingGlyph{codepoint, 0, width, height, msdfgen::Bitmap<float, 3>(width, height)});
            const msdfgen::Projection projection(msdfgen::Vector2(scale), msdfgen::Vector2(-originX, -originY));
            msdfgen::generateMSDF(rendered->bitmap, shape, projection, msdfgen::Range(distanceRange / scale));

            glyph.planeMin = {static_cast<float>(originX / unitsPerEm), static_cast<float>(-(originY + height / scale) / unitsPerEm)};
            glyph.planeMax = {static_cast<float>((originX + width / scale) / unitsPerEm), static_cast<float>(-originY / unitsPerEm)};
            glyph.visible = true;
            return true;
        }
    }

    std::expected<std::unique_ptr<Font>, std::string> Font::Load(const std::filesystem::path& path,
                                                                 const FontAtlasSettings& settings) {
        FreeTypeLibrary library;
        if (FT_Init_FreeType(&library.handle) != 0) {
            return std::unexpected("initialisation de FreeType");
        }
        auto opened = OpenFace(library.handle, path);
        if (!opened) {
            return std::unexpected(opened.error());
        }
        const FT_Face face = (*opened)->face.handle;

        std::unique_ptr<Font> font(new Font());
        const double unitsPerEm = face->units_per_EM;
        font->m_ascender = static_cast<float>(face->ascender / unitsPerEm);
        font->m_lineHeight = static_cast<float>(face->height / unitsPerEm);
        font->m_distanceRange = settings.distanceRange;

        std::vector<PendingGlyph> pending;
        for (std::size_t slot = 0; slot < GlyphCount; ++slot) {
            const char32_t codepoint = slot <= LastLatin1 ? static_cast<char32_t>(slot) : ExtraCodepoints[slot - LastLatin1 - 1];
            std::optional<PendingGlyph> rendered;
            if (!RenderGlyph(face, codepoint, settings.pixelsPerEm, settings.distanceRange, false, font->m_glyphs[slot], rendered)) {
                continue;
            }
            font->m_hasGlyph[slot] = true;
            if (rendered) {
                rendered->slot = slot;
                pending.push_back(std::move(*rendered));
            }
        }
        if (pending.empty()) {
            return std::unexpected("aucun glyphe exploitable dans " + Platform::ToUtf8(path));
        }

        // Pictogrammes : même atlas, même champ de distance (même shader, même appel de dessin que le texte). Leur
        // police est facultative : sans elle, DrawIcon ne dessine rien.
        if (!settings.icons.empty()) {
            if (auto icons = OpenFace(library.handle, settings.icons)) {
                const FT_Face iconFace = (*icons)->face.handle;
                for (int index = 0; index < MaxIcons; ++index) {
                    std::optional<PendingGlyph> rendered;
                    if (RenderGlyph(iconFace, FirstIconCodepoint + static_cast<char32_t>(index), settings.iconPixelsPerEm,
                                    settings.distanceRange, true, font->m_icons[static_cast<std::size_t>(index)], rendered)
                        && rendered) {
                        rendered->slot = static_cast<std::size_t>(index);
                        rendered->icon = true;
                        pending.push_back(std::move(*rendered));
                    }
                }
            }
        }

        // Empaquetage par étagères, du plus haut au plus bas, après le bloc plein.
        std::sort(pending.begin(), pending.end(), [](const PendingGlyph& a, const PendingGlyph& b) { return a.height > b.height; });
        const int atlasWidth = settings.atlasWidth;
        int cursorX = SolidBlockSize + 1;
        int cursorY = 0;
        int shelfHeight = SolidBlockSize;
        for (PendingGlyph& glyph : pending) {
            if (glyph.width > atlasWidth) {
                return std::unexpected(std::format("glyphe {}{:04X} plus large que l'atlas", glyph.icon ? "icône " : "U+",
                                                   static_cast<unsigned>(glyph.codepoint)));
            }
            if (cursorX + glyph.width > atlasWidth) {
                cursorX = 0;
                cursorY += shelfHeight + 1;
                shelfHeight = 0;
            }
            glyph.x = cursorX;
            glyph.y = cursorY;
            cursorX += glyph.width + 1;
            shelfHeight = std::max(shelfHeight, glyph.height);
        }
        const int atlasHeight = std::bit_ceil(static_cast<unsigned>(cursorY + shelfHeight));

        font->m_atlasSize = {atlasWidth, atlasHeight};
        font->m_atlasPixels.assign(static_cast<std::size_t>(atlasWidth) * atlasHeight * 4, 0);
        auto pixel = [&](int x, int y) { return &font->m_atlasPixels[(static_cast<std::size_t>(y) * atlasWidth + x) * 4]; };

        for (int y = 0; y < SolidBlockSize; ++y) {
            for (int x = 0; x < SolidBlockSize; ++x) {
                std::uint8_t* p = pixel(x, y);
                p[0] = p[1] = p[2] = p[3] = 255;
            }
        }
        font->m_solidUV = {SolidBlockSize * 0.5f / atlasWidth, SolidBlockSize * 0.5f / atlasHeight};

        for (const PendingGlyph& glyph : pending) {
            // msdfgen range ses lignes du bas vers le haut ; l'atlas du haut vers le bas.
            for (int y = 0; y < glyph.height; ++y) {
                for (int x = 0; x < glyph.width; ++x) {
                    const float* source = glyph.bitmap(x, glyph.height - 1 - y);
                    std::uint8_t* destination = pixel(glyph.x + x, glyph.y + y);
                    destination[0] = ToByte(source[0]);
                    destination[1] = ToByte(source[1]);
                    destination[2] = ToByte(source[2]);
                    destination[3] = 255;
                }
            }
            Glyph& metrics = glyph.icon ? font->m_icons[glyph.slot] : font->m_glyphs[glyph.slot];
            metrics.uvMin = {static_cast<float>(glyph.x) / atlasWidth, static_cast<float>(glyph.y) / atlasHeight};
            metrics.uvMax = {static_cast<float>(glyph.x + glyph.width) / atlasWidth,
                             static_cast<float>(glyph.y + glyph.height) / atlasHeight};
        }
        return font;
    }

    const Glyph* Font::FindIcon(int index) const {
        if (index < 0 || index >= MaxIcons || !m_icons[static_cast<std::size_t>(index)].visible) {
            return nullptr;
        }
        return &m_icons[static_cast<std::size_t>(index)];
    }

    const Glyph* Font::FindGlyph(char32_t codepoint) const {
        if (const std::optional<std::size_t> slot = GetGlyphSlot(codepoint); slot && m_hasGlyph[*slot]) {
            return &m_glyphs[*slot];
        }
        const char32_t substitute = GetSubstitute(codepoint);
        return substitute != 0 && m_hasGlyph[substitute] ? &m_glyphs[substitute] : nullptr;
    }
}
