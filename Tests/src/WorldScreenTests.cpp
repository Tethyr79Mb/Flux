// Écrans posés dans la scène (WorldScreenComponent) : taille de leur texture selon leurs proportions, rectangle qui
// les montre (face vers +z, image à l'endroit, lumière propre en cd/m²), sauvegarde du composant.
#include "Check.hpp"

#include "Flux/Scene/ComponentRegistry.hpp"
#include "Flux/Scene/Components/Interface.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/Scene/SceneSerializer.hpp"
#include "Renderer/WorldScreenRenderer.hpp"
#include "Scene/Photometry.hpp"

#include <cmath>

using namespace Flux;
using Math::Vector2i;

namespace {
    bool RunPixelSizeTests() {
        // Lignes demandées, colonnes selon les proportions.
        CHECK((WorldScreenRenderer::GetPixelSize({.width = 0.4f, .height = 0.2f, .resolution = 256}) == Vector2i{512, 256}));
        CHECK((WorldScreenRenderer::GetPixelSize({.width = 0.3f, .height = 0.4f, .resolution = 400}) == Vector2i{300, 400}));
        // Bornées : texte illisible en deçà, mémoire inutile au-delà, même pour un bandeau très large.
        CHECK((WorldScreenRenderer::GetPixelSize({.width = 1.0f, .height = 1.0f, .resolution = 8}) == Vector2i{64, 64}));
        CHECK((WorldScreenRenderer::GetPixelSize({.width = 1.0f, .height = 1.0f, .resolution = 100000}) == Vector2i{2048, 2048}));
        CHECK((WorldScreenRenderer::GetPixelSize({.width = 100.0f, .height = 0.01f, .resolution = 512}) == Vector2i{2048, 512}));
        // Taille nulle (réglage en cours dans l'inspecteur) : pas de division par zéro.
        const Vector2i flat = WorldScreenRenderer::GetPixelSize({.width = 0.0f, .height = 0.0f, .resolution = 128});
        CHECK(flat.x == 128 && flat.y == 128);
        return true;
    }

    bool RunQuadTests() {
        const ModelData quad = WorldScreenRenderer::BuildQuad({.width = 0.6f, .height = 0.2f, .luminance = 500.0f, .roughness = 0.3f});
        CHECK(quad.vertices.size() == 4 && quad.indices.size() == 6 && quad.primitives.size() == 1);
        CHECK(std::abs(quad.bounds.max.x - 0.3f) < 1.0e-6f && std::abs(quad.bounds.max.y - 0.1f) < 1.0e-6f);
        // Face vers +z, triangles dans le sens antihoraire vu de +z.
        for (std::size_t t = 0; t < quad.indices.size(); t += 3) {
            const Math::Vector3f a = quad.vertices[quad.indices[t]].position;
            const Math::Vector3f b = quad.vertices[quad.indices[t + 1]].position;
            const Math::Vector3f c = quad.vertices[quad.indices[t + 2]].position;
            const float z = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            CHECK(z > 0.0f);
        }
        // Image à l'endroit vue de face : le haut à gauche de l'interface (UV 0, 0) en haut à gauche (-x, +y).
        for (const ModelVertex& vertex : quad.vertices) {
            CHECK(vertex.normal.z == 1.0f);
            CHECK((vertex.uv.x == 0.0f) == (vertex.position.x < 0.0f));
            CHECK((vertex.uv.y == 0.0f) == (vertex.position.y > 0.0f));
        }
        // Une image émissive (remplacée par la texture de l'écran), la lumière du blanc en cd/m², vitre non métallique.
        const ModelMaterial& material = quad.materials.at(0);
        CHECK(material.emissiveImage == 0 && quad.images.size() == 1);
        CHECK(std::abs(material.emissive.r - Photometry::FromNits(500.0f)) < 1.0e-6f);
        CHECK(material.metallic == 0.0f && std::abs(material.roughness - 0.3f) < 1.0e-6f);
        return true;
    }

    bool RunSaveTests() {
        ComponentRegistry components;
        RegisterEngineComponents(components);
        Scene scene;
        const Entity screen = scene.CreateEntity("Écran radar");
        scene.Add<WorldScreenComponent>(screen, WorldScreenComponent{.file = "Interfaces/Radar.fluxui", .width = 0.25f,
                                                                     .height = 0.2f, .resolution = 384, .luminance = 400.0f});
        Scene loaded;
        CHECK(SceneSerializer::LoadFromString(loaded, components, SceneSerializer::SaveToString(scene, components)).has_value());
        const Entity copy = loaded.FindByName("Écran radar");
        const auto* component = copy != NullEntity ? loaded.TryGet<WorldScreenComponent>(copy) : nullptr;
        CHECK(component && component->file == "Interfaces/Radar.fluxui" && component->resolution == 384);
        CHECK(component->luminance == 400.0f && component->width == 0.25f && component->height == 0.2f);
        return true;
    }
}

bool RunWorldScreenTests() {
    return RunPixelSizeTests() && RunQuadTests() && RunSaveTests();
}
