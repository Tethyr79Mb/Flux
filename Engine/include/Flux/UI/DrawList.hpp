#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Color.hpp"
#include "Flux/Math/Vector2.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Flux::UI {
    class Font;
    class Perspective;
    struct Glyph;

    // Forme arrondie dessinée par le shader (champ de distance) : rectangle aux coins arrondis, cercle, contour, ombre.
    // halfSize.x 0 : pas de forme, le quad est dessiné tel quel (texte, rectangles droits, images).
    struct Shape
    {
        Math::Vector2f halfSize; // demi-taille de la forme, pixels
        float radius = 0.0f;     // rayon des coins (min(halfSize) : cercle ou pilule) ; négatif : pans coupés de -radius
        float border = 0.0f;     // épaisseur du contour, vers l'intérieur ; 0 : plein
    };

    // Doit correspondre à VertexInput dans shaders/Overlay.slang.
    struct Vertex
    {
        Math::Vector2f position; // pixels, origine en haut à gauche
        Math::Vector2f uv;
        Math::LinearColor color;
        Math::Vector2f local;    // position par rapport au centre de la forme (pixels)
        float feather = 1.0f;    // largeur du bord adouci : 1 pixel (anticrénelage) ; plus pour une ombre floue
        // Décalage vertical d'une ombre (0 : pas une ombre décalée). Positif : ombre intérieure, le haut de la forme fait de
        // l'ombre dans le creux. Négatif : ombre portée, percée de la forme qui la fait (rien ne transparaît dessous).
        float shadowOffset = 0.0f;
        Shape shape;
        // Profondeur (Perspective) : 1 dans le plan de l'écran. Le GPU s'en sert pour que textes et images penchés ne se plient
        // pas le long de la diagonale de leurs deux triangles.
        float depth = 1.0f;
    };

    // Texture échantillonnée par une primitive : 0 est l'atlas de la police (texte et rectangles pleins),
    // les autres viennent de Renderer::LoadTexture (images).
    using TextureId = std::uint32_t;
    inline constexpr TextureId FontTexture = 0;

    // Texture chargée : de quoi la dessiner à sa taille. Une partie d'une planche (vignettes) a size à la taille de la
    // partie, et son rectangle dans la texture en uvMin / uvMax.
    struct TextureInfo
    {
        TextureId id = FontTexture;
        Math::Vector2i size; // pixels
        Math::Vector2f uvMin{0.0f, 0.0f};
        Math::Vector2f uvMax{1.0f, 1.0f};
    };

    // Police chargée pour la liste : la police et la texture de son atlas. Celle de l'interface est FontTexture ;
    // les autres viennent de Renderer::LoadFont (textes de la scène dans une police du projet).
    struct FontRef
    {
        const Font* font = nullptr;
        TextureId texture = FontTexture;
    };

    // Calage d'un texte. Pixel : ligne de base et début de ligne sur un pixel entier, pour des petits textes nets. Free : où
    // il est demandé, pour un texte qui suit un point du monde (calé, il avancerait par à-coups d'un pixel) ou qui est incliné.
    enum class TextSnap : std::uint8_t { Pixel, Free };

    // Suite de sommets consécutifs qui utilisent la même texture : un appel de dessin chacune.
    struct DrawCommand
    {
        TextureId texture = FontTexture;
        std::uint32_t firstVertex = 0;
        std::uint32_t vertexCount = 0;
    };

    // Liste de primitives 2D reconstruite à chaque frame : rectangles, texte et images. Les primitives qui se suivent
    // avec la même texture forment une seule commande (un seul appel de dessin) : du texte et des rectangles, quel
    // que soit leur nombre, n'en font qu'une.
    class FLUX_API DrawList {
        public:
        explicit DrawList(const Font& font);

        // Vide la liste et retire le rectangle de découpe.
        void Clear();

        // Tout ce qui est ajouté ensuite est découpé à ce rectangle (côté CPU : un seul appel de dessin reste possible).
        void SetClipRect(Math::Vector2f min, Math::Vector2f max);
        void ResetClipRect();
        // Découpe provisoire à l'intérieur de celle en cours, que PopClipRect rétablit.
        void PushClipRect(Math::Vector2f min, Math::Vector2f max);
        void PopClipRect();

        void AddRect(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color);
        // Contour intérieur au rectangle, d'épaisseur thickness pixels.
        void AddRectOutline(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float thickness = 1.0f);
        // Triangle plein (flèches, coches) ; omis s'il dépasse du rectangle de découpe (pas de découpe partielle).
        void AddTriangle(Math::Vector2f a, Math::Vector2f b, Math::Vector2f c, Math::LinearColor color);
        // Segment épais (thickness pixels) ; avec un rectangle de découpe, seule sa partie intérieure est dessinée.
        void AddLine(Math::Vector2f a, Math::Vector2f b, Math::LinearColor color, float thickness = 1.0f);
        // Arc de cercle épais (jauges du HUD), de l'angle from à l'angle to en radians : 0 vers la droite, positif
        // dans le sens des aiguilles d'une montre (y vers le bas). Triangles sans anticrénelage, un segment tous les
        // 4 pixels environ ; avec un rectangle de découpe, les morceaux qui en dépassent sont omis (AddTriangle).
        void AddArc(Math::Vector2f center, float radius, float from, float to, Math::LinearColor color, float thickness = 1.0f);
        // Rectangle aux coins arrondis (radius pixels ; négatif, ici et dans les suivants : coins coupés en biais), bords
        // anticrénelés ; thickness > 0 : contour seul, vers
        // l'intérieur. Découpé au rectangle de découpe comme un rectangle plein.
        void AddRoundedRect(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius);
        void AddRoundedRectOutline(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius,
                                   float thickness = 1.0f);
        // Idem en dégradé vertical, de top à bottom.
        void AddRoundedRect(Math::Vector2f min, Math::Vector2f max, Math::LinearColor top, Math::LinearColor bottom, float radius);
        // Arête éclairée : un trait d'un pixel le long du bord haut, qui s'éteint sur les côtés dans l'arrondi des coins.
        void AddTopHighlight(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius);
        void AddCircle(Math::Vector2f center, float radius, Math::LinearColor color);
        void AddCircleOutline(Math::Vector2f center, float radius, Math::LinearColor color, float thickness = 1.0f);
        // Ombre (ou halo) floue de blur pixels autour du rectangle arrondi : dessinée avant lui, elle déborde de blur.
        void AddShadow(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius, float blur);
        // Ombre portée offset pixels plus bas, sans rien sous le rectangle : il peut être translucide.
        void AddDropShadow(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius, float blur, float offset);
        // Ombre dans un creux : du bord vers l'intérieur sur blur pixels, plus épaisse de offset pixels en haut.
        void AddInnerShadow(Math::Vector2f min, Math::Vector2f max, Math::LinearColor color, float radius, float blur, float offset);
        // Image (texture entière par défaut) étirée sur le rectangle, multipliée par tint (alpha compris) ;
        // découpée au rectangle de découpe comme un rectangle plein.
        void AddImage(Math::Vector2f min, Math::Vector2f max, TextureId texture, Math::LinearColor tint = {1.0f, 1.0f, 1.0f},
                      Math::Vector2f uvMin = {0.0f, 0.0f}, Math::Vector2f uvMax = {1.0f, 1.0f});
        // Ajoute tels quels les sommets d'une autre liste (panneaux assemblés dans leur ordre d'affichage).
        void Append(const DrawList& other);
        // Incline les sommets ajoutés depuis firstVertex (GetVertices().size() avant de dessiner le panneau). La découpe est
        // faite à plat, avant : elle penche avec le panneau.
        void ApplyPerspective(std::size_t firstVertex, const Perspective& perspective);

        // topLeft : coin haut-gauche de la première ligne ; '\n' passe à la ligne. Retourne la taille du texte.
        Math::Vector2f AddText(Math::Vector2f topLeft, std::string_view utf8, float pixelSize, Math::LinearColor color,
                               TextSnap snap = TextSnap::Pixel);
        Math::Vector2f MeasureText(std::string_view utf8, float pixelSize) const;
        // Un glyphe de la police de la liste (pictogramme, Font::FindIcon), sa ligne de base commençant à origin.
        void AddGlyph(const Glyph& glyph, Math::Vector2f origin, float pixelSize, Math::LinearColor color);
        // Idem dans une autre police (font.font non nul). Son atlas est une autre texture : le texte coupe la
        // commande en cours, un appel de dessin de plus par changement de police.
        Math::Vector2f AddText(const FontRef& font, Math::Vector2f topLeft, std::string_view utf8, float pixelSize,
                               Math::LinearColor color, TextSnap snap = TextSnap::Pixel);
        static Math::Vector2f MeasureText(const Font& font, std::string_view utf8, float pixelSize);

        std::span<const Vertex> GetVertices() const { return m_vertices; }
        std::span<const DrawCommand> GetCommands() const { return m_commands; }
        const Font& GetFont() const { return *m_font; }

        private:
        // Parcourt le texte ; emit(glyphe, coin haut-gauche du glyphe) est appelé pour chaque glyphe visible.
        template <typename Emit>
        static Math::Vector2f LayoutText(const Font& font, Math::Vector2f topLeft, std::string_view utf8, float pixelSize,
                                         Emit&& emit);

        struct Quad
        {
            Math::Vector2f min;
            Math::Vector2f max;
            Math::Vector2f uvMin;
            Math::Vector2f uvMax;
            Math::LinearColor top;
            Math::LinearColor bottom;
            TextureId texture = FontTexture;
            Shape shape{};
            Math::Vector2f center{}; // de la forme, à l'écran
            float feather = 1.0f;
            float shadowOffset = 0.0f;
        };
        void AddQuad(Quad quad);
        // Forme qui remplit min-max ; le quad déborde de margin pixels (bord adouci, ombre).
        void AddShape(Math::Vector2f min, Math::Vector2f max, Math::LinearColor top, Math::LinearColor bottom, const Shape& shape,
                      float margin, float feather, float shadowOffset = 0.0f);
        // Ajoute des sommets à la commande en cours, ou en ouvre une si la texture change.
        void PushVertices(TextureId texture, std::span<const Vertex> vertices);

        const Font* m_font;
        std::vector<Vertex> m_vertices;
        std::vector<DrawCommand> m_commands;
        struct Clip
        {
            bool active = false;
            Math::Vector2f min;
            Math::Vector2f max;
        };
        std::vector<Clip> m_clipStack;
        bool m_clipping = false;
        Math::Vector2f m_clipMin;
        Math::Vector2f m_clipMax;
    };
}
