#include "Flux/Graphics/DebugDraw.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace Flux {
    namespace {
        Math::WorldPosition Offset(Math::WorldPosition position, const Math::Vector3d& delta) {
            position += delta;
            return position;
        }
    }

    void DebugDraw::Line(const Math::WorldPosition& from, const Math::WorldPosition& to, Math::LinearColor color, float seconds) {
        if (m_lines.size() < MaxLines) {
            m_lines.push_back({from, to, color, std::max(seconds, 0.0f)});
        }
    }

    void DebugDraw::Arrow(const Math::WorldPosition& from, const Math::WorldPosition& to, Math::LinearColor color, float seconds) {
        Line(from, to, color, seconds);
        const Math::Vector3d along = Math::Delta(to, from); // du bout vers le départ
        const double length = Math::Length(along);
        if (length <= 0.0) {
            return;
        }
        const Math::Vector3d back = along / length;
        // Perpendiculaire quelconque : le haut du monde, sauf si le trait est vertical.
        const Math::Vector3d reference = std::abs(back.y) < 0.9 ? Math::Vector3d{0, 1, 0} : Math::Vector3d{1, 0, 0};
        const Math::Vector3d side = Math::Normalize(Math::Cross(back, reference));
        const Math::Vector3d up = Math::Cross(side, back);
        const double head = std::min(length * 0.25, 2.0 + length * 0.05);
        for (const Math::Vector3d& wing : {side, side * -1.0, up, up * -1.0}) {
            Line(to, Offset(to, (back + wing * 0.5) * head), color, seconds);
        }
    }

    void DebugDraw::Cross(const Math::WorldPosition& at, float size, Math::LinearColor color, float seconds) {
        const double half = 0.5 * size;
        for (const Math::Vector3d& axis : {Math::Vector3d{1, 0, 0}, Math::Vector3d{0, 1, 0}, Math::Vector3d{0, 0, 1}}) {
            Line(Offset(at, axis * -half), Offset(at, axis * half), color, seconds);
        }
    }

    void DebugDraw::Box(const Math::WorldPosition& center, const Math::Quaternionf& rotation, const Math::Vector3f& halfExtents,
                        Math::LinearColor color, float seconds) {
        std::array<Math::WorldPosition, 8> corners;
        for (int i = 0; i < 8; ++i) {
            const Math::Vector3f local{(i & 1) ? halfExtents.x : -halfExtents.x, (i & 2) ? halfExtents.y : -halfExtents.y,
                                       (i & 4) ? halfExtents.z : -halfExtents.z};
            corners[i] = Offset(center, Math::Vector3d(rotation.Rotate(local)));
        }
        // Arêtes : coins qui ne diffèrent que d'un bit (d'un axe).
        for (int i = 0; i < 8; ++i) {
            for (const int bit : {1, 2, 4}) {
                if (!(i & bit)) {
                    Line(corners[i], corners[i | bit], color, seconds);
                }
            }
        }
    }

    void DebugDraw::Sphere(const Math::WorldPosition& center, float radius, Math::LinearColor color, float seconds) {
        constexpr int Segments = 32;
        const auto point = [&](int plane, int index) {
            const double angle = 2.0 * std::numbers::pi * index / Segments;
            const double c = std::cos(angle) * radius;
            const double s = std::sin(angle) * radius;
            const Math::Vector3d offset = plane == 0 ? Math::Vector3d{c, s, 0} : plane == 1 ? Math::Vector3d{c, 0, s} : Math::Vector3d{0, c, s};
            return Offset(center, offset);
        };
        for (int plane = 0; plane < 3; ++plane) {
            for (int i = 0; i < Segments; ++i) {
                Line(point(plane, i), point(plane, i + 1), color, seconds);
            }
        }
    }

    void DebugDraw::Advance(double deltaSeconds) {
        const auto elapsed = static_cast<float>(deltaSeconds);
        std::erase_if(m_lines, [&](DebugLine& line) {
            line.seconds -= elapsed;
            return line.seconds <= 0.0f;
        });
    }
}
