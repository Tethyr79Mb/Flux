#include "Flux/UI/Perspective.hpp"

#include <algorithm>
#include <cmath>

namespace Flux::UI {
    namespace {
        constexpr float MinDepth = 0.05f;
    }

    Perspective::Perspective(Math::Vector2f pivot, const Tilt& tilt, Math::Vector2f eye, float distance)
        : m_pivot(pivot), m_eye(eye) {
        const float cosYaw = std::cos(tilt.yaw);
        const float sinYaw = std::sin(tilt.yaw);
        const float cosPitch = std::cos(tilt.pitch);
        const float sinPitch = std::sin(tilt.pitch);
        const float away = 1.0f / std::max(distance, 1.0f);
        // Roulis, puis tangage, puis lacet d'une direction du panneau.
        const auto turn = [&](float x, float y, Math::Vector2f& direction, float& depth) {
            const float toward = y * sinPitch; // vers l'œil
            direction = {x * cosYaw + toward * sinYaw, y * cosPitch};
            depth = (x * sinYaw - toward * cosYaw) * away;
        };
        turn(std::cos(tilt.roll), std::sin(tilt.roll), m_right, m_depth.x);
        turn(-std::sin(tilt.roll), std::cos(tilt.roll), m_down, m_depth.y);
    }

    Perspective::Projected Perspective::Project(Math::Vector2f flat) const {
        const Math::Vector2f offset = flat - m_pivot;
        const float depth = std::max(1.0f + offset.x * m_depth.x + offset.y * m_depth.y, MinDepth);
        const Math::Vector2f turned = m_pivot + m_right * offset.x + m_down * offset.y;
        return {m_eye + (turned - m_eye) * (1.0f / depth), depth};
    }

    std::optional<Math::Vector2f> Perspective::Unproject(Math::Vector2f screen) const {
        // Project donne pivot - eye + right x + down y = (screen - eye) (1 + depth . (x, y)) : deux équations à deux inconnues.
        const Math::Vector2f ray = screen - m_eye;
        const Math::Vector2f a = m_right - ray * m_depth.x;
        const Math::Vector2f b = m_down - ray * m_depth.y;
        const Math::Vector2f c = screen - m_pivot;
        const float determinant = a.x * b.y - a.y * b.x;
        if (std::abs(determinant) < 1e-6f) {
            return std::nullopt;
        }
        const Math::Vector2f offset{(c.x * b.y - c.y * b.x) / determinant, (a.x * c.y - a.y * c.x) / determinant};
        if (1.0f + offset.x * m_depth.x + offset.y * m_depth.y <= MinDepth) {
            return std::nullopt; // derrière l'œil
        }
        return m_pivot + offset;
    }
}
