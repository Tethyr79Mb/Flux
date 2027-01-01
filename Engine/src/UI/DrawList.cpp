#include "Flux/UI/DrawList.hpp"

#include "Flux/Graphics/Font.hpp"
#include "Flux/UI/Perspective.hpp"

#include <algorithm>
#include <cmath>

namespace Flux::UI {
    namespace {
        constexpr char32_t ReplacementCharacter = U'?';

        // Décode le prochain point de code UTF-8 ; une séquence invalide donne ReplacementCharacter.
        char32_t NextCodepoint(std::string_view text, std::size_t& index) {
            const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
            const unsigned char lead = byte(index++);
            if (lead < 0x80) {
                return lead;
            }
            int length = 0;
            char32_t codepoint = 0;
            if ((lead & 0xE0) == 0xC0) { length = 1; codepoint = lead & 0x1F; }
            else if ((lead & 0xF0) == 0xE0) { length = 2; codepoint = lead & 0x0F; }
            else if ((lead & 0xF8) == 0xF0) { length = 3; codepoint = lead & 0x07; }
            else { return ReplacementCharacter; }

            for (int i = 0; i < length; ++i) {
                if (index >= text.size() || (byte(index) & 0xC0) != 0x80) {
                    return ReplacementCharacter;
                }
                codepoint = (codepoint << 6) | (byte(index++) & 0x3F);
            }
            return codepoint;
        }
    }

    DrawList::DrawList(const Font& font) : m_font(&font) {}

    void DrawList::Clear() {
        m_clipStack.clear();
        m_vertices.clear();
        m_commands.clear();
        ResetClipRect();
    }

    void DrawList::SetClipRect(Math::Vector2f min, Math::Vector2f max) {
        m_clipping = true;
        m_clipMin = min;
        m_clipMax = max;
    }

    void DrawList::ResetClipRect() {
        m_clipping = false;
    }

    void DrawList::PushClipRect(Math::Vector2f min, Math::Vector2f max) {
        m_clipStack.push_back({m_clipping, m_clipMin, m_clipMax});
        if (m_clipping) {
            min = {std::max(min.x, m_clipMin.x), std::max(min.y, m_clipMin.y)};
            max = {std::min(max.x, m_clipMax.x), std::min(max.y, m_clipMax.y)};
        }
        SetClipRect(min, max);
    }

    void DrawList::PopClipRect() {
        if (m_clipStack.empty()) {
            return;
        }
        const Clip& clip = m_clipStack.back();
        m_clipping = clip.active;
        m_clipMin = clip.min;
        m_clipMax = clip.max;
        m_clipStack.pop_back();
    }

    void DrawList::PushVertices(TextureId texture, std::span<const Vertex> vertices) {
        if (vertices.empty()) {
            return;
        }
        if (m_commands.empty() || m_commands.back().texture != texture) {
            m_commands.push_back({texture, static_cast<std::uint32_t>(m_vertices.size()), 0});
        }
        m_vertices.insert(m_vertices.end(), vertices.begin(), vertices.end());
        m_commands.back().vertexCount += static_cast<std::uint32_t>(vertices.size());
    }

    void DrawList::AddQuad(Quad quad) {
        if (m_clipping) {
            // Quad aligné sur les axes : on rogne la géométrie et on interpole les UV et le dégradé d'autant.
            const Math::Vector2f min{std::max(quad.min.x, m_clipMin.x), std::max(quad.min.y, m_clipMin.y)};
            const Math::Vector2f max{std::min(quad.max.x, m_clipMax.x), std::min(quad.max.y, m_clipMax.y)};
            if (min.x >= max.x || min.y >= max.y) {
                return;
            }
            const auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
            const Math::Vector2f size = quad.max - quad.min;
            const Math::Vector2f from{(min.x - quad.min.x) / size.x, (min.y - quad.min.y) / size.y};
            const Math::Vector2f to{(max.x - quad.min.x) / size.x, (max.y - quad.min.y) / size.y};
            const Math::Vector2f uvMin = quad.uvMin;
            const Math::Vector2f uvMax = quad.uvMax;
            quad.uvMin = {lerp(uvMin.x, uvMax.x, from.x), lerp(uvMin.y, uvMax.y, from.y)};
            quad.uvMax = {lerp(uvMin.x, uvMax.x, to.x), lerp(uvMin.y, uvMax.y, to.y)};
            if (quad.top != quad.bottom) {
                const Math::LinearColor top = quad.top;
                const Math::LinearColor bottom = quad.bottom;
                const auto mix = [&](float t) {
                    return Math::LinearColor{lerp(top.r, bottom.r, t), lerp(top.g, bottom.g, t), lerp(top.b, bottom.b, t),
                                             lerp(top.a, bottom.a, t)};
                };
                quad.top = mix(from.y);
                quad.bottom = mix(to.y);
            }
            quad.min = min;
            quad.max = max;
        }
        const auto vertex = [&](Math::Vector2f position, Math::Vector2f uv, Math::LinearColor color) {
            return Vertex{position, uv, color, position - quad.center, quad.feather, quad.shadowOffset, quad.shape, 1.0f};
        };
        const Vertex topLeft = vertex(quad.min, quad.uvMin, quad.top);
        const Vertex topRight = vertex({quad.max.x, quad.min.y}, {quad.uvMax.x, quad.uvMin.y}, quad.top);
        const Vertex bottomLeft = vertex({quad.min.x, quad.max.y}, {quad.uvMin.x, quad.uvMax.y}, quad.bottom);
        const Vertex bottomRight = vertex(quad.max, quad.uvMax, quad.bottom);
        const Vertex corners[] = {topLeft, topRight, bottomRight, topLeft, bottomRight, bottomLeft};
        PushVertices(quad.texture, corners);
    }

    void DrawList::AddRect(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color) {
        const Math::Vector2f uv = m_font->GetSolidUV();
        AddQuad({.min = min, .max = max, .uvMin = uv, .uvMax = uv, .top = color, .bottom = color});
    }

    void DrawList::AddRectOutline(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float thickness) {
        AddRect(min, {max.x, min.y + thickness}, color);
        AddRect({min.x, max.y - thickness}, max, color);
        AddRect({min.x, min.y + thickness}, {min.x + thickness, max.y - thickness}, color);
        AddRect({max.x - thickness, min.y + thickness}, {max.x, max.y - thickness}, color);
    }

    void DrawList::AddShape(Math::Vector2f min, Math::Vector2f max, Math::LinearColor top, Math::LinearColor bottom,
                            const Shape& shape, float margin, float feather, float shadowOffset) {
        if (min.x >= max.x || min.y >= max.y || (top.a <= 0.0f && bottom.a <= 0.0f)) {
            return;
        }
        const Math::Vector2f uv = m_font->GetSolidUV();
        const Math::Vector2f grow{margin, margin};
        AddQuad({.min = min - grow, .max = max + grow, .uvMin = uv, .uvMax = uv, .top = top, .bottom = bottom, .shape = shape,
                 .center = (min + max) * 0.5f, .feather = feather, .shadowOffset = shadowOffset});
    }

    namespace {
        Shape RoundedShape(Math::Vector2f min, Math::Vector2f max, float radius, float border) {
            const Math::Vector2f half = (max - min) * 0.5f;
            const float largest = std::min(half.x, half.y);
            return {half, std::clamp(radius, -largest, largest), std::max(0.0f, border)};
        }
    }

    void DrawList::AddRoundedRect(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius) {
        if (radius == 0.0f) {
            AddRect(min, max, color);
            return;
        }
        AddRoundedRect(min, max, color, color, radius);
    }

    void DrawList::AddRoundedRect(Math::Vector2f min, Math::Vector2f max, Math::LinearColor top, Math::LinearColor bottom,
                                  float radius) {
        AddShape(min, max, top, bottom, RoundedShape(min, max, radius, 0.0f), 0.5f, 1.0f);
    }

    void DrawList::AddTopHighlight(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius) {
        if (min.x >= max.x || min.y >= max.y || color.a <= 0.0f) {
            return;
        }
        const Math::Vector2f uv = m_font->GetSolidUV();
        Math::LinearColor faded = color;
        faded.a = 0.0f;
        // Le contour entier, mais dessiné seulement sur une bande en haut.
        const float band = std::min(std::max(std::abs(radius), 1.0f), max.y - min.y);
        AddQuad({.min = {min.x - 0.5f, min.y - 0.5f}, .max = {max.x + 0.5f, min.y + band}, .uvMin = uv, .uvMax = uv,
                 .top = color, .bottom = faded, .shape = RoundedShape(min, max, radius, 1.0f), .center = (min + max) * 0.5f});
    }

    void DrawList::AddRoundedRectOutline(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius,
                                         float thickness) {
        if (radius == 0.0f) {
            AddRectOutline(min, max, color, thickness);
            return;
        }
        AddShape(min, max, color, color, RoundedShape(min, max, radius, thickness), 0.5f, 1.0f);
    }

    void DrawList::AddCircle(Math::Vector2f center, float radius, Math::LinearColor color) {
        const Math::Vector2f half{radius, radius};
        AddShape(center - half, center + half, color, color, {half, radius, 0.0f}, 0.5f, 1.0f);
    }

    void DrawList::AddCircleOutline(Math::Vector2f center, float radius, Math::LinearColor color, float thickness) {
        const Math::Vector2f half{radius, radius};
        AddShape(center - half, center + half, color, color, {half, radius, std::max(0.0f, thickness)}, 0.5f, 1.0f);
    }

    void DrawList::AddShadow(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius, float blur) {
        blur = std::max(1.0f, blur);
        AddShape(min, max, color, color, RoundedShape(min, max, radius, 0.0f), blur, 2.0f * blur);
    }

    void DrawList::AddDropShadow(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius, float blur,
                                 float offset) {
        blur = std::max(1.0f, blur);
        const Math::Vector2f down{0.0f, std::max(0.01f, offset)}; // 0 ne serait plus une ombre percée
        AddShape(min + down, max + down, color, color, RoundedShape(min, max, radius, 0.0f), blur, 2.0f * blur, -down.y);
    }

    void DrawList::AddInnerShadow(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius, float blur,
                                  float offset) {
        AddShape(min, max, color, color, RoundedShape(min, max, radius, 0.0f), 0.5f, std::max(1.0f, blur), std::max(0.01f, offset));
    }

    void DrawList::AddTriangle(Math::Vector2f a, Math::Vector2f b, Math::Vector2f c, Math::LinearColor color) {
        if (m_clipping) {
            // Pas de découpe partielle : un triangle (flèche, coche) est entier ou absent.
            const auto inside = [&](Math::Vector2f p) {
                return p.x >= m_clipMin.x && p.x <= m_clipMax.x && p.y >= m_clipMin.y && p.y <= m_clipMax.y;
            };
            if (!inside(a) || !inside(b) || !inside(c)) {
                return;
            }
        }
        const Math::Vector2f uv = m_font->GetSolidUV();
        Vertex triangle[3];
        triangle[0].position = a;
        triangle[1].position = b;
        triangle[2].position = c;
        for (Vertex& vertex : triangle) {
            vertex.uv = uv;
            vertex.color = color;
        }
        PushVertices(FontTexture, triangle);
    }

    void DrawList::AddArc(Math::Vector2f center, float radius, float from, float to, Math::LinearColor color, float thickness) {
        const float span = to - from;
        if (span == 0.0f || radius <= 0.0f || thickness <= 0.0f) {
            return;
        }
        const int segments = std::clamp(static_cast<int>(std::ceil(std::abs(span) * radius / 4.0f)), 2, 256);
        const float inner = std::max(0.0f, radius - thickness * 0.5f);
        const float outer = radius + thickness * 0.5f;
        Math::Vector2f previousInner = center + Math::Vector2f{std::cos(from), std::sin(from)} * inner;
        Math::Vector2f previousOuter = center + Math::Vector2f{std::cos(from), std::sin(from)} * outer;
        for (int i = 1; i <= segments; ++i) {
            const float angle = from + span * static_cast<float>(i) / static_cast<float>(segments);
            const Math::Vector2f direction{std::cos(angle), std::sin(angle)};
            const Math::Vector2f nextInner = center + direction * inner;
            const Math::Vector2f nextOuter = center + direction * outer;
            AddTriangle(previousInner, previousOuter, nextOuter, color);
            AddTriangle(previousInner, nextOuter, nextInner, color);
            previousInner = nextInner;
            previousOuter = nextOuter;
        }
    }

    void DrawList::AddLine(Math::Vector2f a, Math::Vector2f b, Math::LinearColor color, float thickness) {
        if (m_clipping) {
            // Découpe du segment (Liang-Barsky) au rectangle réduit de la demi-épaisseur : ses deux triangles
            // restent alors entiers dans le rectangle et ne sont pas écartés par AddTriangle.
            const float margin = thickness * 0.5f + 0.01f;
            const Math::Vector2f min{m_clipMin.x + margin, m_clipMin.y + margin};
            const Math::Vector2f max{m_clipMax.x - margin, m_clipMax.y - margin};
            const Math::Vector2f d = b - a;
            float t0 = 0.0f;
            float t1 = 1.0f;
            // Pour chaque bord : p * t <= q à l'intérieur.
            const float p[4] = {-d.x, d.x, -d.y, d.y};
            const float q[4] = {a.x - min.x, max.x - a.x, a.y - min.y, max.y - a.y};
            for (int i = 0; i < 4; ++i) {
                if (p[i] == 0.0f) {
                    if (q[i] < 0.0f) {
                        return; // parallèle au bord et dehors
                    }
                } else {
                    const float t = q[i] / p[i];
                    if (p[i] < 0.0f) {
                        t0 = std::max(t0, t);
                    } else {
                        t1 = std::min(t1, t);
                    }
                }
            }
            if (t0 > t1) {
                return;
            }
            const Math::Vector2f start = a;
            a = start + d * t0;
            b = start + d * t1;
        }
        const Math::Vector2f direction = b - a;
        const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y);
        if (length <= 0.0f) {
            return;
        }
        const float half = thickness * 0.5f / length;
        const Math::Vector2f normal{-direction.y * half, direction.x * half};
        AddTriangle(a + normal, b + normal, b - normal, color);
        AddTriangle(a + normal, b - normal, a - normal, color);
    }

    void DrawList::AddImage(Math::Vector2f min, Math::Vector2f max, TextureId texture, Math::LinearColor tint,
                            Math::Vector2f uvMin, Math::Vector2f uvMax) {
        if (min.x >= max.x || min.y >= max.y) {
            return; // rectangle vide (ou retourné) : rien à dessiner, et pas de division par zéro à la découpe
        }
        AddQuad({.min = min, .max = max, .uvMin = uvMin, .uvMax = uvMax, .top = tint, .bottom = tint, .texture = texture});
    }

    void DrawList::Append(const DrawList& other) {
        const std::span<const Vertex> vertices = other.m_vertices;
        for (const DrawCommand& command : other.m_commands) {
            PushVertices(command.texture, vertices.subspan(command.firstVertex, command.vertexCount));
        }
    }

    void DrawList::ApplyPerspective(std::size_t firstVertex, const Perspective& perspective) {
        for (std::size_t i = firstVertex; i < m_vertices.size(); ++i) {
            const Perspective::Projected projected = perspective.Project(m_vertices[i].position);
            m_vertices[i].position = projected.position;
            m_vertices[i].depth = projected.depth;
        }
    }

    template <typename Emit>
    Math::Vector2f DrawList::LayoutText(const Font& font, Math::Vector2f topLeft, std::string_view utf8, float pixelSize,
                                        Emit&& emit) {
        const float lineHeight = font.GetLineHeight() * pixelSize;
        const float baselineOffset = font.GetAscender() * pixelSize;

        Math::Vector2f pen{topLeft.x, topLeft.y + baselineOffset};
        float widest = 0.0f;
        int lines = 1;
        for (std::size_t index = 0; index < utf8.size();) {
            const char32_t codepoint = NextCodepoint(utf8, index);
            if (codepoint == U'\n') {
                widest = std::max(widest, pen.x - topLeft.x);
                pen = {topLeft.x, pen.y + lineHeight};
                ++lines;
                continue;
            }
            const Glyph* glyph = font.FindGlyph(codepoint);
            if (!glyph) {
                glyph = font.FindGlyph(ReplacementCharacter);
                if (!glyph) {
                    continue;
                }
            }
            if (glyph->visible) {
                emit(*glyph, pen);
            }
            pen.x += glyph->advance * pixelSize;
        }
        widest = std::max(widest, pen.x - topLeft.x);
        return {widest, lines * lineHeight};
    }

    Math::Vector2f DrawList::AddText(Math::Vector2f topLeft, std::string_view utf8, float pixelSize, Math::LinearColor color,
                                     TextSnap snap) {
        return AddText({m_font, FontTexture}, topLeft, utf8, pixelSize, color, snap);
    }

    Math::Vector2f DrawList::AddText(const FontRef& font, Math::Vector2f topLeft, std::string_view utf8, float pixelSize,
                                     Math::LinearColor color, TextSnap snap) {
        // Seul le début de ligne est calé en x : arrondir chaque lettre rendrait leurs écarts inégaux.
        const float shift = snap == TextSnap::Pixel ? std::round(topLeft.x) - topLeft.x : 0.0f;
        return LayoutText(*font.font, topLeft, utf8, pixelSize, [&](const Glyph& glyph, Math::Vector2f pen) {
            pen.x += shift;
            if (snap == TextSnap::Pixel) {
                pen.y = std::round(pen.y);
            }
            const Math::Vector2f min{pen.x + glyph.planeMin.x * pixelSize, pen.y + glyph.planeMin.y * pixelSize};
            const Math::Vector2f max{pen.x + glyph.planeMax.x * pixelSize, pen.y + glyph.planeMax.y * pixelSize};
            AddQuad({.min = min, .max = max, .uvMin = glyph.uvMin, .uvMax = glyph.uvMax, .top = color, .bottom = color,
                     .texture = font.texture});
        });
    }

    void DrawList::AddGlyph(const Glyph& glyph, Math::Vector2f origin, float pixelSize, Math::LinearColor color) {
        AddQuad({.min = origin + glyph.planeMin * pixelSize, .max = origin + glyph.planeMax * pixelSize, .uvMin = glyph.uvMin,
                 .uvMax = glyph.uvMax, .top = color, .bottom = color});
    }

    Math::Vector2f DrawList::MeasureText(std::string_view utf8, float pixelSize) const {
        return MeasureText(*m_font, utf8, pixelSize);
    }

    Math::Vector2f DrawList::MeasureText(const Font& font, std::string_view utf8, float pixelSize) {
        return LayoutText(font, {}, utf8, pixelSize, [](const Glyph&, Math::Vector2f) {});
    }
}
