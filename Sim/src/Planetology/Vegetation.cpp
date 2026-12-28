#include "Flux/Planetology/Vegetation.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>

namespace Flux::Planetology {
    namespace {
        using Json = nlohmann::json;

        // Lit document[key] dans value s'il y est ; faux s'il n'est pas du bon type.
        bool ReadNumber(const Json& document, const char* key, float& value, std::string& error) {
            const auto found = document.find(key);
            if (found == document.end()) {
                return true;
            }
            if (!found->is_number()) {
                error = std::format("« {} » doit être un nombre", key);
                return false;
            }
            value = found->get<float>();
            return true;
        }

        // [min, max] : deux nombres.
        bool ReadRange(const Json& document, const char* key, float& low, float& high, std::string& error) {
            const auto found = document.find(key);
            if (found == document.end()) {
                return true;
            }
            if (!found->is_array() || found->size() != 2 || !(*found)[0].is_number() || !(*found)[1].is_number()) {
                error = std::format("« {} » doit être [minimum, maximum]", key);
                return false;
            }
            low = (*found)[0].get<float>();
            high = (*found)[1].get<float>();
            return true;
        }

        bool ReadString(const Json& document, const char* key, std::string& value, std::string& error) {
            const auto found = document.find(key);
            if (found == document.end()) {
                return true;
            }
            if (!found->is_string()) {
                error = std::format("« {} » doit être un texte", key);
                return false;
            }
            value = found->get<std::string>();
            return true;
        }

        bool ReadBool(const Json& document, const char* key, bool& value, std::string& error) {
            const auto found = document.find(key);
            if (found == document.end()) {
                return true;
            }
            if (!found->is_boolean()) {
                error = std::format("« {} » doit être true ou false", key);
                return false;
            }
            value = found->get<bool>();
            return true;
        }

        std::expected<Json, std::string> ParseObject(std::string_view text) {
            Json document = Json::parse(text.begin(), text.end(), nullptr, false);
            if (document.is_discarded() || !document.is_object()) {
                return std::unexpected("JSON illisible (attendu : un objet { ... })");
            }
            return document;
        }
    }

    std::expected<TreeSpecies, std::string> ParseTreeSpecies(std::string_view text) {
        auto document = ParseObject(text);
        if (!document) {
            return std::unexpected(document.error());
        }
        TreeSpecies species;
        std::string error;
        const auto variants = document->find("variants");
        if (variants == document->end() || !variants->is_array() || variants->empty()) {
            return std::unexpected("« variants » doit lister au moins une variante { \"model\": ... }");
        }
        for (const Json& entry : *variants) {
            TreeSpecies::Variant variant;
            if (!entry.is_object() || !ReadString(entry, "model", variant.model, error) || !ReadString(entry, "lodModel", variant.lodModel, error)
                || !ReadString(entry, "farModel", variant.farModel, error) || !ReadNumber(entry, "weight", variant.weight, error) || !ReadBool(entry, "collision", variant.collision, error)) {
                return std::unexpected(error.empty() ? "variante : un objet { \"model\": ... } attendu" : error);
            }
            if (variant.model.empty()) {
                return std::unexpected("variante sans « model »");
            }
            if (!(variant.weight >= 0.0f)) {
                return std::unexpected("« weight » d'une variante doit être positif ou nul");
            }
            // Sans simplifié ni lointain : le précédent sert.
            if (variant.lodModel.empty()) {
                variant.lodModel = variant.model;
            }
            if (variant.farModel.empty()) {
                variant.farModel = variant.lodModel;
            }
            species.variants.push_back(std::move(variant));
        }
        if (!ReadNumber(*document, "minScale", species.minScale, error) || !ReadNumber(*document, "maxScale", species.maxScale, error)
            || !ReadNumber(*document, "maxSlope", species.maxSlope, error) || !ReadNumber(*document, "tint", species.tint, error)
            || !ReadNumber(*document, "widthVariation", species.widthVariation, error) || !ReadNumber(*document, "lean", species.lean, error)
            || !ReadNumber(*document, "trunkRadius", species.trunkRadius, error)
            || !ReadNumber(*document, "trunkHeight", species.trunkHeight, error)
            || !ReadNumber(*document, "spacing", species.spacing, error)
            || !ReadString(*document, "litter", species.litter, error) || !ReadBool(*document, "plant", species.plant, error)
            || !ReadBool(*document, "lying", species.lying, error)) {
            return std::unexpected(error);
        }
        if (const auto color = document->find("canopyColor"); color != document->end()) {
            if (!color->is_array() || color->size() != 3 || !std::ranges::all_of(*color, [](const Json& c) { return c.is_number(); })) {
                return std::unexpected("« canopyColor » doit être [rouge, vert, bleu] (linéaire, 0 à 1)");
            }
            species.canopyColor = {(*color)[0].get<float>(), (*color)[1].get<float>(), (*color)[2].get<float>(), 1.0f};
        }
        species.minScale = std::clamp(species.minScale, 0.05f, 20.0f);
        species.maxScale = std::clamp(species.maxScale, species.minScale, 20.0f);
        species.maxSlope = std::clamp(species.maxSlope, 0.0f, 90.0f);
        species.tint = std::clamp(species.tint, 0.0f, 0.5f);
        species.widthVariation = std::clamp(species.widthVariation, 0.0f, 0.5f);
        species.lean = std::clamp(species.lean, 0.0f, 15.0f);
        species.trunkRadius = std::clamp(species.trunkRadius, 0.0f, 10.0f);
        species.trunkHeight = std::clamp(species.trunkHeight, 0.0f, 200.0f);
        species.spacing = std::clamp(species.spacing, 1.0f, 100.0f);
        return species;
    }

    std::expected<VegetationBiome, std::string> ParseVegetationBiome(std::string_view text) {
        auto document = ParseObject(text);
        if (!document) {
            return std::unexpected(document.error());
        }
        VegetationBiome biome;
        std::string error;
        if (const auto zones = document->find("zones"); zones != document->end()) {
            if (!zones->is_object() || !ReadNumber(*zones, "plains", biome.plains, error) || !ReadNumber(*zones, "hills", biome.hills, error)
                || !ReadNumber(*zones, "mountains", biome.mountains, error)) {
                return std::unexpected(error.empty() ? "« zones » doit être { \"plains\": 1, \"hills\": 1, \"mountains\": 1 }" : error);
            }
        }
        if (!ReadRange(*document, "altitude", biome.minAltitude, biome.maxAltitude, error)
            || !ReadRange(*document, "temperature", biome.minTemperature, biome.maxTemperature, error)
            || !ReadRange(*document, "humidity", biome.minHumidity, biome.maxHumidity, error)
            || !ReadNumber(*document, "cover", biome.cover, error) || !ReadNumber(*document, "density", biome.density, error)
            || !ReadNumber(*document, "scale", biome.scale, error) || !ReadNumber(*document, "spacing", biome.spacing, error)
            || !ReadNumber(*document, "grove", biome.grove, error)
            || !ReadRange(*document, "soil", biome.minSoil, biome.maxSoil, error)) {
            return std::unexpected(error);
        }
        if (const auto rocks = document->find("rocks"); rocks != document->end()) {
            if (!rocks->is_object() || !ReadNumber(*rocks, "granite", biome.granite, error) || !ReadNumber(*rocks, "limestone", biome.limestone, error)
                || !ReadNumber(*rocks, "sandstone", biome.sandstone, error) || !ReadNumber(*rocks, "basalt", biome.basalt, error)) {
                return std::unexpected(error.empty() ? "« rocks » doit être { \"granite\": 1, \"limestone\": 1, \"sandstone\": 1, \"basalt\": 1 }" : error);
            }
        }
        // Liste d'espèces et leurs parts (« species », « understory »).
        const auto readShares = [&](const char* key, std::vector<VegetationBiome::Share>& shares) -> std::expected<void, std::string> {
            const auto list = document->find(key);
            if (list == document->end()) {
                return {};
            }
            if (!list->is_array()) {
                return std::unexpected(std::format("« {} » doit lister [{{ \"species\": \"….espece.json\", \"share\": 50 }}, ...]", key));
            }
            for (const Json& entry : *list) {
                VegetationBiome::Share share;
                if (!entry.is_object() || !ReadString(entry, "species", share.species, error) || !ReadNumber(entry, "share", share.share, error)
                    || share.species.empty()) {
                    return std::unexpected(error.empty() ? "espèce : { \"species\": \"….espece.json\", \"share\": 50 } attendu" : error);
                }
                if (shares.size() == VegetationBiome::MaxSpecies) {
                    return std::unexpected(std::format("« {} » : {} espèces au plus par biome", key, VegetationBiome::MaxSpecies));
                }
                share.share = std::max(share.share, 0.0f);
                shares.push_back(std::move(share));
            }
            return {};
        };
        if (auto read = readShares("species", biome.species); !read) {
            return std::unexpected(read.error());
        }
        if (auto read = readShares("understory", biome.understory); !read) {
            return std::unexpected(read.error());
        }
        if (!ReadNumber(*document, "understoryDensity", biome.understoryDensity, error)
            || !ReadNumber(*document, "understoryScale", biome.understoryScale, error)) {
            return std::unexpected(error);
        }
        for (float* zone : {&biome.plains, &biome.hills, &biome.mountains, &biome.cover, &biome.density, &biome.granite, &biome.limestone,
                            &biome.sandstone, &biome.basalt, &biome.understoryDensity}) {
            *zone = std::clamp(*zone, 0.0f, 1.0f);
        }
        biome.scale = std::clamp(biome.scale, 0.05f, 20.0f);
        biome.understoryScale = std::clamp(biome.understoryScale, 0.05f, 20.0f);
        biome.spacing = std::clamp(biome.spacing, 0.25f, 8.0f);
        biome.grove = std::clamp(biome.grove, 20.0f, 5000.0f);
        biome.minSoil = std::clamp(biome.minSoil, 0.0f, 1.0f);
        biome.maxSoil = std::clamp(biome.maxSoil, biome.minSoil, 1.0f);
        return biome;
    }

    namespace {
        // Nombre le plus court qui se relit à l'identique.
        std::string Number(float value) {
            return std::isfinite(value) ? std::format("{}", value) : "0";
        }

        // Entre guillemets, échappé ; un UTF-8 invalide est remplacé plutôt que de lever une exception.
        std::string String(const std::string& value) {
            return Json(value).dump(-1, ' ', false, Json::error_handler_t::replace);
        }
    }

    // Écrits à la main plutôt que par Json::dump : une ligne par réglage, les listes courtes sur une ligne, comme les
    // fichiers faits à la main.
    std::string WriteTreeSpecies(const TreeSpecies& species) {
        std::string text = "{\n  \"variants\": [\n";
        for (std::size_t v = 0; v < species.variants.size(); ++v) {
            const TreeSpecies::Variant& variant = species.variants[v];
            // Poids écrit seulement s'il change quelque chose : les fichiers sans poids restent tels quels.
            std::string weight = variant.weight != 1.0f ? std::format(",\n      \"weight\": {}", Number(variant.weight)) : "";
            if (!variant.collision) {
                weight += ",\n      \"collision\": false";
            }
            text += std::format("    {{\n      \"model\": {},\n      \"lodModel\": {},\n      \"farModel\": {}{}\n    }}{}\n",
                                String(variant.model), String(variant.lodModel), String(variant.farModel), weight,
                                v + 1 < species.variants.size() ? "," : "");
        }
        const Math::LinearColor& color = species.canopyColor;
        text += std::format("  ],\n  \"minScale\": {},\n  \"maxScale\": {},\n  \"maxSlope\": {},\n  \"tint\": {},\n"
                            "  \"widthVariation\": {},\n  \"lean\": {},\n"
                            "  \"trunkRadius\": {},\n  \"trunkHeight\": {},\n  \"spacing\": {},\n  \"canopyColor\": [{}, {}, {}],\n"
                            "  \"litter\": {},\n  \"plant\": {}{}\n}}\n",
                            Number(species.minScale), Number(species.maxScale), Number(species.maxSlope), Number(species.tint),
                            Number(species.widthVariation), Number(species.lean),
                            Number(species.trunkRadius), Number(species.trunkHeight), Number(species.spacing),
                            Number(color.r), Number(color.g), Number(color.b), String(species.litter), species.plant,
                            species.lying ? ",\n  \"lying\": true" : "");
        return text;
    }

    std::string WriteVegetationBiome(const VegetationBiome& biome) {
        std::string text = std::format("{{\n  \"zones\": {{\"plains\": {}, \"hills\": {}, \"mountains\": {}}},\n"
                                       "  \"altitude\": [{}, {}],\n  \"temperature\": [{}, {}],\n  \"humidity\": [{}, {}],\n"
                                       "  \"rocks\": {{\"granite\": {}, \"limestone\": {}, \"sandstone\": {}, \"basalt\": {}}},\n  \"soil\": [{}, {}],\n"
                                       "  \"cover\": {},\n  \"density\": {},\n  \"scale\": {},\n  \"spacing\": {},\n  \"grove\": {},\n  \"species\": [",
                                       Number(biome.plains), Number(biome.hills), Number(biome.mountains),
                                       Number(biome.minAltitude), Number(biome.maxAltitude), Number(biome.minTemperature),
                                       Number(biome.maxTemperature), Number(biome.minHumidity), Number(biome.maxHumidity),
                                       Number(biome.granite), Number(biome.limestone), Number(biome.sandstone), Number(biome.basalt),
                                       Number(biome.minSoil), Number(biome.maxSoil),
                                       Number(biome.cover), Number(biome.density), Number(biome.scale),
                                       Number(biome.spacing), Number(biome.grove));
        const auto writeShares = [&text](const std::vector<VegetationBiome::Share>& shares) {
            for (std::size_t s = 0; s < shares.size(); ++s) {
                text += std::format("{}\n    {{\"species\": {}, \"share\": {}}}", s == 0 ? "" : ",", String(shares[s].species),
                                    Number(shares[s].share));
            }
            text += shares.empty() ? "]" : "\n  ]";
        };
        writeShares(biome.species);
        text += std::format(",\n  \"understoryDensity\": {},\n  \"understoryScale\": {},\n  \"understory\": [",
                            Number(biome.understoryDensity), Number(biome.understoryScale));
        writeShares(biome.understory);
        text += "\n}\n";
        return text;
    }
}
