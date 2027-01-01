#include "Flux/Core/Notice.hpp"

#include "Flux/Core/Engine.hpp"
#include "Flux/UI/DrawList.hpp"

#include <algorithm>

namespace Flux {
    namespace {
        constexpr double ShownSeconds = 2.5;
    }

    void Notice::Show(std::string text) {
        m_text = std::move(text);
        m_seconds = ShownSeconds;
    }

    void Notice::Draw(UI::DrawList& list, Math::Vector2f screen, double deltaSeconds, bool loading) {
        if (!loading) {
            m_seconds -= deltaSeconds; // l'écran de chargement le cache : il attend la fin pour décompter
        }
        // En haut au centre, au-dessus de tout ; s'efface dans la dernière demi-seconde.
        const float scale = HudView{{}, screen}.GetTextScale();
        const float noticeSize = 22.0f * scale;
        const float alpha = static_cast<float>(std::clamp(m_seconds / 0.5, 0.0, 1.0));
        const Math::Vector2f extent = list.MeasureText(m_text, noticeSize);
        const Math::Vector2f position{(screen.x - extent.x) * 0.5f, screen.y * 0.08f};
        list.AddText(position + Math::Vector2f{1.5f, 1.5f} * scale, m_text, noticeSize, {0.0f, 0.0f, 0.0f, 0.6f * alpha});
        list.AddText(position, m_text, noticeSize, {1.0f, 1.0f, 1.0f, alpha});
    }
}
