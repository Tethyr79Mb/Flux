#include "Flux/Scene/Scene.hpp"

#include "Flux/Scene/Components/Ship.hpp"

#include <string>

namespace Flux {
    Entity Scene::CreateEntity(std::string_view name, Entity parent, Uuid id) {
        // Un identifiant déjà pris (fichier copié-collé à la main, par exemple) est remplacé plutôt que partagé.
        while (!id || m_entitiesById.contains(id)) {
            id = Uuid::Generate();
        }
        const Entity entity = m_registry.create();
        m_entitiesById.emplace(id, entity);
        m_registry.emplace<IdComponent>(entity, id);
        m_registry.emplace<NameComponent>(entity, std::string(name));
        m_registry.emplace<TransformComponent>(entity);
        m_registry.emplace<HierarchyComponent>(entity);
        AppendChild(parent, entity);
        return entity;
    }

    void Scene::DestroyEntity(Entity entity) {
        if (!IsValid(entity)) {
            return;
        }
        ForEachChild(entity, [this](Entity child) { DestroyEntity(child); });
        Detach(entity);
        m_entitiesById.erase(GetId(entity));
        m_registry.destroy(entity);
    }

    void Scene::Clear() {
        // Registre neuf plutôt que clear() : les stockages de tous les types disparaissent aussi, y compris ceux
        // créés par un module de jeu, dont le code (destructeur, table virtuelle) part avec sa DLL.
        m_registry = entt::registry{};
        m_entitiesById.clear();
        m_firstRoot = NullEntity;
        m_lastRoot = NullEntity;
    }

    Entity Scene::FindById(Uuid id) const {
        const auto found = m_entitiesById.find(id);
        return found != m_entitiesById.end() ? found->second : NullEntity;
    }

    Entity Scene::FindByName(std::string_view name) const {
        for (const auto [entity, component] : m_registry.view<const NameComponent>().each()) {
            if (component.name == name) {
                return entity;
            }
        }
        return NullEntity;
    }

    bool Scene::SetParent(Entity entity, Entity parent, Entity before) {
        for (Entity ancestor = parent; ancestor != NullEntity; ancestor = GetParent(ancestor)) {
            if (ancestor == entity) {
                return false;
            }
        }
        Detach(entity);
        if (parent != NullEntity) {
            m_registry.remove<SectorComponent>(entity);
        }
        if (before != NullEntity && IsValid(before) && before != entity && GetParent(before) == parent) {
            InsertChild(parent, entity, before);
        } else {
            AppendChild(parent, entity);
        }
        return true;
    }

    bool Scene::SetParentKeepingWorld(Entity entity, Entity parent, Entity before) {
        const Math::WorldPosition position = GetWorldPosition(entity);
        const Math::Quaternionf rotation = GetWorldRotation(entity);
        if (!SetParent(entity, parent, before)) {
            return false;
        }
        auto& transform = m_registry.get<TransformComponent>(entity);
        if (parent == NullEntity) {
            // Racine : la position garde son secteur, le décalage peut dépasser un secteur (WorldPosition le permet).
            transform.position = position.offset;
            transform.rotation = rotation;
            if (position.sector != Math::Vector3i64{}) {
                m_registry.emplace_or_replace<SectorComponent>(entity, position.sector);
            } else {
                m_registry.remove<SectorComponent>(entity);
            }
            return true;
        }
        // Échelle du parent dans le monde, axe par axe : exacte tant que les échelles sont uniformes (le cas courant).
        Math::Vector3d scale{1.0, 1.0, 1.0};
        for (Entity ancestor = parent; ancestor != NullEntity; ancestor = GetParent(ancestor)) {
            const Math::Vector3f& own = m_registry.get<TransformComponent>(ancestor).scale;
            scale = {scale.x * own.x, scale.y * own.y, scale.z * own.z};
        }
        const Math::Quaternionf parentRotation = GetWorldRotation(parent);
        const Math::Vector3d local =
            parentRotation.Conjugate().Rotate(Math::Delta(GetWorldPosition(parent), position));
        transform.position = {scale.x != 0.0 ? local.x / scale.x : 0.0, scale.y != 0.0 ? local.y / scale.y : 0.0,
                              scale.z != 0.0 ? local.z / scale.z : 0.0};
        transform.rotation = Math::Normalize(parentRotation.Conjugate() * rotation);
        return true;
    }

    void Scene::Detach(Entity entity) {
        auto& hierarchy = m_registry.get<HierarchyComponent>(entity);
        if (hierarchy.previousSibling != NullEntity) {
            m_registry.get<HierarchyComponent>(hierarchy.previousSibling).nextSibling = hierarchy.nextSibling;
        } else if (hierarchy.parent != NullEntity) {
            m_registry.get<HierarchyComponent>(hierarchy.parent).firstChild = hierarchy.nextSibling;
        } else {
            m_firstRoot = hierarchy.nextSibling;
        }
        if (hierarchy.nextSibling != NullEntity) {
            m_registry.get<HierarchyComponent>(hierarchy.nextSibling).previousSibling = hierarchy.previousSibling;
        } else if (hierarchy.parent != NullEntity) {
            m_registry.get<HierarchyComponent>(hierarchy.parent).lastChild = hierarchy.previousSibling;
        } else {
            m_lastRoot = hierarchy.previousSibling;
        }
        hierarchy.parent = NullEntity;
        hierarchy.nextSibling = NullEntity;
        hierarchy.previousSibling = NullEntity;
    }

    void Scene::AppendChild(Entity parent, Entity child) {
        auto& childHierarchy = m_registry.get<HierarchyComponent>(child);
        childHierarchy.parent = parent;

        // Ajout en fin de liste : l'ordre de création est conservé (panneau Hiérarchie de l'éditeur).
        auto* parentHierarchy = parent != NullEntity ? &m_registry.get<HierarchyComponent>(parent) : nullptr;
        Entity& first = parentHierarchy ? parentHierarchy->firstChild : m_firstRoot;
        Entity& last = parentHierarchy ? parentHierarchy->lastChild : m_lastRoot;
        if (last == NullEntity) {
            first = child;
        } else {
            m_registry.get<HierarchyComponent>(last).nextSibling = child;
            childHierarchy.previousSibling = last;
        }
        last = child;
    }

    void Scene::InsertChild(Entity parent, Entity child, Entity before) {
        auto& childHierarchy = m_registry.get<HierarchyComponent>(child);
        auto& beforeHierarchy = m_registry.get<HierarchyComponent>(before);
        childHierarchy.parent = parent;
        childHierarchy.nextSibling = before;
        childHierarchy.previousSibling = beforeHierarchy.previousSibling;
        if (beforeHierarchy.previousSibling != NullEntity) {
            m_registry.get<HierarchyComponent>(beforeHierarchy.previousSibling).nextSibling = child;
        } else if (parent != NullEntity) {
            m_registry.get<HierarchyComponent>(parent).firstChild = child;
        } else {
            m_firstRoot = child;
        }
        beforeHierarchy.previousSibling = child;
    }

    Math::WorldPosition Scene::GetWorldPosition(Entity entity) const {
        // Remonte jusqu'à la racine en accumulant la position dans le repère de chaque parent.
        Math::Vector3d position = m_registry.get<TransformComponent>(entity).position;
        Entity current = entity;
        for (Entity parent = GetParent(current); parent != NullEntity; current = parent, parent = GetParent(current)) {
            const auto& transform = m_registry.get<TransformComponent>(parent);
            const Math::Vector3d scaled{position.x * transform.scale.x, position.y * transform.scale.y, position.z * transform.scale.z};
            position = transform.position + transform.rotation.Rotate(scaled);
        }
        Math::WorldPosition world;
        if (const auto* sector = m_registry.try_get<SectorComponent>(current)) {
            world.sector = sector->sector;
        }
        world += position;
        return world;
    }

    Entity Scene::GetShip(Entity entity) const {
        for (Entity parent = GetParent(entity); parent != NullEntity; parent = GetParent(parent)) {
            if (m_registry.all_of<ShipComponent>(parent)) {
                return parent;
            }
        }
        return NullEntity;
    }

    Math::Quaternionf Scene::GetWorldRotation(Entity entity) const {
        Math::Quaternionf rotation = m_registry.get<TransformComponent>(entity).rotation;
        for (Entity parent = GetParent(entity); parent != NullEntity; parent = GetParent(parent)) {
            rotation = m_registry.get<TransformComponent>(parent).rotation * rotation;
        }
        return Math::Normalize(rotation);
    }

    void Scene::ComputeRelativeTransforms(const Math::WorldPosition& origin, std::vector<RelativeTransform>& out) const {
        out.clear();
        ForEachRoot([&](Entity root) {
            const auto& transform = m_registry.get<TransformComponent>(root);
            Math::WorldPosition rootPosition;
            if (const auto* sector = m_registry.try_get<SectorComponent>(root)) {
                rootPosition.sector = sector->sector;
            }
            rootPosition.offset = transform.position; // non normalisé : Delta s'en accommode
            const RelativeTransform relative{root, Math::Delta(origin, rootPosition), transform.rotation, transform.scale};
            out.push_back(relative);
            ForEachChild(root, [&](Entity child) { ComputeSubtree(child, relative, out); });
        });
    }

    void Scene::ComputeSubtree(Entity entity, const RelativeTransform& parent, std::vector<RelativeTransform>& out) const {
        const auto& local = m_registry.get<TransformComponent>(entity);
        const Math::Vector3d scaled{local.position.x * parent.scale.x, local.position.y * parent.scale.y, local.position.z * parent.scale.z};
        // Échelle composée composante par composante : exact tant que les échelles non uniformes ne sont pas tournées.
        const RelativeTransform relative{
            entity,
            parent.position + parent.rotation.Rotate(scaled),
            Math::Normalize(parent.rotation * local.rotation),
            {parent.scale.x * local.scale.x, parent.scale.y * local.scale.y, parent.scale.z * local.scale.z},
        };
        out.push_back(relative);
        ForEachChild(entity, [&](Entity child) { ComputeSubtree(child, relative, out); });
    }
}
