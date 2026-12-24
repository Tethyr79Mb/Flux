#include "Flux/Scene/SceneSerializer.hpp"
#include "Flux/Core/SceneVersion.hpp"
#include "Flux/Core/Log.hpp"

#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Scene/ComponentRegistry.hpp"
#include "Flux/Scene/Scene.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <functional>
#include <iterator>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace Flux::SceneSerializer {
    namespace {
        using Json = nlohmann::ordered_json; // garde l'ordre des clés : fichiers stables et lisibles

        constexpr std::string_view FormatName = "flux.scene";

        constexpr std::string_view SnapshotFormatName = "flux.entity";
        constexpr std::string_view PrefabFormatName = "flux.prefab";

        // Version du moteur qui a écrit le fichier : SceneFormatVersion, augmentée à chaque PR qui change un
        // composant. Un fichier plus récent que ce moteur peut avoir des composants ou des champs qu'il ne connaît pas :
        // lu avec un avertissement, ces composants gardés tels quels. Absente (fichiers d'avant son ajout) : plus ancien,
        // lu et converti.
        constexpr std::string_view EngineVersionKey = "engine";

        // Fichier d'un format plus récent que ce moteur : message de refus commun (FormatIncompatible), quel que soit
        // l'endroit où il est découvert (prefab d'un exemplaire compris).
        struct IncompatibleError : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        // Ce qui n'a pas pu être chargé sans empêcher le reste de l'être (composant illisible, prefab introuvable),
        // écrit au journal à la fin du chargement. Absent (nullptr) : lecture silencieuse, pour ce qui relit souvent le
        // même fichier (l'inspecteur compare une pièce à son prefab à chaque image).
        using Warnings = std::vector<std::string>;

        void Warn(Warnings* warnings, std::string text) {
            if (warnings && !std::ranges::contains(*warnings, text)) { // un prefab abîmé, placé dix fois : un message
                warnings->push_back(std::move(text));
            }
        }

        // Au journal (panneau Console de l'éditeur), une fois le fichier chargé.
        void WriteWarnings(std::string_view what, const Warnings& warnings) {
            for (const std::string& warning : warnings) {
                Log::Warning("{} : {}", what, warning);
            }
        }

        std::string FormatIncompatible(std::string_view format, std::string_view detail) {
            return std::format("{} non chargé{} car non compatible avec la version actuelle du moteur.\n\n{}",
                               format == PrefabFormatName ? "Prefab" : "Scène", format == PrefabFormatName ? "" : "e", detail);
        }

        void CheckVersions(const Json& document, Warnings* warnings) {
            const int version = document.at("version").get<int>();
            if (version < 1 || version > FormatVersion) {
                throw IncompatibleError(std::format("Fichier au format {}, ce moteur lit jusqu'au format {}.", version, FormatVersion));
            }
            const auto found = document.find(EngineVersionKey);
            if (found != document.end() && found->get<std::int64_t>() > static_cast<std::int64_t>(SceneFormatVersion)) {
                Warn(warnings, std::format("fichier enregistré par la version {} du moteur, celui-ci est en version {} : "
                                           "ce qu'il ne sait pas lire est gardé tel quel",
                                           found->get<std::int64_t>(), SceneFormatVersion));
            }
        }

        // JSON ne stocke que des doubles : un float 0.1f s'écrirait 0.10000000149011612.
        // On passe par l'écriture la plus courte qui redonne exactement ce float (« 0.1 »).
        double Shortest(float value) {
            std::array<char, 32> buffer{};
            const auto written = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
            double result = 0.0;
            std::from_chars(buffer.data(), written.ptr, result);
            return result;
        }

        Json ToJson(const Math::Vector3d& v) { return Json::array({v.x, v.y, v.z}); }
        Json ToJson(const Math::Vector3f& v) { return Json::array({Shortest(v.x), Shortest(v.y), Shortest(v.z)}); }
        Json ToJson(const Math::Vector3i64& v) { return Json::array({v.x, v.y, v.z}); }
        Json ToJson(const Math::Quaternionf& q) { return Json::array({Shortest(q.x), Shortest(q.y), Shortest(q.z), Shortest(q.w)}); }
        Json ToJson(const Math::LinearColor& c) { return Json::array({Shortest(c.r), Shortest(c.g), Shortest(c.b), Shortest(c.a)}); }

        // dump(2) met chaque nombre d'un tableau sur sa ligne ; on regroupe les tableaux de nombres sur une seule.
        // Sans risque pour les chaînes : dans un JSON, une chaîne ne contient jamais de vrai retour à la ligne.
        std::string CompactNumberArrays(const std::string& text) {
            std::string result;
            result.reserve(text.size());
            std::size_t i = 0;
            while (i < text.size()) {
                if (text[i] == '[') {
                    const std::size_t close = text.find_first_of("[]{}\"", i + 1);
                    if (close != std::string::npos && text[close] == ']') {
                        const std::string_view inside(text.data() + i + 1, close - i - 1);
                        if (inside.find_first_not_of("0123456789.eE+-, \n") == std::string_view::npos
                            && inside.find_first_not_of(" \n") != std::string_view::npos) {
                            result += '[';
                            bool first = true;
                            std::size_t start = 0;
                            while (start < inside.size()) {
                                std::size_t end = inside.find(',', start);
                                if (end == std::string_view::npos) {
                                    end = inside.size();
                                }
                                const std::string_view item = inside.substr(start, end - start);
                                const std::size_t b = item.find_first_not_of(" \n");
                                const std::size_t e = item.find_last_not_of(" \n");
                                result += first ? "" : ", ";
                                result += item.substr(b, e - b + 1);
                                first = false;
                                start = end + 1;
                            }
                            result += ']';
                            i = close + 1;
                            continue;
                        }
                    }
                }
                result += text[i++];
            }
            return result;
        }

        // Clés d'entité gérées ici ; toutes les autres sont des composants.
        bool IsEntityKey(std::string_view key) {
            return key == "id" || key == "name" || key == "parent" || key == "sector" || key == "prefab" || key == "overrides"
                || key == "prefabSource" || key == "prefabInstance";
        }

        // Lecture d'un tableau de N nombres.
        template <typename T, std::size_t N>
        std::array<T, N> ReadArray(const Json& value, std::string_view what) {
            if (!value.is_array() || value.size() != N
                || !std::ranges::all_of(value, [](const Json& item) { return item.is_number(); })) {
                throw std::runtime_error(std::format("« {} » doit être un tableau de {} nombres", what, N));
            }
            std::array<T, N> result{};
            for (std::size_t i = 0; i < N; ++i) {
                result[i] = value[i].get<T>();
            }
            return result;
        }

        Json WriteField(const FieldInfo& field, const void* value) {
            switch (field.type) {
                case FieldType::Bool: return *static_cast<const bool*>(value);
                case FieldType::Int: return *static_cast<const std::int32_t*>(value);
                case FieldType::Float: return Shortest(*static_cast<const float*>(value));
                case FieldType::Double: return *static_cast<const double*>(value);
                case FieldType::Vector3f: return ToJson(*static_cast<const Math::Vector3f*>(value));
                case FieldType::Vector3d: return ToJson(*static_cast<const Math::Vector3d*>(value));
                case FieldType::Quaternion: return ToJson(*static_cast<const Math::Quaternionf*>(value));
                case FieldType::Color: return ToJson(*static_cast<const Math::LinearColor*>(value));
                case FieldType::String: return *static_cast<const std::string*>(value);
                case FieldType::Enum: {
                    const std::int64_t number = field.getEnum(value);
                    for (const EnumOption& option : field.enumOptions) {
                        if (option.value == number) {
                            return option.key;
                        }
                    }
                    return number; // valeur hors de la liste déclarée : gardée en nombre, refusée au chargement
                }
                case FieldType::EntityRef:
                case FieldType::Byte: break; // état du jeu (ComponentBuilder::Live), jamais dans un fichier
            }
            return nullptr;
        }

        void ReadField(const FieldInfo& field, const Json& json, void* value) {
            const auto expect = [&](bool ok, std::string_view what) {
                if (!ok) {
                    throw std::runtime_error(std::format("« {} » doit être {}", field.key, what));
                }
            };
            // Valeur hors des limites du champ (fichier modifié à la main, ancienne version) : ramenée dedans,
            // comme le ferait l'inspecteur. Une taille nulle ou négative casserait la physique.
            const auto Limit = [&](double number) { return std::clamp(number, field.options.min, field.options.max); };
            switch (field.type) {
                case FieldType::Bool:
                    expect(json.is_boolean(), "true ou false");
                    *static_cast<bool*>(value) = json.get<bool>();
                    break;
                case FieldType::Int:
                    expect(json.is_number_integer() && json.get<std::int64_t>() >= std::numeric_limits<std::int32_t>::min()
                               && json.get<std::int64_t>() <= std::numeric_limits<std::int32_t>::max(),
                           "un entier (32 bits)");
                    *static_cast<std::int32_t*>(value) = json.get<std::int32_t>();
                    break;
                case FieldType::Float:
                    expect(json.is_number(), "un nombre");
                    *static_cast<float*>(value) = static_cast<float>(Limit(json.get<double>()));
                    break;
                case FieldType::Double:
                    expect(json.is_number(), "un nombre");
                    *static_cast<double*>(value) = Limit(json.get<double>());
                    break;
                case FieldType::Vector3f: {
                    const auto v = ReadArray<float, 3>(json, field.key);
                    *static_cast<Math::Vector3f*>(value) = {static_cast<float>(Limit(v[0])), static_cast<float>(Limit(v[1])),
                                                            static_cast<float>(Limit(v[2]))};
                    break;
                }
                case FieldType::Vector3d: {
                    const auto v = ReadArray<double, 3>(json, field.key);
                    *static_cast<Math::Vector3d*>(value) = {Limit(v[0]), Limit(v[1]), Limit(v[2])};
                    break;
                }
                case FieldType::Quaternion: {
                    const auto q = ReadArray<float, 4>(json, field.key);
                    *static_cast<Math::Quaternionf*>(value) = Math::Normalize(Math::Quaternionf{q[0], q[1], q[2], q[3]});
                    break;
                }
                case FieldType::Color: {
                    const auto c = ReadArray<float, 4>(json, field.key);
                    *static_cast<Math::LinearColor*>(value) = {c[0], c[1], c[2], c[3]};
                    break;
                }
                case FieldType::String:
                    expect(json.is_string(), "une chaîne");
                    *static_cast<std::string*>(value) = json.get<std::string>();
                    break;
                case FieldType::Enum: {
                    std::string allowed;
                    for (const EnumOption& option : field.enumOptions) {
                        if (json.is_string() && json.get<std::string>() == option.key) {
                            field.setEnum(value, option.value);
                            return;
                        }
                        allowed += (allowed.empty() ? "« " : ", « ") + option.key + " »";
                    }
                    throw std::runtime_error(std::format("« {} » vaut {}, valeurs possibles : {}", field.key, json.dump(), allowed));
                }
                case FieldType::EntityRef:
                case FieldType::Byte: break; // état du jeu (ComponentBuilder::Live), jamais dans un fichier
            }
        }

        // Identifiant d'une pièce d'un exemplaire de prefab : celui de l'entité dans le prefab, mélangé à celui de
        // l'exemplaire. Le même à chaque chargement, différent d'un exemplaire à l'autre. Un ou exclusif : on retrouve
        // `source` depuis l'identifiant de la pièce (SavePrefab écrit ainsi un prefab dont l'entité d'origine est
        // l'exemplaire, sans changer ses identifiants).
        Uuid MemberId(Uuid instance, Uuid source) {
            std::uint64_t mix = instance.value; // splitmix64
            mix = (mix ^ (mix >> 30)) * 0xbf58476d1ce4e5b9ULL;
            mix = (mix ^ (mix >> 27)) * 0x94d049bb133111ebULL;
            mix ^= mix >> 31;
            const std::uint64_t value = source.value ^ mix;
            return {value != 0 ? value : 1};
        }

        // Pièce de l'exemplaire dont `root` est la racine (la racine comprise).
        bool IsMember(const Scene& scene, Entity entity, Entity root) {
            const auto* link = scene.TryGet<PrefabLinkComponent>(entity);
            return link && link->instance == root;
        }

        Json ComponentToJson(const ComponentInfo& info, const void* component) {
            Json fields = Json::object();
            for (const FieldInfo& field : info.fields) {
                fields[field.key] = WriteField(field, field.access(const_cast<void*>(component)));
            }
            return fields;
        }

        // Champs inconnus remis dans leur composant, s'il est toujours là (retiré : ils partent avec lui) et s'il ne
        // les a pas entre-temps.
        void AddUnknownFields(const std::vector<std::pair<std::string, std::string>>& fields, Json& json) {
            for (const auto& [key, text] : fields) {
                const auto component = json.find(key);
                if (component == json.end() || !component->is_object()) {
                    continue;
                }
                const Json parsed = Json::parse(text); // gardé : items() ne prolonge pas la vie d'un temporaire
                for (const auto& [field, value] : parsed.items()) {
                    if (!component->contains(field)) {
                        (*component)[field] = value;
                    }
                }
            }
        }

        // Composants de l'entité, sous leur clé : enregistrés dans l'ordre d'enregistrement (le fichier ne change
        // pas d'une sauvegarde à l'autre), puis les inconnus gardés tels quels.
        void WriteComponents(const Scene& scene, const ComponentRegistry& components, Entity entity, Json& json) {
            for (std::size_t i = 0; i < components.GetCount(); ++i) {
                const ComponentInfo& info = components.Get(i);
                if (const void* component = info.get(scene.GetRegistry(), entity)) {
                    json[info.key] = ComponentToJson(info, component);
                }
            }
            if (const auto* unknown = scene.TryGet<UnknownComponentsComponent>(entity)) {
                for (const auto& [key, text] : unknown->components) {
                    if (!json.contains(key)) { // enregistré entre-temps : la version à jour l'emporte
                        json[key] = Json::parse(text);
                    }
                }
                AddUnknownFields(unknown->fields, json);
            }
        }

        // Scene : fichier de scène (exemplaires de prefabs réduits à leurs différences). Snapshot : instantané, tout
        // écrit, liens aux prefabs compris. Prefab : tout écrit, sans lien (SavePrefab refuse les exemplaires).
        enum class WriteMode : std::uint8_t { Scene, Snapshot, Prefab };

        struct ComponentData {
            const ComponentInfo* info;
            std::shared_ptr<void> instance;
        };

        // Entité lue et vérifiée, avant toute modification de la scène.
        struct EntityData {
            Uuid id;
            std::string name;
            std::optional<Uuid> parent;
            Math::Vector3i64 sector;
            std::vector<ComponentData> components;
            UnknownComponentsComponent unknown;
            // Exemplaire de prefab : chemin du prefab (racine seulement), entité du prefab et racine de l'exemplaire
            // (pièces, racine comprise).
            std::string prefab;
            Uuid source;
            Uuid instance;
            // Exemplaire dont le prefab est illisible : ses différences telles quelles (MissingPrefabComponent).
            std::optional<std::string> missingPrefab;
        };

        EntityData ReadEntity(const ComponentRegistry& components, const Json& json, std::size_t index, Warnings* warnings);

        // Nom d'une entité dans un avertissement : son identifiant si elle n'en a pas.
        std::string Label(const EntityData& data) {
            return data.name.empty() ? data.id.ToString() : data.name;
        }

        // Lecture d'un prefab (texte d'un .prefab.json) : ses entités, la racine d'abord. Lève une erreur.
        std::vector<EntityData> ReadPrefab(const ComponentRegistry& components, std::string_view text, Warnings* warnings) {
            const Json document = Json::parse(text);
            if (document.value("format", std::string{}) != PrefabFormatName) {
                throw std::runtime_error(std::format("ce n'est pas un prefab Flux (« format » différent de « {} »)", PrefabFormatName));
            }
            CheckVersions(document, warnings);
            const Json& list = document.at("entities");
            std::vector<EntityData> entities;
            entities.reserve(list.size());
            for (std::size_t i = 0; i < list.size(); ++i) {
                if (list[i].is_object() && (list[i].contains("prefab") || list[i].contains("prefabSource"))) {
                    throw std::runtime_error("un prefab dans un prefab n'est pas encore géré");
                }
                entities.push_back(ReadEntity(components, list[i], i, warnings));
            }
            // Une racine, puis ses descendants : chacun après son parent.
            if (entities.empty() || entities[0].parent) {
                throw std::runtime_error("la première entité doit être la racine du prefab");
            }
            for (std::size_t i = 1; i < entities.size(); ++i) {
                const std::optional<Uuid>& parent = entities[i].parent;
                if (!parent || std::ranges::none_of(entities.begin(), entities.begin() + static_cast<std::ptrdiff_t>(i),
                                                    [&](const EntityData& data) { return data.id == *parent; })) {
                    throw std::runtime_error(std::format("« {} » doit suivre son parent, dans le prefab", entities[i].name));
                }
            }
            return entities;
        }

        // Ce que la scène garde d'un prefab pour ne pas le relire à chaque exemplaire : son texte, ou l'erreur.
        class PrefabTexts {
            public:
            explicit PrefabTexts(const PrefabReader& reader) : m_reader(reader) {}

            const std::expected<std::string, std::string>& Get(const std::string& path) {
                auto found = m_texts.find(path);
                if (found == m_texts.end()) {
                    found = m_texts.emplace(path, m_reader ? m_reader(path)
                                                           : std::unexpected(std::string("aucun dossier d'assets où le lire"))).first;
                }
                return found->second;
            }

            private:
            const PrefabReader& m_reader;
            std::unordered_map<std::string, std::expected<std::string, std::string>> m_texts;
        };

        // Entités du prefab au format du fichier (champs absents du fichier remis à leur valeur par défaut), par
        // identifiant dans le prefab : la base dont un exemplaire n'écrit que les différences. Vide si le prefab est
        // illisible : tout est alors écrit.
        struct Baseline {
            std::string name;
            Json components;
        };
        std::unordered_map<Uuid, Baseline> ReadBaseline(const ComponentRegistry& components, PrefabTexts& prefabs,
                                                        const std::string& path) {
            std::unordered_map<Uuid, Baseline> baseline;
            const auto& text = prefabs.Get(path);
            if (!text) {
                return baseline;
            }
            try {
                for (const EntityData& data : ReadPrefab(components, *text, nullptr)) {
                    Json json = Json::object();
                    for (const ComponentData& component : data.components) {
                        json[component.info->key] = ComponentToJson(*component.info, component.instance.get());
                    }
                    for (const auto& [key, value] : data.unknown.components) {
                        json[key] = Json::parse(value);
                    }
                    AddUnknownFields(data.unknown.fields, json);
                    baseline.emplace(data.id, Baseline{data.name, std::move(json)});
                }
            } catch (const std::exception&) {
                baseline.clear(); // prefab abîmé : tout écrire, rien ne se perd
            }
            return baseline;
        }

        // Ce qui diffère du prefab sur une pièce : nom, champs changés, composants ajoutés (en entier), retirés.
        // Un composant inconnu (non enregistré) est écrit en entier s'il diffère : on ne sait pas lire ses champs à part.
        Json Differences(const ComponentRegistry& components, const Json& current, const std::string& name, const Baseline* base,
                         bool root) {
            Json differences = Json::object();
            if (!root && (!base || base->name != name)) {
                differences["name"] = name;
            }
            for (const auto& [key, value] : current.items()) {
                if (!base || !base->components.contains(key)) {
                    differences[key] = value;
                    continue;
                }
                const auto original = base->components.find(key);
                if (components.Find(key) && value.is_object() && original->is_object()) {
                    Json fields = Json::object();
                    for (const auto& [field, fieldValue] : value.items()) {
                        if (const auto before = original->find(field); before == original->end() || *before != fieldValue) {
                            fields[field] = fieldValue;
                        }
                    }
                    if (!fields.empty()) {
                        differences[key] = std::move(fields);
                    }
                } else if (value != *original) {
                    differences[key] = value;
                }
            }
            if (base) {
                Json removed = Json::array();
                for (const auto& [key, value] : base->components.items()) {
                    if (!current.contains(key)) {
                        removed.push_back(key);
                    }
                }
                if (!removed.empty()) {
                    differences["removed"] = std::move(removed);
                }
            }
            return differences;
        }

        void WriteEntity(const Scene& scene, const ComponentRegistry& components, Entity entity, Json& entities,
                         bool withDescendants, WriteMode mode, PrefabTexts* prefabs);

        // Exemplaire de prefab dans un fichier de scène : sa racine, le chemin du prefab, les différences de chaque
        // pièce (par identifiant dans le prefab), puis les entités ajoutées sous ses pièces.
        void WriteInstance(const Scene& scene, const ComponentRegistry& components, Entity root, Json& entities,
                           PrefabTexts& prefabs) {
            const std::string& path = scene.Get<PrefabInstanceComponent>(root).prefab;
            const std::unordered_map<Uuid, Baseline> baseline = ReadBaseline(components, prefabs, path);
            Json json;
            json["id"] = scene.GetId(root).ToString();
            json["name"] = scene.Get<NameComponent>(root).name;
            if (const Entity parent = scene.GetParent(root); parent != NullEntity) {
                json["parent"] = scene.GetId(parent).ToString();
            }
            if (const auto* sector = scene.TryGet<SectorComponent>(root); sector && sector->sector != Math::Vector3i64{}) {
                json["sector"] = ToJson(sector->sector);
            }
            json["prefab"] = path;
            Json overrides = Json::object();
            std::vector<Entity> added; // entités ajoutées sous les pièces, écrites après l'exemplaire
            std::function<void(Entity)> visit = [&](Entity member) {
                const Uuid source = scene.Get<PrefabLinkComponent>(member).source;
                const auto base = baseline.find(source);
                // Pièce retirée du prefab depuis : elle disparaît avec lui (sauf prefab illisible : tout est gardé).
                if (base != baseline.end() || baseline.empty()) {
                    Json current = Json::object();
                    WriteComponents(scene, components, member, current);
                    Json differences = Differences(components, current, scene.Get<NameComponent>(member).name,
                                                   base != baseline.end() ? &base->second : nullptr, member == root);
                    if (!differences.empty()) {
                        overrides[source.ToString()] = std::move(differences);
                    }
                }
                scene.ForEachChild(member, [&](Entity child) {
                    if (IsMember(scene, child, root)) {
                        visit(child);
                    } else {
                        added.push_back(child);
                    }
                });
            };
            visit(root);
            if (!overrides.empty()) {
                json["overrides"] = std::move(overrides);
            }
            entities.push_back(std::move(json));
            for (const Entity child : added) {
                WriteEntity(scene, components, child, entities, true, WriteMode::Scene, &prefabs);
            }
        }

        void WriteEntity(const Scene& scene, const ComponentRegistry& components, Entity entity, Json& entities,
                         bool withDescendants, WriteMode mode, PrefabTexts* prefabs) {
            if (mode == WriteMode::Scene && scene.TryGet<PrefabInstanceComponent>(entity) && IsMember(scene, entity, entity)) {
                WriteInstance(scene, components, entity, entities, *prefabs);
                return;
            }
            Json json;
            json["id"] = scene.GetId(entity).ToString();
            json["name"] = scene.Get<NameComponent>(entity).name;
            if (const Entity parent = scene.GetParent(entity); parent != NullEntity) {
                json["parent"] = scene.GetId(parent).ToString();
            }
            if (const auto* sector = scene.TryGet<SectorComponent>(entity); sector && sector->sector != Math::Vector3i64{}) {
                json["sector"] = ToJson(sector->sector);
            }
            // Exemplaire dont le prefab était illisible au chargement : son lien et ses différences, tels quels ; ses
            // composants (une place par défaut) n'en sont pas, le fichier ne change pas.
            const auto* missing = mode != WriteMode::Prefab ? scene.TryGet<MissingPrefabComponent>(entity) : nullptr;
            if (missing) {
                json["prefab"] = scene.Get<PrefabInstanceComponent>(entity).prefab;
                if (!missing->overrides.empty()) {
                    json["overrides"] = Json::parse(missing->overrides);
                }
            } else if (mode == WriteMode::Snapshot) {
                if (const auto* instance = scene.TryGet<PrefabInstanceComponent>(entity)) {
                    json["prefab"] = instance->prefab;
                }
                if (const auto* link = scene.TryGet<PrefabLinkComponent>(entity); link && scene.IsValid(link->instance)) {
                    json["prefabSource"] = link->source.ToString();
                    json["prefabInstance"] = scene.GetId(link->instance).ToString();
                }
            }
            if (!missing) {
                WriteComponents(scene, components, entity, json);
            }
            entities.push_back(std::move(json));

            if (withDescendants) {
                scene.ForEachChild(entity, [&](Entity child) { WriteEntity(scene, components, child, entities, true, mode, prefabs); });
            }
        }

        // Anciens champs à convertir (ComponentInfo::convertedFields), gardés jusqu'à la fin du composant.
        struct ConvertedValue
        {
            const ComponentInfo::ConvertedField* field;
            double number;
            std::string text;
        };
        using ConvertedValues = std::vector<ConvertedValue>;

        bool KeepConverted(const ComponentInfo& info, const std::string& fieldKey, const Json& value, ConvertedValues& converted) {
            const ComponentInfo::ConvertedField* field = info.FindConvertedField(fieldKey);
            if (!field) {
                return false;
            }
            if (value.is_number() && field->convert) {
                converted.push_back({field, value.get<double>(), {}});
            } else if (value.is_string() && field->convertText) {
                converted.push_back({field, 0.0, value.get<std::string>()});
            }
            return true;
        }

        void ApplyConverted(const ConvertedValues& converted, void* instance) {
            for (const ConvertedValue& value : converted) {
                if (value.field->convert) {
                    value.field->convert(instance, value.number);
                } else {
                    value.field->convertText(instance, value.text);
                }
            }
        }

        // Anciens champs devenus un autre composant (ComponentInfo::movedFields), appliqués une fois l'entité lue.
        using MovedValues = std::vector<std::pair<const ComponentInfo::MovedField*, double>>;

        // Champs d'un composant lus dans `instance`. Lève une erreur : pas un objet, champ inconnu (fichier d'une version
        // plus récente du moteur ou d'une autre branche), valeur invalide. Les champs absents gardent leur valeur.
        // Avec `skipped`, un champ illisible y est noté et garde sa valeur, sans erreur.
        // Avec `moved`, un champ déplacé vers un autre composant y est noté ; sans lui, il est ignoré.
        // Avec `unknown`, un champ inconnu y est gardé tel quel au lieu de lever une erreur.
        void ReadComponentFields(const ComponentInfo& info, const Json& value, void* instance,
                                 std::vector<std::string>* skipped = nullptr, MovedValues* moved = nullptr,
                                 Json* unknown = nullptr) {
            if (!value.is_object()) {
                throw std::runtime_error("un objet { ... } est attendu");
            }
            ConvertedValues converted;
            for (const auto& [fieldKey, fieldValue] : value.items()) {
                const FieldInfo* field = info.FindField(fieldKey);
                if (!field && std::ranges::contains(info.removedFields, fieldKey)) {
                    continue; // ancienne version : sa valeur est perdue, le champ reprend sa valeur par défaut
                }
                if (!field && KeepConverted(info, fieldKey, fieldValue, converted)) {
                    continue;
                }
                if (const ComponentInfo::MovedField* movedField = field ? nullptr : info.FindMovedField(fieldKey)) {
                    if (moved && fieldValue.is_number()) {
                        moved->emplace_back(movedField, fieldValue.get<double>());
                    }
                    continue;
                }
                if (!field && unknown) {
                    (*unknown)[fieldKey] = fieldValue;
                    continue;
                }
                try {
                    if (!field) {
                        throw std::runtime_error(std::format("pas de champ « {} » dans ce moteur", fieldKey));
                    }
                    ReadField(*field, fieldValue, field->access(instance));
                } catch (const std::exception& error) {
                    if (!skipped) {
                        throw;
                    }
                    skipped->emplace_back(error.what());
                }
            }
            ApplyConverted(converted, instance);
        }

        // Composant présent sur toutes les entités (NotRemovable : la transformation) : jamais mis de côté, il serait
        // remplacé par celui par défaut à l'enregistrement. Seuls ses champs illisibles gardent leur valeur.
        bool ReadRequiredComponent(const ComponentInfo& info, const Json& value, void* instance, const EntityData& data,
                                   Warnings* warnings) {
            if (info.removable || !value.is_object()) {
                return false;
            }
            std::vector<std::string> skipped;
            ReadComponentFields(info, value, instance, &skipped);
            for (const std::string& error : skipped) {
                Warn(warnings, std::format("« {} », {} : {}, ignoré",
                                           Label(data), info.key, error));
            }
            return true;
        }

        // Composant illisible : pas chargé, mais gardé tel quel (comme un composant inconnu) et réécrit à
        // l'enregistrement, pour ne rien perdre. Il revient quand le moteur sait de nouveau le lire.
        void KeepUnreadable(EntityData& data, const std::string& key, const Json& value, std::string_view error,
                            Warnings* warnings) {
            Warn(warnings, std::format("« {} » : composant « {} » non chargé, gardé tel quel ({})",
                                       Label(data), key, error));
            std::erase_if(data.unknown.components, [&](const auto& c) { return c.first == key; });
            data.unknown.components.emplace_back(key, value.dump());
        }

        // Champs inconnus d'un composant chargé (scène d'une autre branche ou d'un moteur plus récent) : le composant
        // reste utilisable, les champs sont gardés et réécrits à l'enregistrement. Un avertissement les nomme.
        void KeepUnknownFields(EntityData& data, const std::string& key, Json unknown, Warnings* warnings) {
            if (unknown.empty()) {
                return;
            }
            auto entry = std::ranges::find(data.unknown.fields, key, [](const auto& f) { return f.first; });
            std::string names;
            for (const auto& [field, value] : unknown.items()) {
                names += (names.empty() ? "« " : ", « ") + field + " »";
            }
            Warn(warnings, std::format("« {} », {} : champ(s) {} inconnu(s) dans ce moteur, gardé(s) tel(s) quel(s)",
                                       Label(data), key, names));
            if (entry != data.unknown.fields.end()) {
                Json merged = Json::parse(entry->second);
                merged.update(unknown);
                entry->second = merged.dump();
            } else {
                data.unknown.fields.emplace_back(key, unknown.dump());
            }
        }

        // Valeurs des champs déplacés : dans le composant cible, ajouté s'il manque et si le champ le demande.
        void ApplyMoved(const ComponentRegistry& components, EntityData& data, const MovedValues& moved) {
            for (const auto& [field, value] : moved) {
                const ComponentInfo* target = components.Find(field->target);
                if (!target) {
                    continue;
                }
                auto component = std::ranges::find(data.components, target, &ComponentData::info);
                if (component == data.components.end()) {
                    if (!field->create(value)) {
                        continue;
                    }
                    data.components.push_back({target, target->create()});
                    component = data.components.end() - 1;
                }
                field->convert(component->instance.get(), value);
            }
        }

        // Applique à une pièce ce qu'un exemplaire change de son prefab (voir Differences).
        void ApplyOverrides(const ComponentRegistry& components, EntityData& data, const Json& overrides, bool root,
                            Warnings* warnings) {
            if (!overrides.is_object()) {
                Warn(warnings, std::format("« {} » : différences avec le prefab illisibles, ignorées", Label(data)));
                return;
            }
            for (const auto& [key, value] : overrides.items()) {
                if (key == "name") {
                    if (!root && value.is_string()) {
                        data.name = value.get<std::string>();
                    }
                    continue;
                }
                if (key == "removed") {
                    for (const Json& removed : value) {
                        if (!removed.is_string()) {
                            continue;
                        }
                        const std::string component = removed.get<std::string>();
                        std::erase_if(data.components, [&](const ComponentData& c) { return c.info->key == component; });
                        std::erase_if(data.unknown.components, [&](const auto& c) { return c.first == component; });
                        std::erase_if(data.unknown.fields, [&](const auto& f) { return f.first == component; });
                    }
                    continue;
                }
                const ComponentInfo* info = components.Find(key);
                if (!info) {
                    std::erase_if(data.unknown.components, [&](const auto& c) { return c.first == key; });
                    data.unknown.components.emplace_back(key, value.dump());
                    continue;
                }
                auto component = std::ranges::find(data.components, info, &ComponentData::info);
                if (component != data.components.end()
                    && ReadRequiredComponent(*info, value, component->instance.get(), data, warnings)) {
                    continue;
                }
                // Vérifié à part d'abord : une erreur ne laisse pas le composant du prefab à moitié changé.
                Json unknown = Json::object();
                try {
                    ReadComponentFields(*info, value, info->create().get(), nullptr, nullptr, &unknown);
                } catch (const std::exception& error) {
                    std::erase_if(data.components, [&](const ComponentData& c) { return c.info == info; });
                    KeepUnreadable(data, key, value, error.what(), warnings);
                    continue;
                }
                component = std::ranges::find(data.components, info, &ComponentData::info);
                if (component == data.components.end()) {
                    data.components.push_back({info, info->create()});
                    component = data.components.end() - 1;
                }
                MovedValues moved;
                ReadComponentFields(*info, value, component->instance.get(), nullptr, &moved, &unknown);
                ApplyMoved(components, data, moved);
                if (!unknown.empty()) {
                    KeepUnknownFields(data, key, std::move(unknown), warnings);
                }
            }
        }

        // Entités d'un exemplaire de prefab : celles du prefab, avec les identifiants de l'exemplaire et ses
        // différences. `root` : la racine telle que lue dans la scène (identifiant, nom, parent, secteur).
        void ExpandInstance(const ComponentRegistry& components, const std::string& text, const EntityData& root,
                            const Json* overrides, std::vector<EntityData>& out, Warnings* warnings) {
            std::vector<EntityData> entities = ReadPrefab(components, text, warnings);
            const Uuid rootSource = entities[0].id;
            for (std::size_t i = 0; i < entities.size(); ++i) {
                EntityData& data = entities[i];
                const Uuid source = data.id;
                if (i == 0) {
                    data.id = root.id;
                    data.name = root.name;
                    data.parent = root.parent;
                    data.sector = root.sector;
                    data.prefab = root.prefab;
                } else {
                    data.id = MemberId(root.id, source);
                    data.parent = *data.parent == rootSource ? root.id : MemberId(root.id, *data.parent);
                }
                data.source = source;
                data.instance = root.id;
                if (overrides) {
                    if (const auto found = overrides->find(source.ToString()); found != overrides->end()) {
                        ApplyOverrides(components, data, *found, i == 0, warnings);
                    }
                }
                out.push_back(std::move(data));
            }
        }

        EntityData ReadEntity(const ComponentRegistry& components, const Json& json, std::size_t index, Warnings* warnings) {
            const auto fail = [&](std::string_view message) {
                return std::runtime_error(std::format("entité n°{} : {}", index + 1, message));
            };
            if (!json.is_object()) {
                throw fail("un objet { ... } est attendu");
            }

            EntityData data;
            const auto id = Uuid::Parse(json.at("id").get<std::string>());
            if (!id) {
                throw fail("« id » doit faire 16 chiffres hexadécimaux, et ne pas valoir 0");
            }
            data.id = *id;
            data.name = json.value("name", std::string{});
            if (const auto parent = json.find("parent"); parent != json.end() && !parent->is_null()) {
                data.parent = Uuid::Parse(parent->get<std::string>());
                if (!data.parent) {
                    throw fail("« parent » n'est pas un identifiant valide");
                }
            }
            if (const auto sector = json.find("sector"); sector != json.end()) {
                const auto s = ReadArray<std::int64_t, 3>(*sector, "sector");
                data.sector = {s[0], s[1], s[2]};
            }
            data.prefab = json.value("prefab", std::string{});
            if (const auto source = json.find("prefabSource"); source != json.end()) {
                const auto sourceId = Uuid::Parse(source->get<std::string>());
                const auto instanceId = Uuid::Parse(json.value("prefabInstance", std::string{}));
                if (!sourceId || !instanceId) {
                    throw fail("« prefabSource » et « prefabInstance » doivent être des identifiants valides");
                }
                data.source = *sourceId;
                data.instance = *instanceId;
            }

            MovedValues moved;
            for (const auto& [key, value] : json.items()) {
                if (IsEntityKey(key)) {
                    continue;
                }
                const ComponentInfo* info = components.Find(key);
                if (!info) {
                    data.unknown.components.emplace_back(key, value.dump());
                    continue;
                }
                // Champs absents : valeurs par défaut du composant, pour pouvoir écrire une scène à la main sans tout préciser.
                ComponentData component{info, info->create()};
                if (ReadRequiredComponent(*info, value, component.instance.get(), data, warnings)) {
                    data.components.push_back(std::move(component));
                    continue;
                }
                MovedValues entityMoved;
                Json unknown = Json::object();
                try {
                    ReadComponentFields(*info, value, component.instance.get(), nullptr, &entityMoved, &unknown);
                } catch (const std::exception& error) {
                    KeepUnreadable(data, key, value, error.what(), warnings);
                    continue;
                }
                KeepUnknownFields(data, key, std::move(unknown), warnings);
                data.components.push_back(std::move(component));
                std::ranges::move(entityMoved, std::back_inserter(moved));
            }
            ApplyMoved(components, data, moved);
            return data;
        }

        // Liste d'entités d'un fichier (scène ou prefab), exemplaires de prefabs dépliés.
        std::vector<EntityData> ReadEntities(const ComponentRegistry& components, const Json& list, PrefabTexts& prefabs,
                                             Warnings* warnings) {
            std::vector<EntityData> entities;
            entities.reserve(list.size());
            for (std::size_t i = 0; i < list.size(); ++i) {
                EntityData data = ReadEntity(components, list[i], i, warnings);
                if (data.prefab.empty()) {
                    entities.push_back(std::move(data));
                    continue;
                }
                const std::string path = data.prefab;
                const auto overrides = list[i].find("overrides");
                const auto& text = prefabs.Get(path);
                std::string error = text ? std::string{} : text.error();
                if (text) {
                    // Déplié à part : une erreur au milieu ne laisse pas d'exemplaire à moitié ajouté.
                    std::vector<EntityData> expanded;
                    try {
                        ExpandInstance(components, *text, data, overrides != list[i].end() ? &*overrides : nullptr, expanded,
                                       warnings);
                        std::ranges::move(expanded, std::back_inserter(entities));
                        continue;
                    } catch (const std::exception& e) {
                        error = e.what();
                    }
                }
                // Prefab introuvable ou illisible : l'exemplaire reste, vide, avec son lien et ses différences, réécrits
                // tels quels. Il revient en entier quand le prefab revient.
                Warn(warnings, std::format("« {} » : prefab {} illisible ({}), gardé vide jusqu'au retour du fichier",
                                           Label(data), path, error));
                data.missingPrefab = overrides != list[i].end() ? overrides->dump() : std::string{};
                entities.push_back(std::move(data));
            }
            return entities;
        }

        // Crée les entités lues (parents d'abord ou plus haut dans la liste, ou déjà dans la scène), avec leurs
        // composants et leurs liens aux prefabs. Liens posés dans l'ordre de la liste : l'ordre des enfants est conservé.
        void CreateEntities(Scene& scene, std::vector<EntityData>& entities) {
            for (const EntityData& data : entities) {
                scene.CreateEntity(data.name, NullEntity, data.id);
            }
            for (EntityData& data : entities) {
                const Entity entity = scene.FindById(data.id);
                if (data.parent) {
                    scene.SetParent(entity, scene.FindById(*data.parent));
                } else if (data.sector != Math::Vector3i64{}) {
                    scene.Add<SectorComponent>(entity, data.sector);
                }
                for (const ComponentData& component : data.components) {
                    component.info->emplace(scene.GetRegistry(), entity, component.instance.get());
                }
                if (!data.unknown.components.empty() || !data.unknown.fields.empty()) {
                    scene.Add<UnknownComponentsComponent>(entity, std::move(data.unknown));
                }
                if (!data.prefab.empty()) {
                    scene.Add<PrefabInstanceComponent>(entity, data.prefab);
                }
                if (data.missingPrefab) {
                    scene.Add<MissingPrefabComponent>(entity, std::move(*data.missingPrefab));
                }
                if (data.source) {
                    scene.Add<PrefabLinkComponent>(entity, scene.FindById(data.instance), data.source);
                }
            }
        }
    }

    PrefabReader ReadPrefabsFrom(std::filesystem::path assetsDirectory) {
        // Textes gardés tant que le fichier ne change pas (date et taille) : l'inspecteur compare chaque image une
        // pièce à son prefab sans relire le disque.
        struct Cached
        {
            std::filesystem::file_time_type time;
            std::uintmax_t size = 0;
            std::string text;
        };
        auto cache = std::make_shared<std::unordered_map<std::string, Cached>>();
        return [directory = std::move(assetsDirectory), cache](std::string_view path) -> std::expected<std::string, std::string> {
            const std::filesystem::path file = directory / Platform::PathFromUtf8(path);
            std::error_code error;
            const auto time = std::filesystem::last_write_time(file, error);
            const auto size = error ? 0 : std::filesystem::file_size(file, error);
            if (error) {
                cache->erase(std::string(path));
                return std::unexpected(std::format("fichier introuvable : {}", path));
            }
            if (const auto found = cache->find(std::string(path)); found != cache->end() && found->second.time == time
                                                                    && found->second.size == size) {
                return found->second.text;
            }
            std::ifstream stream(file, std::ios::binary);
            if (!stream) {
                return std::unexpected(std::format("fichier illisible : {}", path));
            }
            std::ostringstream text;
            text << stream.rdbuf();
            (*cache)[std::string(path)] = {time, size, text.str()};
            return text.str();
        };
    }

    std::string SaveToString(const Scene& scene, const ComponentRegistry& components, const PrefabReader& prefabs) {
        PrefabTexts texts(prefabs);
        Json entities = Json::array();
        scene.ForEachRoot([&](Entity root) { WriteEntity(scene, components, root, entities, true, WriteMode::Scene, &texts); });

        Json document;
        document["format"] = FormatName;
        document["version"] = FormatVersion;
        document[EngineVersionKey] = SceneFormatVersion;
        document["entities"] = std::move(entities);
        return CompactNumberArrays(document.dump(2)) + '\n';
    }

    namespace {
        // `origin` : ce qui est lu (nom du fichier), au début des avertissements.
        std::expected<void, std::string> LoadDocument(Scene& scene, const ComponentRegistry& components, std::string_view text,
                                                      const PrefabReader& prefabs, std::string_view origin) {
            PrefabTexts texts(prefabs);
            std::vector<EntityData> entities;
            Warnings warnings;
            try {
                const Json document = Json::parse(text);
                const std::string format = document.value("format", std::string{});
                if (format != FormatName && format != PrefabFormatName) {
                    return std::unexpected(std::format("ce n'est pas une scène Flux (« format » différent de « {} »)", FormatName));
                }
                try {
                    CheckVersions(document, &warnings);
                    entities = ReadEntities(components, document.at("entities"), texts, &warnings);
                } catch (const IncompatibleError& error) {
                    return std::unexpected(FormatIncompatible(format, error.what()));
                }
            } catch (const std::exception& error) {
                return std::unexpected(std::string(error.what()));
            }

            // Vérifie les références avant de toucher à la scène.
            std::unordered_map<Uuid, std::size_t> indexById;
            for (std::size_t i = 0; i < entities.size(); ++i) {
                if (!indexById.emplace(entities[i].id, i).second) {
                    return std::unexpected(std::format("identifiant {} utilisé deux fois", entities[i].id.ToString()));
                }
            }
            for (EntityData& data : entities) {
                // Parent absent (pièce d'un prefab illisible, fichier modifié à la main) : l'entité reste, à la racine.
                if (data.parent && !indexById.contains(*data.parent)) {
                    Warn(&warnings, std::format("« {} » a pour parent {}, absent du fichier : placé à la racine de la scène",
                                                Label(data), data.parent->ToString()));
                    data.parent.reset();
                }
                if (data.source && !indexById.contains(data.instance)) {
                    return std::unexpected(std::format("« {} » est la pièce d'un prefab absent du fichier", data.name));
                }
            }
            // Un parent qui serait son propre ancêtre rendrait la hiérarchie infinie.
            for (const EntityData& data : entities) {
                std::size_t steps = 0;
                for (std::optional<Uuid> ancestor = data.parent; ancestor; ancestor = entities[indexById.at(*ancestor)].parent) {
                    if (++steps > entities.size()) {
                        return std::unexpected(std::format("boucle dans la hiérarchie autour de « {} »", data.name));
                    }
                }
            }

            scene.Clear();
            CreateEntities(scene, entities);
            WriteWarnings(origin, warnings);
            return {};
        }
    }

    std::expected<void, std::string> LoadFromString(Scene& scene, const ComponentRegistry& components, std::string_view text,
                                                    const PrefabReader& prefabs) {
        return LoadDocument(scene, components, text, prefabs, "scène");
    }

    std::string SaveComponent(const ComponentInfo& info, const void* component,
                              const std::function<bool(const FieldInfo&)>& keep) {
        Json fields = Json::object();
        for (const FieldInfo& field : info.fields) {
            if (!keep || keep(field)) {
                fields[field.key] = WriteField(field, field.access(const_cast<void*>(component)));
            }
        }
        Json json = Json::object();
        json[info.key] = std::move(fields);
        return json.dump();
    }

    std::expected<void, std::string> LoadComponent(const ComponentInfo& info, void* component, std::string_view text) {
        const Json json = Json::parse(text, nullptr, false);
        if (json.is_discarded() || !json.is_object() || json.size() != 1 || !json.begin()->is_object()) {
            return std::unexpected(std::string("pas un composant copié"));
        }
        if (json.begin().key() != info.key) {
            return std::unexpected(std::format("composant « {} », pas « {} »", json.begin().key(), info.key));
        }
        // Lu dans une copie, puis recopié : un champ illisible ne laisse pas le composant à moitié changé.
        const std::shared_ptr<void> copy = info.create();
        try {
            const Json current = ComponentToJson(info, component);
            for (const FieldInfo& field : info.fields) {
                ReadField(field, current.at(field.key), field.access(copy.get()));
            }
            for (const auto& [key, value] : json.begin()->items()) {
                const FieldInfo* field = info.FindField(key);
                if (!field) {
                    return std::unexpected(std::format("champ inconnu « {} »", key));
                }
                ReadField(*field, value, field->access(copy.get()));
            }
        } catch (const std::exception& error) {
            return std::unexpected(std::string(error.what()));
        }
        const Json result = ComponentToJson(info, copy.get());
        for (const FieldInfo& field : info.fields) {
            ReadField(field, result.at(field.key), field.access(component));
        }
        return {};
    }

    std::string SaveEntity(const Scene& scene, const ComponentRegistry& components, Entity entity, bool withDescendants) {
        Json entities = Json::array();
        WriteEntity(scene, components, entity, entities, withDescendants, WriteMode::Snapshot, nullptr);
        Json snapshot;
        snapshot["format"] = SnapshotFormatName;
        if (const Entity next = scene.GetNextSibling(entity); next != NullEntity) {
            snapshot["before"] = scene.GetId(next).ToString();
        }
        snapshot["entities"] = std::move(entities);
        return snapshot.dump();
    }

    std::expected<void, std::string> RestoreEntity(Scene& scene, const ComponentRegistry& components, std::string_view text) {
        std::vector<EntityData> entities;
        std::optional<Uuid> before;
        try {
            const Json snapshot = Json::parse(text);
            if (snapshot.value("format", std::string{}) != SnapshotFormatName) {
                return std::unexpected("ce n'est pas un instantané d'entité");
            }
            if (const auto next = snapshot.find("before"); next != snapshot.end()) {
                before = Uuid::Parse(next->get<std::string>());
            }
            const Json& list = snapshot.at("entities");
            for (std::size_t i = 0; i < list.size(); ++i) {
                EntityData& data = entities.emplace_back(ReadEntity(components, list[i], i, nullptr));
                if (!data.prefab.empty() && !data.source) { // exemplaire dont le prefab était illisible
                    const auto overrides = list[i].find("overrides");
                    data.missingPrefab = overrides != list[i].end() ? overrides->dump() : std::string{};
                }
            }
        } catch (const std::exception& error) {
            return std::unexpected(std::string(error.what()));
        }
        if (entities.empty()) {
            return std::unexpected("instantané vide");
        }
        // Chaque parent doit exister : dans la scène, ou plus haut dans l'instantané (qui liste les parents d'abord).
        for (std::size_t i = 0; i < entities.size(); ++i) {
            const std::optional<Uuid>& parent = entities[i].parent;
            const bool earlier = parent && std::ranges::any_of(entities.begin(), entities.begin() + static_cast<std::ptrdiff_t>(i),
                                                               [&](const EntityData& data) { return data.id == *parent; });
            if (parent && !earlier && scene.FindById(*parent) == NullEntity) {
                return std::unexpected(std::format("le parent de « {} » n'existe plus", entities[i].name));
            }
            if (parent && *parent == entities[i].id) {
                return std::unexpected(std::format("« {} » est son propre parent", entities[i].name));
            }
        }

        for (std::size_t i = 0; i < entities.size(); ++i) {
            EntityData& data = entities[i];
            const Entity parent = data.parent ? scene.FindById(*data.parent) : NullEntity;
            // Seule la première entité a une place à retrouver ; ses descendants suivent dans l'ordre.
            const Entity next = i == 0 && before ? scene.FindById(*before) : NullEntity;
            Entity entity = scene.FindById(data.id);
            if (entity == NullEntity) {
                entity = scene.CreateEntity(data.name, NullEntity, data.id);
                scene.SetParent(entity, parent, next);
            } else {
                scene.Get<NameComponent>(entity).name = data.name;
                // Autre parent, ou autre place parmi ses frères (ordre changé dans la hiérarchie) : remise en place.
                // Un frère de l'instantané introuvable ne déplace rien (pas de retour à la fin par erreur).
                const bool reordered = i == 0 && (!before || next != NullEntity) && scene.GetNextSibling(entity) != next;
                if (scene.GetParent(entity) != parent || reordered) {
                    scene.SetParent(entity, parent, next);
                }
            }
            if (parent == NullEntity && data.sector != Math::Vector3i64{}) {
                scene.Add<SectorComponent>(entity, data.sector);
            } else {
                scene.Remove<SectorComponent>(entity);
            }
            // Composants : ceux de l'instantané remplacent les actuels, les autres (facultatifs) sont retirés.
            for (std::size_t c = 0; c < components.GetCount(); ++c) {
                const ComponentInfo& info = components.Get(c);
                const auto saved = std::ranges::find(data.components, &info, &ComponentData::info);
                if (saved != data.components.end()) {
                    info.emplace(scene.GetRegistry(), entity, saved->instance.get());
                } else if (info.removable && info.get(scene.GetRegistry(), entity)) {
                    info.remove(scene.GetRegistry(), entity);
                }
            }
            if (data.unknown.components.empty() && data.unknown.fields.empty()) {
                scene.Remove<UnknownComponentsComponent>(entity);
            } else {
                scene.Add<UnknownComponentsComponent>(entity, std::move(data.unknown));
            }
            if (data.prefab.empty()) {
                scene.Remove<PrefabInstanceComponent>(entity);
            } else {
                scene.Add<PrefabInstanceComponent>(entity, data.prefab);
            }
            if (data.missingPrefab) {
                scene.Add<MissingPrefabComponent>(entity, std::move(*data.missingPrefab));
            } else {
                scene.Remove<MissingPrefabComponent>(entity);
            }
        }
        // Liens aux prefabs une fois toutes les entités là : la racine de l'exemplaire peut suivre ses pièces.
        for (const EntityData& data : entities) {
            const Entity entity = scene.FindById(data.id);
            const Entity instance = data.source ? scene.FindById(data.instance) : NullEntity;
            if (instance != NullEntity) {
                scene.Add<PrefabLinkComponent>(entity, instance, data.source);
            } else {
                scene.Remove<PrefabLinkComponent>(entity);
            }
        }
        return {};
    }

    std::expected<std::string, std::string> SavePrefab(const Scene& scene, const ComponentRegistry& components, Entity root,
                                                       PrefabIds ids) {
        bool linked = false;
        std::function<void(Entity)> check = [&](Entity entity) {
            linked = linked || scene.TryGet<PrefabInstanceComponent>(entity) || scene.TryGet<PrefabLinkComponent>(entity);
            scene.ForEachChild(entity, check);
        };
        check(root);
        if (linked) {
            return std::unexpected("il contient déjà un prefab (un prefab dans un prefab n'est pas encore géré)");
        }
        Json entities = Json::array();
        WriteEntity(scene, components, root, entities, true, WriteMode::Prefab, nullptr);
        // Identifiants dans le prefab : ceux qui redonnent ceux de la scène pour l'exemplaire `root` (MemberId).
        const Uuid rootId = scene.GetId(root);
        const auto source = [&](const Json& id) { return MemberId(rootId, *Uuid::Parse(id.get<std::string>())).ToString(); };
        for (Json& entity : entities) {
            if (ids == PrefabIds::ForInstance) {
                entity["id"] = source(entity["id"]);
                if (entity.contains("parent")) {
                    entity["parent"] = source(entity["parent"]);
                }
            }
        }
        // Racine à l'origine : chaque exemplaire a sa place.
        Json& top = entities[0];
        top.erase("parent");
        top.erase("sector");
        if (top.contains("transform")) {
            top["transform"]["position"] = Json::array({0.0, 0.0, 0.0});
        }

        Json document;
        document["format"] = PrefabFormatName;
        document["version"] = FormatVersion;
        document[EngineVersionKey] = SceneFormatVersion;
        document["entities"] = std::move(entities);
        return CompactNumberArrays(document.dump(2)) + '\n';
    }

    void LinkPrefab(Scene& scene, Entity root, std::string_view path) {
        const Uuid rootId = scene.GetId(root);
        scene.Add<PrefabInstanceComponent>(root, std::string(path));
        std::function<void(Entity)> link = [&](Entity entity) {
            scene.Add<PrefabLinkComponent>(entity, root, MemberId(rootId, scene.GetId(entity)));
            scene.ForEachChild(entity, link);
        };
        link(root);
    }

    std::expected<Entity, std::string> Instantiate(Scene& scene, const ComponentRegistry& components, std::string_view path,
                                                   const PrefabReader& prefabs, Entity parent) {
        if (!prefabs) {
            return std::unexpected("aucun dossier d'assets où lire le prefab");
        }
        const auto text = prefabs(path);
        if (!text) {
            return std::unexpected(text.error());
        }
        std::vector<EntityData> entities;
        Warnings warnings;
        try {
            EntityData root;
            root.id = Uuid::Generate();
            root.prefab = std::string(path);
            if (parent != NullEntity) {
                root.parent = scene.GetId(parent);
            }
            ExpandInstance(components, *text, root, nullptr, entities, &warnings);
        } catch (const IncompatibleError& error) {
            return std::unexpected(FormatIncompatible(PrefabFormatName, std::format("{} : {}", path, error.what())));
        } catch (const std::exception& error) {
            return std::unexpected(std::format("prefab {} : {}", path, error.what()));
        }
        // Le nom de la racine du prefab (ExpandInstance garde celui de l'exemplaire, ici vide).
        try {
            entities[0].name = ReadPrefab(components, *text, nullptr)[0].name;
        } catch (const std::exception&) {
        }
        for (const EntityData& data : entities) {
            if (scene.FindById(data.id) != NullEntity) {
                return std::unexpected("identifiant déjà pris dans la scène"); // une chance sur des milliards
            }
        }
        CreateEntities(scene, entities);
        WriteWarnings(std::format("prefab {}", path), warnings);
        return scene.FindById(entities[0].id);
    }

    namespace {
        // Pièce, chemin de son prefab et base du prefab ; nullptr si ce n'est pas une pièce.
        const PrefabLinkComponent* FindLink(const Scene& scene, Entity entity, std::string& path) {
            const auto* link = scene.TryGet<PrefabLinkComponent>(entity);
            if (!link || !scene.IsValid(link->instance)) {
                return nullptr;
            }
            const auto* instance = scene.TryGet<PrefabInstanceComponent>(link->instance);
            if (!instance) {
                return nullptr;
            }
            path = instance->prefab;
            return link;
        }
    }

    PrefabOverrides GetPrefabOverrides(const Scene& scene, const ComponentRegistry& components, Entity entity,
                                       const PrefabReader& prefabs) {
        PrefabOverrides result;
        std::string path;
        const PrefabLinkComponent* link = FindLink(scene, entity, path);
        if (!link) {
            return result;
        }
        PrefabTexts texts(prefabs);
        const std::unordered_map<Uuid, Baseline> baseline = ReadBaseline(components, texts, path);
        const auto base = baseline.find(link->source);
        if (base == baseline.end()) {
            return result;
        }
        result.known = true;
        Json current = Json::object();
        WriteComponents(scene, components, entity, current);
        const Json differences = Differences(components, current, scene.Get<NameComponent>(entity).name, &base->second,
                                             link->instance == entity);
        for (const auto& [key, value] : differences.items()) {
            if (key == "name") {
                result.name = true;
            } else if (key == "removed") {
                for (const Json& removed : value) {
                    result.removed.push_back(removed.get<std::string>());
                }
            } else if (!base->second.components.contains(key) || !components.Find(key)) {
                result.added.push_back(key);
            } else {
                for (const auto& [field, fieldValue] : value.items()) {
                    result.fields.emplace_back(key, field);
                }
            }
        }
        return result;
    }

    bool RevertToPrefab(Scene& scene, const ComponentRegistry& components, Entity entity, std::string_view key,
                        const PrefabReader& prefabs) {
        std::string path;
        const PrefabLinkComponent* link = FindLink(scene, entity, path);
        const ComponentInfo* info = components.Find(key);
        if (!link || !info) {
            return false;
        }
        PrefabTexts texts(prefabs);
        const std::unordered_map<Uuid, Baseline> baseline = ReadBaseline(components, texts, path);
        const auto base = baseline.find(link->source);
        if (base == baseline.end()) {
            return false;
        }
        const auto original = base->second.components.find(key);
        if (original == base->second.components.end()) {
            if (info->removable) {
                info->remove(scene.GetRegistry(), entity);
            }
            return true;
        }
        const std::shared_ptr<void> instance = info->create();
        try {
            for (const auto& [fieldKey, value] : original->items()) {
                if (const FieldInfo* field = info->FindField(fieldKey)) {
                    ReadField(*field, value, field->access(instance.get()));
                }
            }
        } catch (const std::exception&) {
            return false;
        }
        info->emplace(scene.GetRegistry(), entity, instance.get());
        return true;
    }

    void UnlinkPrefab(Scene& scene, Entity root) {
        scene.Remove<PrefabInstanceComponent>(root);
        scene.Remove<MissingPrefabComponent>(root); // ses différences avec un prefab qui n'est plus le sien
        std::function<void(Entity)> unlink = [&](Entity entity) {
            if (!IsMember(scene, entity, root)) {
                return;
            }
            scene.Remove<PrefabLinkComponent>(entity);
            scene.ForEachChild(entity, unlink);
        };
        unlink(root);
    }

    std::expected<void, std::string> WriteFile(const std::filesystem::path& path, std::string_view text) {
        std::filesystem::path temporary = path;
        temporary += ".tmp";
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            if (!file.write(text.data(), static_cast<std::streamsize>(text.size()))) {
                return std::unexpected("écriture impossible : " + Platform::ToUtf8(temporary));
            }
        }
        std::error_code error;
        std::filesystem::rename(temporary, path, error);
        if (error) {
            return std::unexpected(std::format("remplacement de {} : {}", Platform::ToUtf8(path), error.message()));
        }
        return {};
    }

    std::expected<void, std::string> Save(const Scene& scene, const ComponentRegistry& components,
                                          const std::filesystem::path& path, const PrefabReader& prefabs) {
        return WriteFile(path, SaveToString(scene, components, prefabs));
    }

    std::expected<void, std::string> Load(Scene& scene, const ComponentRegistry& components,
                                          const std::filesystem::path& path, const PrefabReader& prefabs) {
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            return std::unexpected("scène introuvable : " + Platform::ToUtf8(path));
        }
        std::ostringstream text;
        text << file.rdbuf();
        if (auto loaded = LoadDocument(scene, components, text.str(), prefabs, Platform::ToUtf8(path.filename())); !loaded) {
            return std::unexpected(Platform::ToUtf8(path.filename()) + " : " + loaded.error());
        }
        return {};
    }
}
