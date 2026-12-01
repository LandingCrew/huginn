// 0.24.47: the hand's charge after an equip (core/HandCharge.h).

#include "core/HandCharge.h"

#include <doctest/doctest.h>

#include <optional>

using namespace Huginn::Core::Charge;

namespace
{
    constexpr std::uint32_t kApprenticeStaff = 0x8D00686B;
    constexpr std::uint32_t kNoviceStaff = 0x8D00685F;
}

TEST_CASE("hand charge: a full staff equipped into an empty hand is not read empty (2026-12-01 08:14:21)")
{
    HandSettle s;
    CHECK(HandChargeFraction(s, 0, 0.0, 0.0f, 0.0f, std::nullopt) == 1.0f);   // empty hand
    // The first poll after the equip: the actor value still 0, the stack has
    // no ExtraCharge (never used): full, not 0.
    CHECK(HandChargeFraction(s, kApprenticeStaff, 10.05, 1000.0f, 0.0f, std::nullopt) == 1.0f);
    CHECK(s.open);
    CHECK(HandChargeFraction(s, kApprenticeStaff, 10.15, 1000.0f, 0.0f, std::nullopt) == 1.0f);
    // The actor value arrives: believed from then on.
    CHECK(HandChargeFraction(s, kApprenticeStaff, 10.25, 1000.0f, 930.0f, std::nullopt) == doctest::Approx(0.93f));
    CHECK_FALSE(s.open);
    // Casts it down to nothing: 0 is believed now, the stack is not asked.
    CHECK(HandChargeFraction(s, kApprenticeStaff, 30.0, 1000.0f, 0.0f, 1000.0f) == 0.0f);
}

TEST_CASE("hand charge: a used staff reads its stack's charge until the actor value arrives")
{
    HandSettle s;
    CHECK(HandChargeFraction(s, kNoviceStaff, 5.0, 500.0f, 0.0f, 230.0f) == doctest::Approx(0.46f));
    CHECK(s.stackUsed == 230.0f);   // for the log line when the doubt ends
    CHECK(HandChargeFraction(s, kNoviceStaff, 5.1, 500.0f, 230.0f, 230.0f) == doctest::Approx(0.46f));
    CHECK_FALSE(s.open);
}

TEST_CASE("hand charge: an empty staff reads empty at once, from its stack")
{
    HandSettle s;
    CHECK(HandChargeFraction(s, kNoviceStaff, 5.0, 500.0f, 0.0f, 0.0f) == 0.0f);
    CHECK(HandChargeFraction(s, kNoviceStaff, 5.1, 500.0f, 0.0f, 0.0f) == 0.0f);
}

TEST_CASE("hand charge: the doubt ends after kSettleCapSec, and a swap opens it again")
{
    HandSettle s;
    CHECK(HandChargeFraction(s, kNoviceStaff, 5.0, 500.0f, 0.0f, std::nullopt) == 1.0f);
    CHECK(HandChargeFraction(s, kNoviceStaff, 5.0 + kSettleCapSec - 0.1, 500.0f, 0.0f, std::nullopt) == 1.0f);
    // Still 0 after the cap: believed.
    CHECK(HandChargeFraction(s, kNoviceStaff, 5.0 + kSettleCapSec, 500.0f, 0.0f, std::nullopt) == 0.0f);
    CHECK_FALSE(s.open);
    // Another weapon into the hand: doubted again.
    CHECK(HandChargeFraction(s, kApprenticeStaff, 20.0, 1000.0f, 0.0f, std::nullopt) == 1.0f);
    CHECK(s.open);
    // Out of the hand and back (the poll saw it gone): doubted again.
    CHECK(HandChargeFraction(s, kApprenticeStaff, 30.0, 1000.0f, 400.0f, std::nullopt) == doctest::Approx(0.4f));
    CHECK(HandChargeFraction(s, 0, 30.1, 0.0f, 0.0f, std::nullopt) == 1.0f);
    CHECK(HandChargeFraction(s, kApprenticeStaff, 30.2, 1000.0f, 0.0f, 400.0f) == doctest::Approx(0.4f));
    CHECK(s.open);
}

TEST_CASE("hand charge: no capacity reads full; values are clamped")
{
    HandSettle s;
    CHECK(HandChargeFraction(s, kNoviceStaff, 1.0, 0.0f, 0.0f, std::nullopt) == 1.0f);
    CHECK(s.form == 0);
    CHECK(HandChargeFraction(s, kNoviceStaff, 2.0, 500.0f, 750.0f, std::nullopt) == 1.0f);
    CHECK(HandChargeFraction(s, kNoviceStaff, 3.0, 500.0f, -5.0f, std::nullopt) == 0.0f);
}
