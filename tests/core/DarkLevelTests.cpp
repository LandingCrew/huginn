// Host tests for src/core/DarkLevel.h: [Candidates] fDarkLightLevel sets the
// darkness need's centre as well as the not_dark gate (0.24.58).

#include "core/DarkLevel.h"
#include "core/NeedIds.h"

#include <doctest/doctest.h>

#include <limits>

using namespace Huginn::Core::Needs;

namespace
{
    const Curve& Csv()
    {
        return kNeeds[static_cast<std::size_t>(NeedId::darkness)].curve;
    }
}

TEST_CASE("dark level: the default keeps the csv curve bit for bit")
{
    CHECK(Csv() == Curve{ CurveKind::Logistic, 0.65f, 15.0f });
    CHECK(DarknessCurve(Csv(), Csv(), kDarkLevelDefault) == Csv());
    CHECK(DarknessCurve(Csv(), Csv(), std::numeric_limits<float>::quiet_NaN()) == Csv());
}

TEST_CASE("dark level: another level moves the centre to 1 - level, the slope kept")
{
    const auto c = DarknessCurve(Csv(), Csv(), 0.88f);
    CHECK(c.kind == CurveKind::Logistic);
    CHECK(c.p1 == doctest::Approx(0.12f));
    CHECK(c.p2 == Csv().p2);
    // The need (1 - light) crosses 0.5 at the light where the gate turns dark.
    CHECK(Evaluate(c, 1.0f - 0.88f) == doctest::Approx(0.5f));
    CHECK(Evaluate(c, 1.0f - 0.5f) > 0.99f);    // light 0.5 is now well dark
    CHECK(Evaluate(Csv(), 1.0f - 0.5f) < 0.11f);  // and was not before
}

TEST_CASE("dark level: out of range is clamped to 0.05 - 0.95")
{
    CHECK(DarknessCurve(Csv(), Csv(), 2.0f).p1 == doctest::Approx(1.0f - kDarkLevelMax));
    CHECK(DarknessCurve(Csv(), Csv(), -1.0f).p1 == doctest::Approx(1.0f - kDarkLevelMin));
}

TEST_CASE("dark level: a [Needs] darkness line that changes the curve wins whole")
{
    const Curve own{ CurveKind::Logistic, 0.4f, 8.0f };
    CHECK(DarknessCurve(own, Csv(), 0.88f) == own);
    CHECK(DarknessCurve(own, Csv(), kDarkLevelDefault) == own);
}
