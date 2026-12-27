// Tests de la sauvegarde : aller-retour exact, ordre des enfants, fichiers inutilisables refusés sans rien casser,
// composants illisibles gardés tels quels sans bloquer le reste.
#include "Check.hpp"

#include "Flux/Core/SceneVersion.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Scene/ComponentRegistry.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Physics.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Components/Sky.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/Scene/SceneSerializer.hpp"

#include <cmath>
#include <format>
#include <string>
#include <vector>

using namespace Flux;

namespace {
    // Composant « de jeu » avec un champ de chaque type, décrit comme le ferait un module de jeu.
    enum class Mood : std::uint8_t { Calm, Angry = 7 };

    struct TestComponent
    {
        bool flag = false;
        std::int32_t count = 0;
        float ratio = 0.0f;
        double distance = 0.0;
        Math::Vector3f direction;
        Math::Vector3d target;
        Math::Quaternionf orientation;
        Math::LinearColor tint;
        std::string label;
        Mood mood = Mood::Calm;
    };

    void RegisterTestComponent(ComponentRegistry& components) {
        // Groupes (onglets de l'inspecteur) : sans effet sur le fichier ; « simple » repris pour l'humeur.
        components.Register<TestComponent>("test", "Test")
            .Group("simple", "Simples")
            .Field("flag", "Drapeau", &TestComponent::flag)
            .Field("count", "Nombre", &TestComponent::count)
            .Field("ratio", "Rapport", &TestComponent::ratio)
            .Field("distance", "Distance", &TestComponent::distance)
            .Field("direction", "Direction", &TestComponent::direction)
            .Field("target", "Cible", &TestComponent::target)
            .Field("orientation", "Orientation", &TestComponent::orientation)
            .Group("other", "Autres")
            .Field("tint", "Teinte", &TestComponent::tint)
            .Field("label", "Libellé", &TestComponent::label)
            .Group("simple", "Simples")
            .Enum("mood", "Humeur", &TestComponent::mood, {{"calm", "Calme", Mood::Calm}, {"angry", "Fâché", Mood::Angry}});
    }

    bool SameTest(const TestComponent* a, const TestComponent* b) {
        if (!a || !b) {
            return a == b;
        }
        return a->flag == b->flag && a->count == b->count && a->ratio == b->ratio && a->distance == b->distance
            && a->direction == b->direction && a->target == b->target && a->orientation == b->orientation
            && a->tint == b->tint && a->label == b->label && a->mood == b->mood;
    }

    // Même contenu, entité par entité (retrouvées par Uuid).
    bool SameScene(const Scene& a, const Scene& b) {
        if (a.GetEntityCount() != b.GetEntityCount()) {
            return false;
        }
        bool same = true;
        for (const auto [entity, id] : a.GetRegistry().view<const IdComponent>().each()) {
            const Entity other = b.FindById(id.id);
            if (other == NullEntity) {
                return false;
            }
            const auto& ta = a.Get<TransformComponent>(entity);
            const auto& tb = b.Get<TransformComponent>(other);
            const Entity parentA = a.GetParent(entity);
            const Entity parentB = b.GetParent(other);
            const auto* sa = a.TryGet<SectorComponent>(entity);
            const auto* sb = b.TryGet<SectorComponent>(other);
            const auto* ma = a.TryGet<MeshRendererComponent>(entity);
            const auto* mb = b.TryGet<MeshRendererComponent>(other);
            const auto* la = a.TryGet<LightComponent>(entity);
            const auto* lb = b.TryGet<LightComponent>(other);
            const auto* ra = a.TryGet<RimLightComponent>(entity);
            const auto* rb = b.TryGet<RimLightComponent>(other);
            const auto* da = a.TryGet<DecalComponent>(entity);
            const auto* db = b.TryGet<DecalComponent>(other);
            same = same
                && a.Get<NameComponent>(entity).name == b.Get<NameComponent>(other).name
                && ta.position == tb.position && ta.rotation == tb.rotation && ta.scale == tb.scale // égalité exacte
                && (parentA == NullEntity ? parentB == NullEntity : parentB != NullEntity && a.GetId(parentA) == b.GetId(parentB))
                && (sa ? sa->sector : Math::Vector3i64{}) == (sb ? sb->sector : Math::Vector3i64{})
                && (ma == nullptr) == (mb == nullptr)
                && (!ma || (ma->mesh == mb->mesh && ma->color == mb->color && ma->luminance == mb->luminance))
                && (la == nullptr) == (lb == nullptr)
                && (!la || (la->type == lb->type && la->color == lb->color && la->lumens == lb->lumens
                            && la->range == lb->range && la->angle == lb->angle && la->softness == lb->softness))
                && (ra == nullptr) == (rb == nullptr)
                && (!ra || (ra->color == rb->color && ra->intensity == rb->intensity && ra->sharpness == rb->sharpness))
                && (da == nullptr) == (db == nullptr)
                && (!da || (da->image == db->image && da->normalImage == db->normalImage && da->size == db->size
                            && da->tint == db->tint && da->opacity == db->opacity && da->normalStrength == db->normalStrength
                            && da->materialOpacity == db->materialOpacity && da->metallic == db->metallic
                            && da->roughness == db->roughness && da->visible == db->visible))
                && SameTest(a.TryGet<TestComponent>(entity), b.TryGet<TestComponent>(other));
        }
        return same;
    }
}

bool RunSceneSerializerTests() {
    ComponentRegistry components;
    RegisterEngineComponents(components);
    RegisterTestComponent(components);
    {
        const ComponentInfo& info = *components.Find("test");
        CHECK(info.groups.size() == 2 && info.groups[1].key == "other");
        CHECK(info.FindField("flag")->group == 0 && info.FindField("tint")->group == 1 && info.FindField("mood")->group == 0);
        CHECK(components.Find("transform")->groups.empty() && components.Find("transform")->fields[0].group == -1);
        // Tous les champs de la planète ont un onglet.
        CHECK(std::ranges::none_of(components.Find("planet")->fields, [](const FieldInfo& field) { return field.group < 0; }));
    }

    // Unité tirée du libellé quand elle est connue (« Taille (m) ») ; le reste ne bouge pas.
    {
        std::string label = "Vitesse max (m/s)";
        std::string unit;
        SplitUnit(label, unit);
        CHECK(label == "Vitesse max" && unit == "m/s");
        label = "Seuil (0 à 1)";
        unit.clear();
        SplitUnit(label, unit);
        CHECK(label == "Seuil (0 à 1)" && unit.empty());
        const FieldInfo* gravity = components.Find("ship")->FindField("gravity");
        CHECK(gravity && gravity->label == "Gravité à bord" && gravity->options.unit == "m/s²");
    }

    // Copier / coller les valeurs d'un composant (menu de l'inspecteur) : tout ou un onglet, refus d'un autre type.
    {
        const ComponentInfo& info = *components.Find("test");
        TestComponent source;
        source.count = 4;
        source.label = "copié";
        source.tint = Math::LinearColor{0.5f, 0.25f, 1.0f, 1.0f};
        TestComponent target;
        target.ratio = 2.0f;
        CHECK(SceneSerializer::LoadComponent(info, &target, SceneSerializer::SaveComponent(info, &source)));
        CHECK(SameTest(&source, &target));
        // Onglet « Autres » seulement : le nombre ne bouge pas.
        TestComponent partial;
        partial.count = 9;
        const std::string other = SceneSerializer::SaveComponent(info, &source, [](const FieldInfo& field) { return field.group == 1; });
        CHECK(SceneSerializer::LoadComponent(info, &partial, other));
        CHECK(partial.count == 9 && partial.label == "copié" && partial.tint == source.tint);
        // Autre composant, texte abîmé, champ illisible : refusés, rien de changé.
        CHECK(!SceneSerializer::LoadComponent(*components.Find("transform"), &partial, other));
        CHECK(!SceneSerializer::LoadComponent(info, &partial, "{"));
        CHECK(!SceneSerializer::LoadComponent(info, &partial, R"({"test":{"count":3,"label":5}})"));
        CHECK(partial.count == 9 && partial.label == "copié");
    }

    Scene scene;
    const Entity root = scene.CreateEntity("Système « accentué »");
    scene.Add<SectorComponent>(root, Math::Vector3i64{-9'460'730, 42, 1LL << 40});
    scene.Get<TransformComponent>(root) = {{0.1, 1.0 / 3.0, -123456789.123456789},
                                           Math::Quaternionf::FromYawPitchRoll(0.3f, -0.2f, 0.1f), {1.0f, 2.5f, 0.1f}};
    const Entity first = scene.CreateEntity("Premier", root);
    const Entity second = scene.CreateEntity("Second", root);
    scene.CreateEntity("Petit-enfant", first);
    scene.Add<MeshRendererComponent>(second, MeshType::Cube, Math::LinearColor{0.1f, 0.2f, 0.3f, 0.5f}, 2.5f);
    scene.CreateEntity("Autre racine");
    scene.Add<LightComponent>(scene.CreateEntity("Lampe", second), LightType::Spot, Math::LinearColor{1.0f, 0.8f, 0.6f},
                              12.5f, 4.0f, 30.0f, 0.5f);
    scene.Add<RimLightComponent>(second, Math::LinearColor{0.2f, 0.6f, 1.0f}, 1.5f, 6.0f);
    // Décalcomanie (numéro peint en relief) posée sur le vaisseau.
    scene.Add<DecalComponent>(scene.CreateEntity("Numéro", second), "Decalcomanies/numero.png", "Decalcomanies/numero-relief.png",
                              Math::Vector3f{0.8f, 0.4f, 0.1f}, Math::LinearColor{0.9f, 0.1f, 0.1f}, 0.75f, 1.5f, 0.5f, 0.25f,
                              0.4f, false);
    scene.Add<TestComponent>(first, true, -42, 0.1f, 1.0 / 7.0, Math::Vector3f{0.0f, -1.0f, 0.5f},
                             Math::Vector3d{1e12, -2.5, 3.0}, Math::Quaternionf::FromYawPitchRoll(1.0f, 0.5f, 0.0f),
                             Math::LinearColor{0.25f, 0.5f, 0.75f, 1.0f}, "texte « accentué »", Mood::Angry);

    // Aller-retour : tout est identique, au bit près pour les doubles.
    const std::string saved = SceneSerializer::SaveToString(scene, components);
    Scene loaded;
    CHECK(SceneSerializer::LoadFromString(loaded, components, saved).has_value());
    CHECK(SameScene(scene, loaded));
    CHECK(SceneSerializer::SaveToString(loaded, components) == saved); // fichier stable : pas de diff git sans modification

    // L'ordre des enfants est conservé.
    Entity children[2]{};
    int count = 0;
    loaded.ForEachChild(loaded.FindById(scene.GetId(root)), [&](Entity child) { children[count++] = child; });
    CHECK(count == 2 && loaded.GetId(children[0]) == scene.GetId(first) && loaded.GetId(children[1]) == scene.GetId(second));

    // Fichiers inutilisables : erreur explicite, et la scène déjà chargée reste intacte.
    const char* invalid[] = {
        "pas du json",
        R"({"format": "autre", "version": 1, "entities": []})",
        R"({"format": "flux.scene", "version": 99, "entities": []})",
        R"({"format": "flux.scene", "version": 1, "entities": [{"id": "0000000000000001"}, {"id": "0000000000000001"}]})",
        R"({"format": "flux.scene", "version": 1, "entities": [
            {"id": "0000000000000001", "parent": "0000000000000002"},
            {"id": "0000000000000002", "parent": "0000000000000001"}]})",
    };
    for (const char* text : invalid) {
        const auto result = SceneSerializer::LoadFromString(loaded, components, text);
        CHECK(!result.has_value() && !result.error().empty());
        CHECK(SameScene(scene, loaded));
    }

    // Composant illisible (types incorrects, valeur d'énumération inconnue, pas un objet) : le reste est chargé, lui
    // pas ; gardé tel quel et réécrit à l'enregistrement, avec un avertissement qui dit pourquoi.
    const char* unreadable[] = {
        R"({"flag": 1})", R"({"count": 1.5})", R"({"count": 3000000000})", R"({"label": 3})",
        R"({"direction": [1, "2", 3]})", R"({"mood": "joyeux"})", "5",
    };
    for (const char* component : unreadable) {
        std::vector<LogEntry> logged;
        const std::uint64_t before = Log::Read(0, logged);
        const std::string text = std::format(R"({{"format": "flux.scene", "version": 1, "entities": [
            {{"id": "0000000000000001", "name": "Boîte", "transform": {{"position": [1, 2, 3]}}, "test": {}}}]}})", component);
        CHECK(SceneSerializer::LoadFromString(loaded, components, text).has_value());
        const Entity box = loaded.FindById(Uuid{1});
        CHECK(box != NullEntity && loaded.TryGet<TestComponent>(box) == nullptr);
        CHECK(loaded.Get<TransformComponent>(box).position == (Math::Vector3d{1.0, 2.0, 3.0}));
        const std::string resaved = SceneSerializer::SaveToString(loaded, components);
        CHECK(resaved.find(R"("test": )") != std::string::npos);
        logged.clear();
        Log::Read(before, logged);
        CHECK(!logged.empty() && logged.back().level == LogLevel::Warning && logged.back().text.find("« test »") != std::string::npos);
        // Relu tel quel : toujours gardé, le fichier ne change plus.
        CHECK(SceneSerializer::LoadFromString(loaded, components, resaved).has_value());
        CHECK(SceneSerializer::SaveToString(loaded, components) == resaved);
    }
    // Ajouté de nouveau dans l'éditeur : la version à jour remplace l'illisible.
    CHECK(SceneSerializer::LoadFromString(loaded, components, R"({"format": "flux.scene", "version": 1, "entities": [
        {"id": "0000000000000001", "test": {"label": 3}}]})").has_value());
    loaded.Add<TestComponent>(loaded.FindById(Uuid{1})).count = 4;
    CHECK(SceneSerializer::SaveToString(loaded, components).find(R"("label": 3)") == std::string::npos);

    // Champ inconnu (scène enregistrée sur une autre branche) : le composant est chargé quand même, avec un
    // avertissement qui nomme le champ ; le champ est gardé et réécrit à l'enregistrement, tant que le composant reste.
    {
        std::vector<LogEntry> logged;
        const std::uint64_t before = Log::Read(0, logged);
        CHECK(SceneSerializer::LoadFromString(loaded, components, R"({"format": "flux.scene", "version": 1, "entities": [
            {"id": "0000000000000001", "test": {"count": 7, "colour": [1, 2]}}]})").has_value());
        const Entity box = loaded.FindById(Uuid{1});
        const auto* test = loaded.TryGet<TestComponent>(box);
        CHECK(test != nullptr && test->count == 7);
        logged.clear();
        Log::Read(before, logged);
        CHECK(!logged.empty() && logged.back().level == LogLevel::Warning
              && logged.back().text.find("« colour »") != std::string::npos);
        const std::string resaved = SceneSerializer::SaveToString(loaded, components);
        CHECK(resaved.find(R"("colour": [1, 2])") != std::string::npos && resaved.find(R"("count": 7)") != std::string::npos);
        CHECK(SceneSerializer::LoadFromString(loaded, components, resaved).has_value());
        CHECK(SceneSerializer::SaveToString(loaded, components) == resaved);
        // Composant retiré dans l'éditeur : ses champs inconnus partent avec lui.
        loaded.Remove<TestComponent>(loaded.FindById(Uuid{1}));
        CHECK(SceneSerializer::SaveToString(loaded, components).find("colour") == std::string::npos);
    }
    // Modèle 3D d'un type inconnu, position à deux nombres : ces composants seuls manquent.
    CHECK(SceneSerializer::LoadFromString(loaded, components, R"({"format": "flux.scene", "version": 1, "entities": [
        {"id": "0000000000000001", "meshRenderer": {"mesh": "théière"}, "transform": {"position": [1, 2]}}]})").has_value());
    CHECK(loaded.TryGet<MeshRendererComponent>(loaded.FindById(Uuid{1})) == nullptr);
    // Parent absent : l'entité va à la racine.
    CHECK(SceneSerializer::LoadFromString(loaded, components, R"({"format": "flux.scene", "version": 1, "entities": [
        {"id": "0000000000000001", "parent": "0000000000000002"}]})").has_value());
    CHECK(loaded.GetEntityCount() == 1 && loaded.GetParent(loaded.FindById(Uuid{1})) == NullEntity);

    // Écriture minimale à la main : les champs absents prennent leur valeur par défaut.
    CHECK(SceneSerializer::LoadFromString(loaded, components, R"({"format": "flux.scene", "version": 1, "entities": [
        {"id": "00000000000000ab", "name": "Cube", "meshRenderer": {}}]})").has_value());
    const Entity cube = loaded.FindById(Uuid{0xab});
    CHECK(cube != NullEntity && loaded.GetEntityCount() == 1);
    CHECK(loaded.Get<TransformComponent>(cube).scale == (Math::Vector3f{1.0f, 1.0f, 1.0f}));
    CHECK(loaded.TryGet<MeshRendererComponent>(cube) != nullptr);

    // L'avertissement d'une valeur d'énumération inconnue cite les valeurs possibles.
    {
        std::vector<LogEntry> logged;
        const std::uint64_t before = Log::Read(0, logged);
        CHECK(SceneSerializer::LoadFromString(loaded, components, R"({"format": "flux.scene", "version": 1,
            "entities": [{"id": "0000000000000001", "test": {"mood": "joyeux"}}]})"));
        logged.clear();
        Log::Read(before, logged);
        CHECK(!logged.empty() && logged.back().text.find("« angry »") != std::string::npos);
    }

    // Version du moteur notée à l'enregistrement. Fichier d'une version plus récente : lu avec un avertissement (ce qu'il
    // a de nouveau est gardé tel quel). Format plus récent : refusé (« non compatible »), la scène en cours intacte.
    CHECK(saved.find(std::format("\"engine\": {}", SceneFormatVersion)) != std::string::npos);
    CHECK(SceneSerializer::LoadFromString(loaded, components, saved).has_value());
    CHECK(SceneSerializer::LoadFromString(loaded, components, std::format(R"({{"format": "flux.scene",
        "version": 2, "engine": {}, "entities": [{{"id": "0000000000000001", "test": {{"count": 2, "colour": 1}},
        "transform": {{"position": [1, 2, 3], "wobble": 1}}}}]}})", SceneFormatVersion + 1)).has_value());
    const auto* newer = loaded.TryGet<TestComponent>(loaded.FindById(Uuid{1}));
    CHECK(loaded.GetEntityCount() == 1 && newer != nullptr && newer->count == 2);
    CHECK(SceneSerializer::SaveToString(loaded, components).find(R"("colour": 1)") != std::string::npos);
    // La transformation, présente sur toute entité, n'est jamais mise de côté : seul son champ inconnu est ignoré.
    CHECK(loaded.Get<TransformComponent>(loaded.FindById(Uuid{1})).position == (Math::Vector3d{1.0, 2.0, 3.0}));
    CHECK(SceneSerializer::LoadFromString(loaded, components, saved).has_value());
    const auto newerFormat = SceneSerializer::LoadFromString(loaded, components, R"({"format": "flux.scene", "version": 99,
        "entities": []})");
    CHECK(!newerFormat && newerFormat.error().find("non compatible") != std::string::npos && SameScene(scene, loaded));
    CHECK(SceneSerializer::LoadFromString(loaded, components, std::format(R"({{"format": "flux.scene", "version": 2,
        "engine": {}, "entities": []}})", SceneFormatVersion - 1)).has_value());
    CHECK(SceneSerializer::LoadFromString(loaded, components, saved).has_value()); // retour à la scène de départ

    // Valeurs hors limites (fichier abîmé ou modifié à la main) : ramenées dans les limites du champ.
    {
        ComponentRegistry engine;
        RegisterEngineComponents(engine);
        CHECK(SceneSerializer::LoadFromString(loaded, engine, R"({"format": "flux.scene", "version": 1, "entities": [
            {"id": "00000000000000ef", "collider": {"size": [0.0, 0.5, -2.0], "radius": 0.0, "restitution": 3.0}}]})").has_value());
        const ColliderComponent& collider = loaded.Get<ColliderComponent>(loaded.FindById(Uuid{0xef}));
        CHECK(collider.size.x > 0.0f && collider.size.y == 0.5f && collider.size.z > 0.0f);
        CHECK(collider.radius > 0.0f && collider.restitution == 1.0f);

        // Personnage et Collision s'excluent (dans les deux sens), pas Personnage et Modèle 3D.
        const ComponentInfo* character = engine.Find("character");
        CHECK(character && character->Excludes(*engine.Find("collider")) && engine.Find("collider")->Excludes(*character));
        CHECK(!character->Excludes(*engine.Find("model")));
    }

    // Composant de type inconnu (module de jeu absent) : chargé sans erreur, conservé et réécrit tel quel.
    const char* withUnknown = R"({"format": "flux.scene", "version": 1, "entities": [
        {"id": "00000000000000cd", "name": "Vaisseau", "shield": {"power": 12, "modes": ["a", "b"]}, "test": {"count": 3}}]})";
    ComponentRegistry engineOnly;
    RegisterEngineComponents(engineOnly);
    CHECK(SceneSerializer::LoadFromString(loaded, engineOnly, withUnknown).has_value());
    const Entity ship = loaded.FindById(Uuid{0xcd});
    CHECK(loaded.TryGet<TestComponent>(ship) == nullptr);
    CHECK(loaded.TryGet<UnknownComponentsComponent>(ship) != nullptr);
    const std::string resaved = SceneSerializer::SaveToString(loaded, engineOnly);
    CHECK(resaved.find(R"("shield": {)") != std::string::npos && resaved.find(R"("modes": [)") != std::string::npos);
    // Relu avec le type enregistré : le composant retrouve sa forme normale.
    CHECK(SceneSerializer::LoadFromString(loaded, components, resaved).has_value());
    CHECK(loaded.TryGet<TestComponent>(loaded.FindById(Uuid{0xcd}))->count == 3);

    // Champ retiré (ancienne version) : ignoré, le composant garde sa valeur par défaut.
    CHECK(SceneSerializer::LoadFromString(loaded, engineOnly, R"({"format": "flux.scene", "version": 1, "entities": [
        {"id": "00000000000000ce", "planet": {"relief": 5500, "sandHeight": 10, "snowHeight": 520}}]})").has_value());
    CHECK(loaded.TryGet<PlanetComponent>(loaded.FindById(Uuid{0xce}))->snowLevel == PlanetComponent{}.snowLevel);

    // Champ converti : l'ancien sable (% du relief au-dessus du niveau zéro) devient une hauteur au-dessus de la mer,
    // calculée avec le relief et la mer lus après lui. Sans lui, la valeur par défaut.
    CHECK(SceneSerializer::LoadFromString(loaded, engineOnly, R"({"format": "flux.scene", "version": 2, "entities": [
        {"id": "00000000000000cf", "planet": {"sandLevel": -24.5, "relief": 5500, "seaLevel": -25}},
        {"id": "00000000000000d0", "planet": {"sandLevel": -30, "seaLevel": -25}},
        {"id": "00000000000000d1", "planet": {"relief": 5500}}]})").has_value());
    CHECK(std::abs(loaded.TryGet<PlanetComponent>(loaded.FindById(Uuid{0xcf}))->beachHeight - 27.5f) < 0.01f);
    CHECK(loaded.TryGet<PlanetComponent>(loaded.FindById(Uuid{0xd0}))->beachHeight == 0.0f); // sous la mer : aucune plage
    CHECK(loaded.TryGet<PlanetComponent>(loaded.FindById(Uuid{0xd1}))->beachHeight == PlanetComponent{}.beachHeight);
    // Réécrite : le nouveau champ seulement.
    const std::string converted = SceneSerializer::SaveToString(loaded, engineOnly);
    CHECK(converted.find("sandLevel") == std::string::npos && converted.find("beachHeight") != std::string::npos);

    // Ancien animateur à sept animations nommées (avant les graphes) : le graphe du personnage du jeu ; une animation
    // seule (une porte) reste sans graphe.
    CHECK(SceneSerializer::LoadFromString(loaded, engineOnly, R"({"format": "flux.scene", "version": 2, "entities": [
        {"id": "00000000000000e0", "animator": {"animation": "Marche", "idleAnimation": "Repos", "runAnimation": "Course", "speed": 1.5}},
        {"id": "00000000000000e1", "animator": {"animation": "Ouverture"}}]})").has_value());
    const AnimatorComponent* oldAnimator = loaded.TryGet<AnimatorComponent>(loaded.FindById(Uuid{0xe0}));
    CHECK(oldAnimator && oldAnimator->graph == DefaultCharacterGraph && oldAnimator->speed == 1.5f);
    CHECK(loaded.TryGet<AnimatorComponent>(loaded.FindById(Uuid{0xe1}))->graph.empty());

    // Unités physiques : le soleil d'avant (1 : 80 000 lux) en lux, le fond en cd/m², les émissifs (1 : 1000 cd/m²),
    // la lumière des réacteurs en lumens ; les lampes et l'ambiance des intérieurs reprennent une valeur réelle.
    CHECK(SceneSerializer::LoadFromString(loaded, engineOnly, R"({"format": "flux.scene", "version": 2, "entities": [
        {"id": "00000000000000d2", "sky": {"sunIntensity": 1.5, "brightness": 2, "exposureMin": -3}},
        {"id": "00000000000000d3", "sun": {"intensity": 1.45}},
        {"id": "00000000000000d4", "meshRenderer": {"emission": 2.5}, "light": {"intensity": 900}},
        {"id": "00000000000000d5", "thruster": {"light": 8}, "interior": {"intensity": 2}}]})").has_value());
    const SkyComponent* oldSky = loaded.TryGet<SkyComponent>(loaded.FindById(Uuid{0xd2}));
    CHECK(oldSky && oldSky->sunIlluminance == 120000.0f && oldSky->luminance == 2.0f * SkyComponent{}.luminance);
    CHECK(oldSky && oldSky->minEv100 == SkyComponent{}.minEv100);
    CHECK(loaded.TryGet<SunComponent>(loaded.FindById(Uuid{0xd3}))->illuminance == 116000.0f);
    CHECK(loaded.TryGet<MeshRendererComponent>(loaded.FindById(Uuid{0xd4}))->luminance == 2500.0f);
    CHECK(loaded.TryGet<LightComponent>(loaded.FindById(Uuid{0xd4}))->lumens == 900.0f * 2500.0f);
    CHECK(std::abs(loaded.TryGet<ThrusterComponent>(loaded.FindById(Uuid{0xd5}))->lightLumens - 8.04e6f) < 0.01e6f);
    CHECK(loaded.TryGet<InteriorComponent>(loaded.FindById(Uuid{0xd5}))->luminance == InteriorComponent{}.luminance);

    // Vaisseau d'avant : une seule vitesse de rotation (répartie par axe), et l'accélération réglée pour la souris
    // façon caméra, remplacée (chaque axe prend sa vitesse en 0,8 s).
    CHECK(SceneSerializer::LoadFromString(loaded, engineOnly, R"({"format": "flux.scene", "version": 2, "entities": [
        {"id": "00000000000000d6", "ship": {"turnRate": 90, "turnAcceleration": 360}}]})").has_value());
    const ShipComponent* oldShip = loaded.TryGet<ShipComponent>(loaded.FindById(Uuid{0xd6}));
    CHECK(oldShip && std::abs(oldShip->turnRate.x - 70.2f) < 0.01f && std::abs(oldShip->turnRate.y - 54.9f) < 0.01f
          && std::abs(oldShip->turnRate.z - 129.6f) < 0.01f && oldShip->turnAcceleration == oldShip->turnRate * 1.25f);

    // Déchargement d'un module : ses types disparaissent du registre, ceux du moteur restent.
    const std::size_t engineCount = engineOnly.GetCount();
    RegisterTestComponent(engineOnly);
    CHECK(engineOnly.GetCount() == engineCount + 1 && engineOnly.Find("test") != nullptr);
    RegisterTestComponent(engineOnly); // réenregistrement : remplace, n'ajoute pas
    CHECK(engineOnly.GetCount() == engineCount + 1);
    engineOnly.Truncate(engineCount);
    CHECK(engineOnly.Find("test") == nullptr && engineOnly.Find("transform") != nullptr);
    // Instantanés d'entité (annuler / refaire).
    {
        Scene edited;
        const Entity a = edited.CreateEntity("A");
        const Entity b = edited.CreateEntity("B");
        const Entity c = edited.CreateEntity("C");
        const Entity child = edited.CreateEntity("Enfant", b);
        const Entity grandChild = edited.CreateEntity("Petit-enfant", child);
        edited.Add<MeshRendererComponent>(child);
        edited.Get<TransformComponent>(grandChild).position = {1.0, 2.0, 3.0};
        const Uuid bId = edited.GetId(b);
        const Uuid childId = edited.GetId(child);

        // Modification annulée : nom, composants retirés ou ajoutés depuis reviennent à l'état de l'instantané.
        const std::string before = SceneSerializer::SaveEntity(edited, components, child, false);
        edited.Get<NameComponent>(child).name = "Renommé";
        edited.Remove<MeshRendererComponent>(child);
        edited.Add<TestComponent>(child).count = 4;
        edited.Get<TransformComponent>(child).position = {9.0, 9.0, 9.0};
        CHECK(SceneSerializer::RestoreEntity(edited, components, before));
        CHECK(edited.Get<NameComponent>(child).name == "Enfant");
        CHECK(edited.TryGet<MeshRendererComponent>(child) && !edited.TryGet<TestComponent>(child));
        CHECK(edited.Get<TransformComponent>(child).position == Math::Vector3d{});
        CHECK(edited.GetParent(child) == b);

        // Suppression annulée : B revient entre A et C, avec ses descendants et leurs identifiants.
        const std::string subtree = SceneSerializer::SaveEntity(edited, components, b, true);
        edited.DestroyEntity(b);
        CHECK(edited.GetEntityCount() == 2);
        CHECK(SceneSerializer::RestoreEntity(edited, components, subtree));
        CHECK(edited.GetEntityCount() == 5);
        const Entity restoredB = edited.FindById(bId);
        CHECK(restoredB != NullEntity && edited.GetNextSibling(a) == restoredB && edited.GetNextSibling(restoredB) == c);
        const Entity restoredChild = edited.FindById(childId);
        CHECK(restoredChild != NullEntity && edited.GetParent(restoredChild) == restoredB);
        CHECK(edited.TryGet<MeshRendererComponent>(restoredChild));
        const Entity restoredGrandChild = edited.FindByName("Petit-enfant");
        CHECK(edited.GetParent(restoredGrandChild) == restoredChild);
        CHECK(edited.Get<TransformComponent>(restoredGrandChild).position == Math::Vector3d(1.0, 2.0, 3.0));

        // Ordre changé (glisser-déposer dans la hiérarchie) puis annulé : A revient devant B, puis refait.
        const Uuid aId = edited.GetId(a);
        const std::string inPlace = SceneSerializer::SaveEntity(edited, components, a, false);
        edited.SetParent(a, NullEntity); // à la fin des racines : dessiné en dernier
        CHECK(edited.GetNextSibling(c) == a);
        const std::string moved = SceneSerializer::SaveEntity(edited, components, a, false);
        CHECK(SceneSerializer::RestoreEntity(edited, components, inPlace));
        CHECK(edited.GetNextSibling(edited.FindById(aId)) == restoredB && edited.GetNextSibling(c) == NullEntity);
        CHECK(SceneSerializer::RestoreEntity(edited, components, moved));
        CHECK(edited.GetNextSibling(c) == a && edited.GetNextSibling(a) == NullEntity);
        CHECK(SceneSerializer::RestoreEntity(edited, components, inPlace));

        // Parent disparu : refusé sans rien toucher.
        const std::string orphan = SceneSerializer::SaveEntity(edited, components, restoredGrandChild, false);
        edited.DestroyEntity(restoredChild);
        CHECK(!SceneSerializer::RestoreEntity(edited, components, orphan));
        CHECK(edited.GetEntityCount() == 3);
        CHECK(!SceneSerializer::RestoreEntity(edited, components, "{}"));
    }
    return true;
}
