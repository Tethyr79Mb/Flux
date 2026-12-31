#include "Renderer/SunShadows.hpp"

#include "Flux/Graphics/Camera.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Flux {
    namespace {
        // Carte d'ombres : 2 x 2 cascades de 2048 texels de côté (64 Mo en profondeur 32 bits).
        constexpr std::uint32_t ShadowCascadeResolution = 2048;
        constexpr std::uint32_t ShadowMapResolution = 2 * ShadowCascadeResolution;
        // Lectures par pixel de la pénombre des ombres du soleil (recherche des obstacles, puis filtre) : 16 sur la
        // configuration recommandée, 8 sur le minimum (bord un peu plus bruité avant l'anticrénelage).
        constexpr std::uint32_t ShadowTaps = 16;
        constexpr std::uint32_t ShadowTapsMinimum = 8;
        // Relief au loin (2 cascades côte à côte) : 4096 texels sur la configuration recommandée (128 Mo), 2048 sur le
        // minimum (32 Mo), reconnu à l'absence de mesh shaders (GTX 1060, RX 5700). De 200 m à 3 km, un texel fait
        // environ 2 m en 4096 ; de 3 à 40 km, environ 25 m.
        constexpr std::uint32_t TerrainShadowResolution = 4096;
        constexpr std::uint32_t TerrainShadowResolutionMinimum = 2048;
        // Une cascade du relief refaite au moins toutes les N images même immobile (tuiles arrivées), à tour de rôle.
        constexpr std::uint32_t TerrainRefreshFrames = 30;
        constexpr std::uint32_t TerrainRefreshFramesMinimum = 60;
        // Écart visé entre deux sommets du relief dans ses cartes d'ombre, en texels. À 2, une carte redessinée
        // comptait 3 à 3,6 millions de triangles de 2 à 4 texels (près de 2 ms sur une RX 7700 XT) ; à 4, quatre
        // fois moins, et le bord de l'ombre reste à quelques mètres près (6 m à 3 km, 86 m à 40 km).
        constexpr float TerrainShadowVertexTexels = 4.0f;
        // Même écart pour le sol des cascades proches, plus serré : ce sol est vu de près, une ombre trop grossière s'y
        // remarquerait (tache sur une bosse plus fine que l'écart). Sans lui, une tuile proche, découpée pour l'écran
        // (quelques centimètres entre deux sommets), était dessinée en pleine finesse dans la cascade de 60 à 200 m
        // (environ 20 cm par texel) : des triangles bien plus petits qu'un texel, que le GPU trace mal.
        constexpr float NearShadowVertexTexels = 2.0f;

        // La sphère touche le volume vu par la carte : le carré couvert, de casterDistance devant la tranche jusqu'à son
        // arrière. `beyond` : mètres de plus vers le soleil (obstacles aplatis, CastsShadow).
        bool InShadowVolume(const ShadowCascade& c, const Math::Vector3f& center, float radius, float beyond = 0.0f) {
            const auto& m = c.lightViewProjection.columns;
            const Math::Vector3f p = center;
            const float x = m[0][0] * p.x + m[1][0] * p.y + m[2][0] * p.z + m[3][0];
            const float y = m[0][1] * p.x + m[1][1] * p.y + m[2][1] * p.z + m[3][1];
            const float z = m[0][2] * p.x + m[1][2] * p.y + m[2][2] * p.z + m[3][2];
            const float side = radius / c.radius;
            const float depth = radius / c.depthRange;
            return std::abs(x) <= 1.0f + side && std::abs(y) <= 1.0f + side && z >= -depth - beyond / c.depthRange
                && z <= 1.0f + depth;
        }
    }

    std::expected<std::unique_ptr<SunShadows>, std::string> SunShadows::Create(RHI::Device& device) {
        std::unique_ptr<SunShadows> shadows(new SunShadows());
        auto shadowMap = device.CreateRenderTarget(RHI::Format::D32Float, {ShadowMapResolution, ShadowMapResolution}, true);
        if (!shadowMap) {
            return std::unexpected(shadowMap.error());
        }
        shadows->m_map = std::move(*shadowMap);
        const bool recommended = device.HasMeshShaders();
        shadows->m_terrainResolution = recommended ? TerrainShadowResolution : TerrainShadowResolutionMinimum;
        shadows->m_terrainRefreshFrames = recommended ? TerrainRefreshFrames : TerrainRefreshFramesMinimum;
        auto terrainShadowMap = device.CreateRenderTarget(RHI::Format::D32Float,
                                                          {2 * shadows->m_terrainResolution, shadows->m_terrainResolution}, true);
        if (!terrainShadowMap) {
            return std::unexpected(terrainShadowMap.error());
        }
        shadows->m_terrainMap = std::move(*terrainShadowMap);
        auto shadowSampler = device.CreateSampler({.filter = RHI::Filter::Linear, .mipFilter = RHI::Filter::Nearest,
                                                   .address = RHI::AddressMode::ClampToEdge, .compare = true});
        if (!shadowSampler) {
            return std::unexpected(shadowSampler.error());
        }
        shadows->m_sampler = std::move(*shadowSampler);
        auto shadowDepthSampler = device.CreateSampler({.filter = RHI::Filter::Nearest, .mipFilter = RHI::Filter::Nearest,
                                                        .address = RHI::AddressMode::ClampToEdge});
        if (!shadowDepthSampler) {
            return std::unexpected(shadowDepthSampler.error());
        }
        shadows->m_depthSampler = std::move(*shadowDepthSampler);
        shadows->m_taps = recommended ? ShadowTaps : ShadowTapsMinimum;
        return shadows;
    }

    void SunShadows::BindMaps(RHI::BindGroup& group, std::uint32_t mapSlot, std::uint32_t terrainMapSlot, std::uint32_t depthSlot,
                              std::uint32_t terrainDepthSlot) const {
        group.SetTexture(mapSlot, *m_map, *m_sampler);
        group.SetTexture(terrainMapSlot, *m_terrainMap, *m_sampler);
        group.SetTexture(depthSlot, *m_map, *m_depthSampler);
        group.SetTexture(terrainDepthSlot, *m_terrainMap, *m_depthSampler);
    }

    void SunShadows::Prepare(const Camera& camera, float aspect, const Math::Vector3f& toSun, std::uint32_t frame,
                             std::uint64_t computedTiles) {
        m_cascades = ComputeShadowCascades(camera, aspect, toSun, ShadowCascadeResolution, ShadowDepthDistance);
        m_receivers = ShadowReceivers(camera, aspect, toSun);
        ChooseCascades(camera, toSun, frame);
        ChooseTerrainCascades(camera, aspect, toSun, frame, computedTiles);
    }

    // Les cascades proches à chaque image ; les lointaines (FirstAlternateCascade et suivantes) une image sur deux, à
    // tour de rôle : l'ombre au-delà de 20 m suit à 30 images/s, sans perte de finesse, pour la moitié de leur coût
    // (les arbres surtout). Refaites tout de suite si le soleil a tourné ou si la caméra a sauté (téléportation,
    // changement de scène) : la carte gardée ne couvrirait plus la vue.
    void SunShadows::ChooseCascades(const Camera& camera, const Math::Vector3f& toSun, std::uint32_t frame) {
        constexpr std::size_t FirstAlternateCascade = 2;
        // Écart toléré entre la carte gardée et celle de l'image, en part de son rayon : le bord de la tranche, que
        // la sphère serre au plus près, peut en sortir d'autant (il lit alors la cascade suivante, SunVisibility).
        constexpr float KeptCascadeShift = 0.02f;
        m_keep = false;
        for (std::size_t c = 0; c < ShadowCascadeCount; ++c) {
            DrawnCascade& drawn = m_drawn[c];
            // Gardée seulement si elle couvre encore presque la même tranche : la carte est placée devant le regard,
            // tourner la caméra la déplace autant que d'avancer. Avant, seul le déplacement comptait : en tournant,
            // une image sur deux, le bord de la vue sortait de la carte gardée (et ses obstacles avaient été choisis
            // pour l'ancien regard), d'où des ombres qui apparaissaient et disparaissaient selon la direction.
            const Math::Vector3d moved = Math::Delta(drawn.eye, camera.position);
            const ShadowCascade kept = drawn.valid ? MoveShadowCascade(drawn.cascade, Math::Vector3f(moved)) : ShadowCascade{};
            const bool keep = c >= FirstAlternateCascade && drawn.valid && drawn.toSun == toSun
                           && kept.radius == m_cascades[c].radius
                           && Math::Length(kept.center - m_cascades[c].center) < KeptCascadeShift * kept.radius
                           && frame % 2 != c % 2;
            m_draw[c] = !keep;
            if (keep) {
                m_cascades[c] = kept;
                m_keep = true;
            } else {
                drawn = {true, m_cascades[c], camera.position, toSun};
            }
        }
    }

    // Le relief au loin change peu d'une image à l'autre : sa carte est gardée (recalée sur la caméra) tant que la
    // caméra reste dans la marge du carré dessiné (ComputeTerrainShadowCascades : 10 %) et que
    // le soleil n'a pas tourné de plus d'un quart de texel au bout des obstacles. Les deux cascades sont refaites à tour
    // de rôle toutes les m_terrainRefreshFrames images, seulement si des tuiles sont arrivées ou affinées entre-temps.
    void SunShadows::ChooseTerrainCascades(const Camera& camera, float aspect, const Math::Vector3f& toSun, std::uint32_t frame,
                                           std::uint64_t computedTiles) {
        const auto fresh = ComputeTerrainShadowCascades(camera, aspect, toSun, m_terrainResolution);
        // Redessin obligé (carte qui ne couvre plus la vue, soleil tourné) ou souhaité (rafraîchi à intervalle, pour les
        // tuiles arrivées ou affinées). Tourner la caméra ne demande rien : la carte ne dépend pas du regard. Les
        // souhaités passent un à la fois, et seulement les images sans redessin obligé : redessiner les deux cartes la
        // même image coûtait plus d'1 ms d'un coup (3 à 4 ms attendues sur une GTX 1060).
        std::array<bool, TerrainShadowCascadeCount> must{};
        std::array<bool, TerrainShadowCascadeCount> want{};
        std::array<ShadowCascade, TerrainShadowCascadeCount> moved{};
        for (std::size_t t = 0; t < TerrainShadowCascadeCount; ++t) {
            const DrawnCascade& drawn = m_drawnTerrain[t];
            if (!drawn.valid || drawn.cascade.radius != fresh[t].radius) {
                must[t] = true;
                continue;
            }
            moved[t] = MoveShadowCascade(drawn.cascade, Math::Vector3f(Math::Delta(drawn.eye, camera.position)));
            const float sunTurn = Math::Length(Math::Cross(drawn.toSun, toSun));
            must[t] = Math::Length(moved[t].center - fresh[t].center) >= 0.05f * fresh[t].radius
                   || sunTurn >= 0.25f * fresh[t].texelSize / TerrainShadowCasterDistance;
            const std::uint64_t phase = frame + t * (m_terrainRefreshFrames / 2);
            want[t] = phase % m_terrainRefreshFrames == 0 && drawn.computedTiles != computedTiles;
        }
        bool busy = std::ranges::any_of(must, [](bool m) { return m; });
        m_keepTerrain = false;
        for (std::size_t i = 0; i < TerrainShadowCascadeCount; ++i) {
            // Priorité alternée d'une image à l'autre : en rotation continue, les deux cartes suivent à tour de rôle.
            const std::size_t t = (i + frame) % TerrainShadowCascadeCount;
            bool draw = must[t];
            if (!draw && want[t] && !busy) {
                draw = true;
                busy = true;
            }
            m_drawTerrain[t] = draw;
            if (draw) {
                m_terrainCascades[t] = fresh[t];
                m_drawnTerrain[t] = {true, fresh[t], camera.position, toSun, computedTiles};
            } else {
                m_terrainCascades[t] = moved[t];
                m_keepTerrain = true;
            }
        }
    }

    // L'entité fait une ombre visible dans la cascade : dans son volume (prolongé jusqu'à ShadowFlattenDistance vers le
    // soleil, ces obstacles aplatis devant tout), son ombre peut tomber dans la tranche vue, et pas plus petite que
    // quelques texels (au loin, un objet de quelques centimètres ne ferait qu'un point flou de la carte : il n'y est
    // pas dessiné). Avant, un obstacle à plus de ShadowCasterDistance du centre de la carte, placée devant le regard,
    // n'y était pas : l'ombre d'une tour à 350 m apparaissait ou disparaissait selon la direction de la caméra.
    bool SunShadows::CastsShadow(const Math::Vector3f& center, float radius, std::size_t cascade) const {
        constexpr float MinTexels = 1.5f; // rayon, en texels de la carte
        return radius >= MinTexels * m_cascades[cascade].texelSize
            && InShadowVolume(m_cascades[cascade], center, radius, ShadowFlattenDistance - ShadowDepthDistance)
            && m_receivers.Reaches(center, radius, ShadowFlattenDistance, cascade);
    }

    bool SunShadows::TileCastsShadow(const Math::Vector3f& center, float radius, std::size_t cascade) const {
        if (cascade < ShadowCascadeCount) {
            return m_draw[cascade] && InShadowVolume(m_cascades[cascade], center, radius)
                && m_receivers.Reaches(center, radius, ShadowCasterDistance, cascade);
        }
        const std::size_t t = cascade - ShadowCascadeCount;
        if (!m_drawTerrain[t] || !InShadowVolume(m_terrainCascades[t], center, radius)) {
            return false;
        }
        // Sans regarder le champ : l'ombre (segment de la tuile jusqu'à TerrainShadowCasterDistance à l'opposé du
        // soleil) passe dans la sphère que couvre la carte autour de la caméra. La carte ne dépend pas du regard et
        // n'est pas redessinée quand la caméra tourne.
        const Math::Vector3f away = m_receivers.GetToSun() * -1.0f;
        const float along = std::clamp(-Math::Dot(center, away), 0.0f, TerrainShadowCasterDistance);
        const float reach = m_terrainCascades[t].radius + radius;
        return Math::Dot(center + away * along, center + away * along) <= reach * reach;
    }

    bool SunShadows::CastsAnyShadow(const Math::Vector3f& center, float radius) const {
        for (std::size_t c = 0; c < ShadowCascadeCount; ++c) {
            if (CastsShadow(center, radius, c)) {
                return true;
            }
        }
        return false;
    }

    float SunShadows::GetVertexSpacing(std::size_t cascade) const {
        return cascade < ShadowCascadeCount ? NearShadowVertexTexels * m_cascades[cascade].texelSize
                                            : TerrainShadowVertexTexels * m_terrainCascades[cascade - ShadowCascadeCount].texelSize;
    }

    float SunShadows::GetTerrainVertexSpacing(double distance) const {
        const std::size_t t = distance < static_cast<double>(TerrainShadowCascadeEnds[0]) ? 0 : 1;
        return GetVertexSpacing(ShadowCascadeCount + t);
    }

    RHI::RenderPassDesc SunShadows::GetPassDesc() const {
        // Une cascade gardée (ChooseCascades) : la carte n'est pas effacée, seulement les cascades redessinées.
        return {.clearColor = {}, .depth = m_map.get(), .clearDepth = 1.0f, .color = false, .loadDepth = m_keep};
    }

    void SunShadows::BeginCascade(RHI::CommandList& commands, std::uint32_t cascade) const {
        // Colonne cascade % 2, ligne cascade / 2 de la carte.
        const std::int32_t x = static_cast<std::int32_t>((cascade % 2) * ShadowCascadeResolution);
        const std::int32_t y = static_cast<std::int32_t>((cascade / 2) * ShadowCascadeResolution);
        constexpr auto size = static_cast<float>(ShadowCascadeResolution);
        commands.SetViewport({static_cast<float>(x), static_cast<float>(y), size, size});
        commands.SetScissor({x, y, ShadowCascadeResolution, ShadowCascadeResolution});
        if (m_keep) {
            commands.ClearDepth({x, y, ShadowCascadeResolution, ShadowCascadeResolution}, 1.0f);
        }
    }

    bool SunShadows::IsTerrainPending() const {
        return std::ranges::any_of(m_drawTerrain, [](bool draw) { return draw; });
    }

    RHI::RenderPassDesc SunShadows::GetTerrainPassDesc() const {
        return {.clearColor = {}, .depth = m_terrainMap.get(), .clearDepth = 1.0f, .color = false, .loadDepth = m_keepTerrain};
    }

    void SunShadows::BeginTerrainCascade(RHI::CommandList& commands, std::uint32_t t) const {
        // Colonne t de la carte.
        const std::uint32_t size = m_terrainResolution;
        const std::int32_t x = static_cast<std::int32_t>(t * size);
        commands.SetViewport({static_cast<float>(x), 0.0f, static_cast<float>(size), static_cast<float>(size)});
        commands.SetScissor({x, 0, size, size});
        if (m_keepTerrain) {
            commands.ClearDepth({x, 0, size, size}, 1.0f);
        }
    }
}
