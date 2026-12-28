#pragma once

#include "Flux/Math/Color.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Renderer/ModelCache.hpp"

#include <array>
#include <cstdint>
#include <memory>

namespace Flux {
    // Ce que partagent les classes qui dessinent avec shaders/Mesh.slang (MeshRenderer, Planetology::TreeRenderer).

    // Doit correspondre à DrawParams dans shaders/Mesh.slang : le matériau d'une primitive, envoyé avec chaque lot
    // (MeshRenderer::ModelBatch). Ce qui est propre à chaque entité (teinte, émissif, métal, rugosité) est dans ses DrawData.
    struct MeshDrawParams
    {
        Math::LinearColor color;
        Math::LinearColor emissive;
        std::uint32_t cascade;
        float alphaCutoff;
        std::uint32_t transparent;
        float metallic;
        float roughness;
        float normalScale;
        float occlusionStrength;
        std::uint32_t material; // arbres (vertexTree) : GpuMaterial::index de la primitive
        std::uint32_t draw;     // arbres : DrawData neutre
        std::array<float, 3> padding;
    };
    static_assert(sizeof(MeshDrawParams) == 80);

    // Pipelines d'un type de sommets (statique ou animé).
    struct MeshPipelines
    {
        // Ombres : profondeur vue du soleil, sans programme de pixel sauf pour le seuil d'alpha.
        std::unique_ptr<RHI::Pipeline> shadow;             // faces tournées vers le soleil seules
        std::unique_ptr<RHI::Pipeline> shadowDoubleSided;  // les deux faces
        std::unique_ptr<RHI::Pipeline> shadowMasked;       // les deux faces, pixels sous le seuil d'alpha jetés
        std::unique_ptr<RHI::Pipeline> opaque;            // faces arrière éliminées, aucun pixel jeté
        std::unique_ptr<RHI::Pipeline> opaqueDoubleSided;  // faces arrière gardées, aucun pixel jeté
        std::unique_ptr<RHI::Pipeline> masked;             // seuil d'alpha, faces arrière éliminées
        std::unique_ptr<RHI::Pipeline> maskedDoubleSided;  // seuil d'alpha, faces arrière gardées
        std::unique_ptr<RHI::Pipeline> transparent;        // mélange alpha, profondeur lue mais pas écrite
        std::unique_ptr<RHI::Pipeline> transparentBack;    // idem, faces arrière seules (double face : avant les faces avant)
        std::unique_ptr<RHI::Pipeline> transparentDepth;   // eau seulement : transparent, profondeur écrite (OceanSurface::IsCrossing)
        std::unique_ptr<RHI::Pipeline> glass;              // verre (GpuMaterial::glass) : fond filtré par sa transmittance
        std::unique_ptr<RHI::Pipeline> glassBack;          // idem, faces arrière seules
        std::unique_ptr<RHI::Pipeline> geometryOnly;       // sol des planètes : pixel presque vide, pour la mesure
        // Arbres : pré-passe de profondeur du seuil d'alpha (masked n'éclaire ensuite que la même profondeur).
        std::unique_ptr<RHI::Pipeline> depthMasked;        // faces arrière éliminées
        std::unique_ptr<RHI::Pipeline> depthMaskedDoubleSided;
        // Capture d'une sonde de reflets (vertexProbe, fragmentProbe), couleur et profondeur seules. Vue en miroir
        // (faces d'une texture cube) : les faces avant d'un objet y tournent dans l'autre sens, d'où Front éliminé.
        std::unique_ptr<RHI::Pipeline> probe;
        std::unique_ptr<RHI::Pipeline> probeDoubleSided;

        const RHI::Pipeline& GetShadow(const GpuMaterial& material) const {
            return material.alphaCutoff > 0.0f ? *shadowMasked : material.doubleSided ? *shadowDoubleSided : *shadow;
        }
        // fading : en fondu entre deux niveaux de détail, par le pipeline à seuil d'alpha (seul à avoir le discard).
        const RHI::Pipeline& GetOpaque(const GpuMaterial& material, bool fading = false) const {
            if (material.alphaCutoff > 0.0f || fading) {
                return material.doubleSided ? *maskedDoubleSided : *masked;
            }
            return material.doubleSided ? *opaqueDoubleSided : *opaque;
        }
    };

    // Relie ce qui change d'un appel à l'autre (pipeline, sommets, groupes), seulement quand il le faut.
    struct MeshBindState
    {
        static constexpr std::uint32_t NoPage = ~0u;
        const RHI::Pipeline* pipeline = nullptr;
        std::uint32_t page = NoPage; // page de géométrie liée (NoPage : aucune, ou les sommets d'autre chose)
        const RHI::BindGroup* group = nullptr;
        bool frameBound = false;

        // Pipeline, puis groupes 1 (données de l'image, MeshRenderer) et 2 (tables des modèles, ModelCache).
        void Bind(RHI::CommandList& commands, const RHI::Pipeline& next, const RHI::BindGroup& frame, const RHI::BindGroup& scene) {
            if (&next != pipeline) {
                // Autre pipeline : ses groupes sont reliés, sans compter sur la compatibilité des layouts.
                pipeline = &next;
                group = nullptr;
                frameBound = false;
                commands.BindPipeline(next);
            }
            if (!frameBound) {
                frameBound = true;
                commands.SetBindGroup(1, frame);
                commands.SetBindGroup(2, scene);
            }
        }
        // Groupe 0 : les images du sol, ou le groupe neutre (modèles, arbres).
        void BindGround(RHI::CommandList& commands, const RHI::BindGroup& ground) {
            if (group != &ground) {
                group = &ground;
                commands.SetBindGroup(0, ground);
            }
        }
    };
}
