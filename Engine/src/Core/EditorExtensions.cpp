#include "Flux/Core/EditorExtensions.hpp"

#include <algorithm>

namespace Flux {
    void EditorExtensions::AddPlaceItem(PlaceItem item) { m_placeItems.push_back(std::move(item)); }

    const PlaceItem* EditorExtensions::FindPlaceItem(std::string_view label) const {
        const auto found = std::ranges::find(m_placeItems, label, &PlaceItem::label);
        return found != m_placeItems.end() ? &*found : nullptr;
    }

    void EditorExtensions::AddMountRule(MountRule rule) { m_mountRules.push_back(std::move(rule)); }

    const MountRule* EditorExtensions::FindMountRule(const Scene& scene, Entity part) const {
        const auto found = std::ranges::find_if(m_mountRules, [&](const MountRule& rule) { return rule.isPart(scene, part); });
        return found != m_mountRules.end() ? &*found : nullptr;
    }

    void EditorExtensions::AddGraphKind(GraphKind kind) { m_graphKinds.push_back(std::move(kind)); }

    const GraphKind* EditorExtensions::FindGraphKind(std::string_view fileName) const {
        const auto found = std::ranges::find_if(m_graphKinds, [&](const GraphKind& kind) { return fileName.ends_with(kind.extension); });
        return found != m_graphKinds.end() ? &*found : nullptr;
    }

    void EditorExtensions::Clear() {
        m_placeItems.clear();
        m_mountRules.clear();
        m_graphKinds.clear();
    }
}
