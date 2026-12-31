// Lecture des modèles glTF (cgltf) : sommets, transformations des nœuds, matériaux, fichiers .gltf et .glb.
#include "Check.hpp"

#include "Flux/Assets/Model.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <meshoptimizer.h>

using namespace Flux;
using Math::Vector3f;

namespace {
    // PNG RGBA 3 x 2 (le même que dans ImageTests).
    constexpr std::array<std::uint8_t, 82> Png{
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
        0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06, 0x00, 0x00, 0x00, 0x9d, 0x74, 0x66, 0x1a, 0x00, 0x00, 0x00,
        0x19, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x0c, 0x19, 0xfe, 0x03, 0x49,
        0x20, 0x06, 0x82, 0xff, 0x0d, 0x40, 0x00, 0x00, 0x9c, 0x82, 0x0b, 0xf7, 0x3b, 0xc6, 0xd6, 0x9e, 0x00, 0x00,
        0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

    std::string Base64(const std::uint8_t* data, std::size_t size) {
        constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        for (std::size_t i = 0; i < size; i += 3) {
            const std::uint32_t chunk = (static_cast<std::uint32_t>(data[i]) << 16)
                                      | (i + 1 < size ? static_cast<std::uint32_t>(data[i + 1]) << 8 : 0u)
                                      | (i + 2 < size ? static_cast<std::uint32_t>(data[i + 2]) : 0u);
            out += alphabet[(chunk >> 18) & 63];
            out += alphabet[(chunk >> 12) & 63];
            out += i + 1 < size ? alphabet[(chunk >> 6) & 63] : '=';
            out += i + 2 < size ? alphabet[chunk & 63] : '=';
        }
        return out;
    }

    // Un triangle : positions (0,0,0) (1,0,0) (0,1,0), puis (option) normales +z, puis indices 16 bits 0 1 2.
    std::vector<std::uint8_t> TriangleBuffer(bool withNormals) {
        std::vector<float> floats{0, 0, 0, 1, 0, 0, 0, 1, 0};
        if (withNormals) {
            floats.insert(floats.end(), {0, 0, 1, 0, 0, 1, 0, 0, 1});
        }
        std::vector<std::uint8_t> bytes(floats.size() * sizeof(float));
        std::memcpy(bytes.data(), floats.data(), bytes.size());
        for (const int index : {0, 1, 2}) {
            bytes.push_back(static_cast<std::uint8_t>(index & 0xff));
            bytes.push_back(static_cast<std::uint8_t>(index >> 8));
        }
        bytes.resize((bytes.size() + 3) / 4 * 4, 0);
        return bytes;
    }

    // JSON glTF décrivant TriangleBuffer, avec le matériau 0 si extra déclare des matériaux. Accesseurs : 0 les indices, 1 les positions, 2 les normales.
    // buffer : suite de l'objet du buffer 0 (uri) ; node : propriétés du nœud ; extra : propriétés de premier niveau.
    std::string TriangleJson(bool withNormals, std::size_t bufferSize, const std::string& buffer, const std::string& node,
                             const std::string& extra) {
        const std::string indexView = withNormals ? "2" : "1";
        const std::string indexOffset = withNormals ? "72" : "36";
        std::string attributes = R"("POSITION": 1)";
        std::string accessors = R"({"bufferView": )" + indexView + R"(, "componentType": 5123, "count": 3, "type": "SCALAR"},
            {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]})";
        std::string views = R"({"buffer": 0, "byteOffset": 0, "byteLength": 36})";
        if (withNormals) {
            attributes += R"(, "NORMAL": 2)";
            accessors += R"(, {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"})";
            views += R"(, {"buffer": 0, "byteOffset": 36, "byteLength": 36})";
        }
        views += R"(, {"buffer": 0, "byteOffset": )" + indexOffset + R"(, "byteLength": 6})";
        // Le matériau 0 seulement s'il existe : un indice sans cible rend le fichier invalide.
        const std::string material = extra.find(R"("materials")") != std::string::npos ? R"(, "material": 0)" : "";
        return R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
            "nodes": [{"mesh": 0)" + node + R"(}],
            "meshes": [{"primitives": [{"attributes": {)" + attributes + R"(}, "indices": 0)" + material + R"(}]}],
            "accessors": [)" + accessors + R"(],
            "bufferViews": [)" + views + R"(],
            "buffers": [{"byteLength": )" + std::to_string(bufferSize) + buffer + R"(}])" + extra + "}";
    }

    bool Near(const Vector3f& a, const Vector3f& b) {
        return std::abs(a.x - b.x) < 1.0e-5f && std::abs(a.y - b.y) < 1.0e-5f && std::abs(a.z - b.z) < 1.0e-5f;
    }

    void WriteFile(const std::filesystem::path& path, const void* data, std::size_t size) {
        std::ofstream file(path, std::ios::binary);
        file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    }

    // .gltf texte, .bin à côté (nom accentué : chemins Unicode), image en data: URI, nœud déplacé et agrandi.
    bool RunTextGltfTests(const std::filesystem::path& directory) {
        const std::vector<std::uint8_t> buffer = TriangleBuffer(true);
        WriteFile(directory / Platform::PathFromUtf8("données é.bin"), buffer.data(), buffer.size());
        const std::string material = R"(, "materials": [{"name": "Peau", "pbrMetallicRoughness": {
                "baseColorFactor": [0.5, 0.25, 1, 1], "baseColorTexture": {"index": 0}},
                "alphaMode": "MASK", "alphaCutoff": 0.3, "doubleSided": true}],
            "textures": [{"source": 0}],
            "images": [{"uri": "data:image/png;base64,)" + Base64(Png.data(), Png.size()) + R"("}])";
        const std::string json = TriangleJson(true, buffer.size(), R"(, "uri": "donn%C3%A9es%20%C3%A9.bin")",
                                              R"(, "translation": [0, 0, 5], "scale": [2, 2, 2])", material);
        const std::filesystem::path path = directory / Platform::PathFromUtf8("modèle.gltf");
        WriteFile(path, json.data(), json.size());

        const auto model = LoadModelFile(path);
        if (!model) {
            std::printf("  %s\n", model.error().c_str());
        }
        CHECK(model);
        CHECK(model->vertices.size() == 3);
        CHECK(model->indices == (std::vector<std::uint32_t>{0, 1, 2}));
        CHECK(Near(model->vertices[0].position, {0, 0, 5}));
        CHECK(Near(model->vertices[1].position, {2, 0, 5}));
        CHECK(Near(model->vertices[2].position, {0, 2, 5}));
        CHECK(Near(model->vertices[1].normal, {0, 0, 1})); // l'échelle ne change pas la normale unitaire
        CHECK(Near(model->bounds.min, {0, 0, 5}) && Near(model->bounds.max, {2, 2, 5}));
        CHECK(model->primitives.size() == 1 && model->primitives[0].indexCount == 3 && model->primitives[0].material == 0);
        CHECK(model->materials.size() == 1);
        const ModelMaterial& skin = model->materials[0];
        CHECK(skin.name == "Peau");
        CHECK(skin.baseColor.r == 0.5f && skin.baseColor.g == 0.25f && skin.baseColor.b == 1.0f);
        CHECK(std::abs(skin.alphaCutoff - 0.3f) < 1.0e-6f && skin.doubleSided);
        CHECK(skin.baseColorImage == 0 && model->images.size() == 1);
        CHECK(model->images[0].size.x == 3 && model->images[0].size.y == 2);
        CHECK(model->warnings.empty());
        CHECK(!skin.blend);

        // Matériau transparent (BLEND) : mélangé, sans seuil ni avertissement.
        const std::string glass = R"(, "materials": [{"name": "Verre", "pbrMetallicRoughness": {
                "baseColorFactor": [0.6, 0.8, 1, 0.25]}, "alphaMode": "BLEND"}])";
        const std::string glassJson = TriangleJson(true, buffer.size(), R"(, "uri": "donn%C3%A9es%20%C3%A9.bin")", "", glass);
        WriteFile(directory / "verre.gltf", glassJson.data(), glassJson.size());
        const auto glassModel = LoadModelFile(directory / "verre.gltf");
        CHECK(glassModel && glassModel->materials.size() == 1);
        CHECK(glassModel->materials[0].blend && glassModel->materials[0].alphaCutoff == 0.0f);
        CHECK(glassModel->materials[0].baseColor.a == 0.25f && glassModel->warnings.empty());
        CHECK(glassModel->materials[0].emissive.r == 0.0f && glassModel->materials[0].emissiveImage == -1);
        CHECK(glassModel->materials[0].transmission == 0.0f);

        // Verre de Blender (Transmission, indice, volume) : transmis, donc mélangé ; distance infinie : pas d'absorption.
        const std::string clear = R"(, "extensionsUsed": ["KHR_materials_transmission", "KHR_materials_ior", "KHR_materials_volume"],
            "materials": [{"name": "Verriere", "pbrMetallicRoughness": {"baseColorFactor": [1, 0.5, 0.2, 1], "roughness": 0.05},
                "extensions": {"KHR_materials_transmission": {"transmissionFactor": 0.9},
                               "KHR_materials_ior": {"ior": 1.45},
                               "KHR_materials_volume": {"thicknessFactor": 0.02, "attenuationDistance": 0.5,
                                                        "attenuationColor": [0.8, 0.9, 1]}}}])";
        const std::string clearJson = TriangleJson(true, buffer.size(), R"(, "uri": "donn%C3%A9es%20%C3%A9.bin")", "", clear);
        WriteFile(directory / "verriere.gltf", clearJson.data(), clearJson.size());
        const auto clearModel = LoadModelFile(directory / "verriere.gltf");
        CHECK(clearModel && clearModel->materials.size() == 1);
        const ModelMaterial& canopy = clearModel->materials[0];
        CHECK(canopy.blend && std::abs(canopy.transmission - 0.9f) < 1.0e-6f && std::abs(canopy.ior - 1.45f) < 1.0e-6f);
        CHECK(std::abs(canopy.thickness - 0.02f) < 1.0e-6f && std::abs(canopy.attenuationDistance - 0.5f) < 1.0e-6f);
        CHECK(std::abs(canopy.attenuationColor.g - 0.9f) < 1.0e-6f && clearModel->warnings.empty());
        CHECK(skin.emissive.r == 0.0f && skin.emissive.g == 0.0f && skin.emissive.b == 0.0f);

        // Émissif : facteur multiplié par KHR_materials_emissive_strength.
        const std::string screen = R"(, "materials": [{"name": "Écran", "emissiveFactor": [1, 0.5, 0.25],
                "extensions": {"KHR_materials_emissive_strength": {"emissiveStrength": 4}}}])";
        const std::string screenJson = TriangleJson(true, buffer.size(), R"(, "uri": "donn%C3%A9es%20%C3%A9.bin")", "", screen);
        WriteFile(directory / "ecran.gltf", screenJson.data(), screenJson.size());
        const auto screenModel = LoadModelFile(directory / "ecran.gltf");
        CHECK(screenModel && screenModel->materials.size() == 1);
        const ModelMaterial& lit = screenModel->materials[0];
        CHECK(lit.emissive.r == 4.0f && lit.emissive.g == 2.0f && lit.emissive.b == 1.0f && lit.emissiveImage == -1);

        // Relief creusé : profondeur lue dans les extras, seulement avec une carte de normales (sa hauteur est dans
        // l'alpha), bornée.
        const auto parallax = [&](const char* name, const std::string& fields) {
            const std::string bark = R"(, "materials": [{"name": "Ecorce")" + fields + R"(}],
                "textures": [{"source": 0}],
                "images": [{"uri": "data:image/png;base64,)" + Base64(Png.data(), Png.size()) + R"("}])";
            const std::string barkJson = TriangleJson(true, buffer.size(), R"(, "uri": "donn%C3%A9es%20%C3%A9.bin")", "", bark);
            WriteFile(directory / name, barkJson.data(), barkJson.size());
            const auto barkModel = LoadModelFile(directory / name);
            return barkModel && barkModel->materials.size() == 1 ? barkModel->materials[0].parallaxDepth : -1.0f;
        };
        CHECK(parallax("ecorce.gltf", R"(, "normalTexture": {"index": 0}, "extras": {"parallaxDepth": 0.03})") == 0.03f);
        CHECK(parallax("ecorce-plate.gltf", R"(, "extras": {"parallaxDepth": 0.03})") == 0.0f);
        CHECK(parallax("ecorce-profonde.gltf", R"(, "normalTexture": {"index": 0}, "extras": {"parallaxDepth": 9})") == 0.25f);
        CHECK(parallax("ecorce-sans.gltf", R"(, "normalTexture": {"index": 0}, "extras": {"autre": 1})") == 0.0f);
        CHECK(skin.parallaxDepth == 0.0f);

        // À copier avec le .gltf : le .bin (l'image est intégrée).
        const auto files = ListModelFiles(path);
        CHECK(files && *files == std::vector<std::string>{"données é.bin"});
        return true;
    }

    // .glb (JSON et binaire dans un seul fichier), sans normales ni matériau, avec une symétrie.
    bool RunBinaryGltfTests(const std::filesystem::path& directory) {
        const std::vector<std::uint8_t> buffer = TriangleBuffer(false);
        // Zones du corps cachées par un vêtement, posées sur le nœud par Tools/Blender/vetement.py.
        std::string json = TriangleJson(false, buffer.size(), "",
                                        R"(, "scale": [-1, 1, 1], "extras": {"fluxCovers": "Buste Ventre"})", "");
        json.resize((json.size() + 3) / 4 * 4, ' ');

        std::vector<std::uint8_t> glb;
        const auto put32 = [&glb](std::uint32_t value) {
            for (int i = 0; i < 4; ++i) {
                glb.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
            }
        };
        put32(0x46546C67); // « glTF »
        put32(2);
        put32(static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + buffer.size()));
        put32(static_cast<std::uint32_t>(json.size()));
        put32(0x4E4F534A); // « JSON »
        glb.insert(glb.end(), json.begin(), json.end());
        put32(static_cast<std::uint32_t>(buffer.size()));
        put32(0x004E4942); // « BIN »
        glb.insert(glb.end(), buffer.begin(), buffer.end());
        const std::filesystem::path path = directory / "triangle.glb";
        WriteFile(path, glb.data(), glb.size());

        const auto model = LoadModelFile(path);
        if (!model) {
            std::printf("  %s\n", model.error().c_str());
        }
        CHECK(model);
        CHECK(model->vertices.size() == 3 && model->indices.size() == 3);
        // Miroir en x : le triangle est retourné pour rester dans le sens antihoraire vu de devant...
        const Vector3f a = model->vertices[model->indices[0]].position;
        const Vector3f b = model->vertices[model->indices[1]].position;
        const Vector3f c = model->vertices[model->indices[2]].position;
        CHECK(Near(a, {0, 0, 0}) && Near(b, {0, 1, 0}) && Near(c, {-1, 0, 0}));
        const Vector3f facing = Math::Cross(b - a, c - a);
        CHECK(facing.z > 0.0f);
        // ... et ses normales, calculées faute d'en avoir, pointent du même côté.
        CHECK(Near(model->vertices[0].normal, {0, 0, 1}));
        // Matériau blanc par défaut.
        CHECK(model->materials.size() == 1 && model->materials[0].baseColorImage == -1);
        CHECK(model->materials[0].baseColor.r == 1.0f && model->materials[0].alphaCutoff == 0.0f);
        CHECK(ListModelFiles(path) && ListModelFiles(path)->empty()); // .glb autonome
        CHECK(model->covers == "Buste Ventre");
        return true;
    }

    // EXT_meshopt_compression (gltfpack -c) : sommets et indices compressés par meshoptimizer, décodés au chargement.
    // Le buffer 1 (« fallback ») n'a pas de fichier : seules les vues décodées le remplissent.
    bool RunMeshoptTests(const std::filesystem::path& directory) {
        const std::array<float, 9> positions{0, 0, 0, 1, 0, 0, 0, 1, 0};
        const std::array<unsigned int, 3> indices{0, 1, 2};
        std::vector<std::uint8_t> vertexBytes(meshopt_encodeVertexBufferBound(3, 12));
        vertexBytes.resize(meshopt_encodeVertexBuffer(vertexBytes.data(), vertexBytes.size(), positions.data(), 3, 12));
        std::vector<std::uint8_t> indexBytes(meshopt_encodeIndexBufferBound(3, 3));
        indexBytes.resize(meshopt_encodeIndexBuffer(indexBytes.data(), indexBytes.size(), indices.data(), 3));
        std::vector<std::uint8_t> bytes = vertexBytes;
        bytes.resize((bytes.size() + 3) / 4 * 4, 0);
        const std::size_t indexOffset = bytes.size();
        bytes.insert(bytes.end(), indexBytes.begin(), indexBytes.end());
        const std::string json = R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
            "extensionsUsed": ["EXT_meshopt_compression"], "extensionsRequired": ["EXT_meshopt_compression"],
            "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
                          {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}],
            "bufferViews": [
                {"buffer": 1, "byteOffset": 0, "byteLength": 36, "byteStride": 12, "extensions": {"EXT_meshopt_compression": {
                    "buffer": 0, "byteOffset": 0, "byteLength": )" + std::to_string(vertexBytes.size()) + R"(,
                    "byteStride": 12, "count": 3, "mode": "ATTRIBUTES"}}},
                {"buffer": 1, "byteOffset": 36, "byteLength": 6, "extensions": {"EXT_meshopt_compression": {
                    "buffer": 0, "byteOffset": )" + std::to_string(indexOffset) + R"(, "byteLength": )" + std::to_string(indexBytes.size()) + R"(,
                    "byteStride": 2, "count": 3, "mode": "TRIANGLES"}}}],
            "buffers": [{"byteLength": )" + std::to_string(bytes.size()) + R"(, "uri": "compresse.bin"},
                        {"byteLength": 44, "extensions": {"EXT_meshopt_compression": {"fallback": true}}}]})";
        WriteFile(directory / "compresse.bin", bytes.data(), bytes.size());
        WriteFile(directory / "compresse.gltf", json.data(), json.size());

        const auto model = LoadModelFile(directory / "compresse.gltf");
        if (!model) {
            std::printf("  %s\n", model.error().c_str());
        }
        CHECK(model);
        CHECK(model->vertices.size() == 3 && model->indices == (std::vector<std::uint32_t>{0, 1, 2}));
        CHECK(Near(model->vertices[1].position, {1, 0, 0}) && Near(model->vertices[2].position, {0, 1, 0}));
        return true;
    }

    bool RunErrorTests(const std::filesystem::path& directory) {
        CHECK(!LoadModelFile(directory / "absent.glb"));

        const std::string garbage = "pas un modèle";
        WriteFile(directory / "faux.glb", garbage.data(), garbage.size());
        CHECK(!LoadModelFile(directory / "faux.glb"));

        // Compression Draco exigée : refusée avec un message clair plutôt qu'un modèle vide.
        const std::vector<std::uint8_t> buffer = TriangleBuffer(true);
        const std::string json = TriangleJson(true, buffer.size(), R"(, "uri": "draco.bin")", "",
                                              R"(, "extensionsUsed": ["KHR_draco_mesh_compression"],
                                                 "extensionsRequired": ["KHR_draco_mesh_compression"])");
        WriteFile(directory / "draco.bin", buffer.data(), buffer.size());
        WriteFile(directory / "draco.gltf", json.data(), json.size());
        const auto draco = LoadModelFile(directory / "draco.gltf");
        CHECK(!draco && draco.error().find("KHR_draco_mesh_compression") != std::string::npos);

        // Compression meshoptimizer illisible (octets abîmés) : refusée plutôt que lue de travers.
        const std::string broken = R"({"asset": {"version": "2.0"}, "extensionsUsed": ["EXT_meshopt_compression"],
            "extensionsRequired": ["EXT_meshopt_compression"], "meshes": [{"primitives": [{"attributes": {"POSITION": 0}}]}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"}],
            "bufferViews": [{"buffer": 1, "byteLength": 36, "byteStride": 12, "extensions": {"EXT_meshopt_compression": {
                "buffer": 0, "byteLength": 36, "byteStride": 12, "count": 3, "mode": "ATTRIBUTES"}}}],
            "buffers": [{"byteLength": 36, "uri": "abime.bin"}, {"byteLength": 36, "extensions": {"EXT_meshopt_compression": {"fallback": true}}}]})";
        WriteFile(directory / "abime.bin", buffer.data(), 36);
        WriteFile(directory / "abime.gltf", broken.data(), broken.size());
        const auto damaged = LoadModelFile(directory / "abime.gltf");
        CHECK(!damaged && damaged.error().find("illisibles") != std::string::npos);

        // .bin manquant.
        const std::string missing = TriangleJson(true, buffer.size(), R"(, "uri": "introuvable.bin")", "", "");
        WriteFile(directory / "sans-bin.gltf", missing.data(), missing.size());
        CHECK(!LoadModelFile(directory / "sans-bin.gltf"));
        return true;
    }
}

namespace {
    // Un triangle par coin de départ, ajouté avec son matériau (une primitive par triangle, comme un fichier découpé).
    void AddTriangle(ModelData& model, Vector3f corner, std::uint32_t material) {
        const auto base = static_cast<std::uint32_t>(model.vertices.size());
        for (const Vector3f offset : {Vector3f{0, 0, 0}, Vector3f{1, 0, 0}, Vector3f{0, 1, 0}}) {
            model.vertices.push_back({corner + offset, {0, 0, 1}, {0, 0}});
        }
        model.primitives.push_back({static_cast<std::uint32_t>(model.indices.size()), 3, material});
        model.indices.insert(model.indices.end(), {base, base + 1, base + 2});
    }

    // PrepareModel : matériaux identiques réunis, une primitive par matériau, ombres réunies, grands modèles en blocs.
    bool RunPrepareTests() {
        ModelData model;
        model.materials.resize(5);
        model.materials[0].name = "Coque";
        model.materials[1].name = "Lumière";
        model.materials[1].emissive = {1.0f, 0.5f, 0.0f};
        model.materials[2].name = "Coque bis"; // identique à Coque, sauf le nom
        model.materials[3].name = "Verre";
        model.materials[3].blend = true;
        model.materials[4].name = "Feuilles";
        model.materials[4].alphaCutoff = 0.5f;
        AddTriangle(model, {0, 0, 0}, 0);
        AddTriangle(model, {2, 0, 0}, 3);
        AddTriangle(model, {4, 0, 0}, 1);
        AddTriangle(model, {6, 0, 0}, 2);
        AddTriangle(model, {8, 0, 0}, 4);
        model.bounds = {{0, 0, 0}, {9, 1, 0}};
        PrepareModel(model);
        CHECK(model.materials.size() == 4 && model.materials[0].name == "Coque" && model.materials[2].name == "Verre");
        CHECK(model.indices.size() == 15 && model.clusters.empty());
        // Opaques (Coque avec ses deux triangles dans l'ordre du fichier, Lumière), seuil d'alpha, transparent.
        CHECK(model.primitives.size() == 4);
        CHECK(model.primitives[0].material == 0 && model.primitives[0].firstIndex == 0 && model.primitives[0].indexCount == 6);
        CHECK(model.vertices[model.indices[0]].position.x == 0.0f && model.vertices[model.indices[3]].position.x == 6.0f);
        CHECK(model.primitives[1].material == 1 && model.primitives[1].indexCount == 3);
        CHECK(model.primitives[2].material == 3 && model.primitives[3].material == 2 && model.primitives[3].firstIndex == 12);
        // Ombres : Coque et Lumière en un seul appel, Feuilles à part (son seuil d'alpha), pas de Verre.
        CHECK(model.shadowPrimitives.size() == 2);
        CHECK(model.shadowPrimitives[0].firstIndex == 0 && model.shadowPrimitives[0].indexCount == 9);
        CHECK(model.shadowPrimitives[1].material == 3 && model.shadowPrimitives[1].indexCount == 3);

        // Deux faces : une autre primitive d'ombre (autre pipeline).
        ModelData sides;
        sides.materials.resize(2);
        sides.materials[1].doubleSided = true;
        AddTriangle(sides, {0, 0, 0}, 1);
        AddTriangle(sides, {2, 0, 0}, 0);
        sides.bounds = {{0, 0, 0}, {3, 1, 0}};
        PrepareModel(sides);
        CHECK(sides.primitives.size() == 2 && sides.primitives[0].material == 0 && sides.shadowPrimitives.size() == 2);

        // Grand modèle fixe : un bloc par zone de ModelClusterSize, chacun avec la boîte de ses triangles.
        ModelData station;
        station.materials.resize(1);
        AddTriangle(station, {0, 0, 0}, 0);
        AddTriangle(station, {100, 0, 0}, 0);
        AddTriangle(station, {1, 1, 0}, 0);
        station.bounds = {{0, 0, 0}, {101, 2, 0}};
        PrepareModel(station);
        CHECK(station.clusters.size() == 2 && station.primitives.size() == 2 && station.shadowPrimitives.size() == 2);
        CHECK(station.primitives[0].cluster == 0 && station.primitives[0].indexCount == 6 && station.primitives[1].cluster == 1);
        CHECK(station.clusters[0].min == (Vector3f{0, 0, 0}) && station.clusters[0].max == (Vector3f{2, 2, 0}));
        CHECK(station.clusters[1].min == (Vector3f{100, 0, 0}) && station.clusters[1].max == (Vector3f{101, 1, 0}));
        CHECK(station.shadowPrimitives[1].cluster == 1 && station.shadowPrimitives[1].firstIndex == 6);
        return true;
    }

    // Triangle rangé pour comparer deux listes sans tenir compte de l'ordre (le premier coin est le plus petit, le
    // sens est gardé).
    std::array<std::uint32_t, 3> Canonical(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        if (b < a && b < c) {
            return {b, c, a};
        }
        if (c < a && c < b) {
            return {c, a, b};
        }
        return {a, b, c};
    }

    // Paquets de triangles (meshlets) : limites respectées, mêmes triangles qu'avant, indices globaux et locaux
    // d'accord, sphère qui contient les sommets, cône qui écarte une face vue de dos seulement.
    bool RunMeshletTests() {
        // Plaque de 30 x 30 carrés tournée vers +z (Coque, sous la taille des blocs) et un triangle en double face
        // au-dessus (Verrière).
        ModelData model;
        model.materials.resize(2);
        model.materials[1].doubleSided = true;
        constexpr std::uint32_t Side = 30;
        for (std::uint32_t y = 0; y <= Side; ++y) {
            for (std::uint32_t x = 0; x <= Side; ++x) {
                model.vertices.push_back({{static_cast<float>(x), static_cast<float>(y), 0.0f}, {0, 0, 1}, {0, 0}});
            }
        }
        for (std::uint32_t y = 0; y < Side; ++y) {
            for (std::uint32_t x = 0; x < Side; ++x) {
                const std::uint32_t corner = y * (Side + 1) + x;
                model.indices.insert(model.indices.end(),
                                     {corner, corner + 1, corner + Side + 2, corner, corner + Side + 2, corner + Side + 1});
            }
        }
        model.primitives.push_back({0, static_cast<std::uint32_t>(model.indices.size()), 0});
        AddTriangle(model, {0, 0, 5}, 1);
        model.bounds = {{0, 0, 0}, {Side, Side, 5}};
        std::vector<std::array<std::uint32_t, 3>> before;
        for (std::size_t i = 0; i < model.indices.size(); i += 3) {
            before.push_back(Canonical(model.indices[i], model.indices[i + 1], model.indices[i + 2]));
        }
        PrepareModel(model);

        CHECK(model.primitives.size() == 2 && !model.meshlets.empty());
        std::vector<std::array<std::uint32_t, 3>> after;
        for (std::uint32_t p = 0; p < model.primitives.size(); ++p) {
            const ModelPrimitive& primitive = model.primitives[p];
            std::uint32_t index = primitive.firstIndex;
            for (std::uint32_t m = primitive.firstMeshlet; m < primitive.firstMeshlet + primitive.meshletCount; ++m) {
                const ModelMeshlet& meshlet = model.meshlets[m];
                CHECK(meshlet.primitive == p && meshlet.firstIndex == index);
                CHECK(meshlet.vertexCount > 0 && meshlet.vertexCount <= ModelMeshletMaxVertices);
                CHECK(meshlet.triangleCount > 0 && meshlet.triangleCount <= ModelMeshletMaxTriangles);
                CHECK(meshlet.firstTriangle % 4 == 0);
                for (std::uint32_t i = 0; i < meshlet.triangleCount * 3u; ++i) {
                    const std::uint8_t corner = model.meshletTriangles[meshlet.firstTriangle + i];
                    CHECK(corner < meshlet.vertexCount);
                    const std::uint32_t vertex = model.meshletVertices[meshlet.firstVertex + corner];
                    CHECK(model.indices[meshlet.firstIndex + i] == vertex);
                    const Vector3f offset = model.vertices[vertex].position - meshlet.center;
                    CHECK(std::sqrt(offset.x * offset.x + offset.y * offset.y + offset.z * offset.z) <= meshlet.radius + 1e-3f);
                }
                index += meshlet.triangleCount * 3u;
            }
            CHECK(index == primitive.firstIndex + primitive.indexCount);
        }
        // Le modèle complet seulement : ses niveaux simplifiés (la plaque, plate, en a) sont rangés après lui.
        for (const ModelPrimitive& primitive : model.primitives) {
            for (std::uint32_t i = primitive.firstIndex; i < primitive.firstIndex + primitive.indexCount; i += 3) {
                after.push_back(Canonical(model.indices[i], model.indices[i + 1], model.indices[i + 2]));
            }
        }
        std::ranges::sort(before);
        std::ranges::sort(after);
        CHECK(before == after);
        // 1 800 triangles de la plaque : au moins 15 paquets pleins, pas beaucoup plus.
        CHECK(model.clusters.empty() && model.primitives[0].meshletCount >= 15 && model.primitives[0].meshletCount <= 35);

        // Vue de dos (sous la plaque), de loin : écarté ; de face : gardé ; double face : jamais.
        const auto backFacing = [](const ModelMeshlet& meshlet, Vector3f camera) {
            const Vector3f toMeshlet = meshlet.center - camera;
            const float distance = std::sqrt(toMeshlet.x * toMeshlet.x + toMeshlet.y * toMeshlet.y + toMeshlet.z * toMeshlet.z);
            return toMeshlet.x * meshlet.coneAxis.x + toMeshlet.y * meshlet.coneAxis.y + toMeshlet.z * meshlet.coneAxis.z
                >= meshlet.coneCutoff * distance + meshlet.radius;
        };
        const ModelMeshlet& plate = model.meshlets[model.primitives[0].firstMeshlet];
        CHECK(backFacing(plate, plate.center + Vector3f{0, 0, -100}));
        CHECK(!backFacing(plate, plate.center + Vector3f{0, 0, 100}));
        const ModelMeshlet& canopy = model.meshlets[model.primitives[1].firstMeshlet];
        CHECK(canopy.coneCutoff > 1.0f && !backFacing(canopy, canopy.center + Vector3f{0, 0, -100}));

        // Modèle animé : pas de paquets (ses sommets bougent).
        ModelData animated;
        animated.materials.resize(1);
        AddTriangle(animated, {0, 0, 0}, 0);
        animated.skinVertices.resize(animated.vertices.size());
        animated.bounds = {{0, 0, 0}, {1, 1, 0}};
        PrepareModel(animated);
        CHECK(animated.meshlets.empty() && animated.primitives[0].meshletCount == 0);
        return true;
    }

    // Niveaux de détail : chacun plus léger que le précédent, écart qui grandit, primitives qui suivent celles du
    // modèle complet (matériau, ombres), paquets qui couvrent ses triangles, bords gardés (pas de fente entre pièces).
    bool RunLodTests() {
        // Colline de 64 x 64 carrés (8 192 triangles) de 25,6 m (sous la taille des blocs), deux matériaux (moitiés
        // gauche et droite, sommets partagés sur la limite : un bord pour chacune).
        ModelData model;
        model.materials.resize(2);
        model.materials[1].baseColor = {1.0f, 0.0f, 0.0f, 1.0f};
        constexpr std::uint32_t Side = 64;
        for (std::uint32_t y = 0; y <= Side; ++y) {
            for (std::uint32_t x = 0; x <= Side; ++x) {
                const float fx = 0.4f * static_cast<float>(x);
                const float fy = 0.4f * static_cast<float>(y);
                const float height = 1.6f * std::sin(fx * 0.25f) * std::cos(fy * 0.33f);
                model.vertices.push_back({{fx, fy, height}, {0, 0, 1}, {fx / Side, fy / Side}});
            }
        }
        for (std::uint32_t half = 0; half < 2; ++half) {
            const auto first = static_cast<std::uint32_t>(model.indices.size());
            for (std::uint32_t y = 0; y < Side; ++y) {
                for (std::uint32_t x = half * Side / 2; x < (half + 1) * Side / 2; ++x) {
                    const std::uint32_t corner = y * (Side + 1) + x;
                    model.indices.insert(model.indices.end(),
                                         {corner, corner + 1, corner + Side + 2, corner, corner + Side + 2, corner + Side + 1});
                }
            }
            model.primitives.push_back({first, static_cast<std::uint32_t>(model.indices.size()) - first, half});
        }
        model.bounds = {{0, 0, -1.6f}, {0.4f * Side, 0.4f * Side, 1.6f}};
        PrepareModel(model);

        CHECK(model.clusters.empty() && model.primitives.size() == 2 && !model.lods.empty() && model.lods.size() <= ModelMaxLods);
        const auto triangles = [](const std::vector<ModelPrimitive>& primitives) {
            std::uint32_t count = 0;
            for (const ModelPrimitive& primitive : primitives) {
                count += primitive.indexCount / 3;
            }
            return count;
        };
        std::uint32_t previousTriangles = triangles(model.primitives);
        float previousError = 0.0f;
        const auto referenced = [&](const ModelLod& lod, std::uint32_t vertex) {
            for (const ModelPrimitive& primitive : lod.primitives) {
                for (std::uint32_t i = primitive.firstIndex; i < primitive.firstIndex + primitive.indexCount; ++i) {
                    if (model.indices[i] == vertex) {
                        return true;
                    }
                }
            }
            return false;
        };
        for (const ModelLod& lod : model.lods) {
            const std::uint32_t count = triangles(lod.primitives);
            CHECK(count > 0 && count < previousTriangles);
            CHECK(lod.error >= previousError && lod.error < 1.6f);
            previousTriangles = count;
            previousError = lod.error;
            CHECK(lod.primitives.size() == model.primitives.size());
            for (std::uint32_t p = 0; p < lod.primitives.size(); ++p) {
                const ModelPrimitive& primitive = lod.primitives[p];
                CHECK(primitive.material == model.primitives[p].material);
                CHECK(primitive.firstIndex + primitive.indexCount <= model.indices.size());
                std::uint32_t index = primitive.firstIndex;
                for (std::uint32_t m = primitive.firstMeshlet; m < primitive.firstMeshlet + primitive.meshletCount; ++m) {
                    CHECK(model.meshlets[m].firstIndex == index);
                    index += model.meshlets[m].triangleCount * 3u;
                }
                CHECK(index == primitive.firstIndex + primitive.indexCount);
            }
            // Opaques à une face : une seule primitive d'ombre, qui couvre les deux.
            CHECK(lod.shadowPrimitives.size() == 1 && lod.shadowPrimitives[0].firstIndex == lod.primitives[0].firstIndex
                  && lod.shadowPrimitives[0].indexCount == count * 3);
            // Coins du modèle et milieu de la limite entre les deux matériaux : sur des bords, gardés.
            for (const std::uint32_t vertex : {0u, Side, Side * (Side + 1), (Side + 1) * (Side + 1) - 1, Side / 2 * (Side + 1) + Side / 2}) {
                CHECK(referenced(lod, vertex));
            }
        }
        for (const std::uint32_t index : model.indices) {
            CHECK(index < model.vertices.size());
        }

        // Petit modèle (un triangle) : pas de niveaux, il coûte déjà peu.
        ModelData small;
        small.materials.resize(1);
        AddTriangle(small, {0, 0, 0}, 0);
        small.bounds = {{0, 0, 0}, {1, 1, 0}};
        PrepareModel(small);
        CHECK(small.lods.empty());
        return true;
    }
}

bool RunModelTests() {
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "FluxModelTests";
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    std::filesystem::create_directories(directory);
    const bool passed = RunPrepareTests() && RunMeshletTests() && RunLodTests() && RunTextGltfTests(directory) && RunBinaryGltfTests(directory)
                     && RunMeshoptTests(directory) && RunErrorTests(directory);
    std::filesystem::remove_all(directory, error);
    return passed;
}
