// Tests des traits de débogage (DebugDraw) : formes, durée de vie, plafond.
#include "Check.hpp"

#include "Flux/Graphics/DebugDraw.hpp"

using namespace Flux;

bool RunDebugDrawTests() {
    DebugDraw draw;
    const Math::WorldPosition origin;
    Math::WorldPosition far;
    far.offset = {0.0, 0.0, -100.0};
    const Math::LinearColor red{1.0f, 0.0f, 0.0f};

    draw.Line(origin, far, red);
    CHECK(draw.GetLines().size() == 1);
    draw.Advance(1.0 / 60.0); // une image : dessiné une fois, puis retiré
    CHECK(draw.GetLines().empty());

    draw.Line(origin, far, red, 0.5f);
    draw.Advance(0.25);
    CHECK(draw.GetLines().size() == 1);
    draw.Advance(0.25);
    CHECK(draw.GetLines().empty());

    draw.Arrow(origin, far, red);
    CHECK(draw.GetLines().size() == 5); // le trait et 4 branches de la pointe
    CHECK(draw.GetLines()[1].from == far);
    draw.Clear();
    draw.Box(origin, {}, {1.0f, 2.0f, 3.0f}, red);
    CHECK(draw.GetLines().size() == 12);
    draw.Clear();
    draw.Sphere(origin, 10.0f, red);
    CHECK(draw.GetLines().size() == 96);
    draw.Clear();
    draw.Cross(origin, 2.0f, red);
    CHECK(draw.GetLines().size() == 3);
    CHECK(draw.GetLines()[0].from.offset.x == -1.0);

    // Plafond : les traits en trop sont ignorés, pas d'allocation sans fin si le jeu oublie seconds.
    draw.Clear();
    for (std::size_t i = 0; i < DebugDraw::MaxLines + 10; ++i) {
        draw.Line(origin, far, red, 10.0f);
    }
    CHECK(draw.GetLines().size() == DebugDraw::MaxLines);
    return true;
}
