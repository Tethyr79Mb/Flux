#include "Flux/Assets/Model.hpp"

#include <algorithm>
#include <cmath>

namespace Flux {
    std::optional<ModelHit> RaycastModel(const ModelData& model, const Math::Vector3f& origin, const Math::Vector3f& direction) {
        // Möller-Trumbore, primitive par primitive pour connaître le matériau du triangle touché.
        std::optional<ModelHit> best;
        float bestDistance = INFINITY;
        const std::size_t vertexCount = model.vertices.size();
        for (const ModelPrimitive& primitive : model.primitives) {
            const std::size_t end = std::min<std::size_t>(primitive.firstIndex + primitive.indexCount, model.indices.size());
            for (std::size_t i = primitive.firstIndex; i + 3 <= end; i += 3) {
                const std::uint32_t i0 = model.indices[i];
                const std::uint32_t i1 = model.indices[i + 1];
                const std::uint32_t i2 = model.indices[i + 2];
                if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) {
                    continue;
                }
                const Math::Vector3f& a = model.vertices[i0].position;
                const Math::Vector3f edge1 = model.vertices[i1].position - a;
                const Math::Vector3f edge2 = model.vertices[i2].position - a;
                const Math::Vector3f p = Math::Cross(direction, edge2);
                const float determinant = Math::Dot(edge1, p);
                if (std::abs(determinant) < 1.0e-12f) {
                    continue; // rayon parallèle au triangle (ou triangle plat)
                }
                const float inverse = 1.0f / determinant;
                const Math::Vector3f s = origin - a;
                const float u = Math::Dot(s, p) * inverse;
                if (u < 0.0f || u > 1.0f) {
                    continue;
                }
                const Math::Vector3f q = Math::Cross(s, edge1);
                const float v = Math::Dot(direction, q) * inverse;
                if (v < 0.0f || u + v > 1.0f) {
                    continue;
                }
                const float t = Math::Dot(edge2, q) * inverse;
                if (t >= 0.0f && t < bestDistance) {
                    bestDistance = t;
                    best = ModelHit{t, primitive.material};
                }
            }
        }
        return best;
    }
}
