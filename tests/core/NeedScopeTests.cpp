// 0.24.43: a scoped need's weights reach only its own effects
// (core/NeedScope.h), and the unlock filters' lock is held a few seconds
// after the crosshair leaves it (core/LockReach.h LockHold).

#include "core/ChoiceLive.h"
#include "core/ChoiceScore.h"
#include "core/LockReach.h"
#include "core/NeedScope.h"

#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <vector>

using namespace Huginn::Core;
namespace C = Huginn::Core::Choice;

namespace
{
    constexpr std::size_t kLock = static_cast<std::size_t>(Needs::NeedId::lock_in_crosshair);
    constexpr std::size_t kCombat = static_cast<std::size_t>(Needs::NeedId::in_combat);
    constexpr std::size_t kUnlock = static_cast<std::size_t>(Effect::Col::utility_unlock);
    constexpr std::size_t kPicking = static_cast<std::size_t>(Effect::Col::fortify_skill_lockpicking);
    constexpr std::size_t kInstant = static_cast<std::size_t>(Effect::Col::timing_instant);
    constexpr std::size_t kAlteration = static_cast<std::size_t>(Effect::Col::school_alteration);
}

TEST_CASE("need scope: lock_in_crosshair reaches only the unlock effects (0.24.43)")
{
    // 0.24.44: the list comes from needs.csv's scope column (NeedIds.h `scoped`).
    REQUIRE(NeedScope::kScoped.size() == 2);   // + weapon_charge_deficit, 0.24.46
    CHECK(NeedScope::kScoped[0] == Needs::NeedId::lock_in_crosshair);
    CHECK(NeedScope::Scoped(kLock));
    CHECK(NeedScope::Reaches(kLock, kUnlock));
    CHECK(NeedScope::Reaches(kLock, kPicking));
    CHECK_FALSE(NeedScope::Reaches(kLock, kInstant));
    CHECK_FALSE(NeedScope::Reaches(kLock, kAlteration));
    // Every other need reaches every column.
    CHECK_FALSE(NeedScope::Scoped(kCombat));
    CHECK(NeedScope::Reaches(kCombat, kInstant));
    CHECK(NeedScope::Reaches(kCombat, kUnlock));
}

TEST_CASE("need scope: the score, the explanation and the update leave the rest of the row out (0.24.43)")
{
    // The 2026-11-30 22:12:22 weights: lock x timing_instant +0.50 and lock x
    // school_alteration +0.55 beside lock x utility_unlock.
    C::Model m;
    m.theta.assign(C::K * C::J, C::Weight{ 0.0, 0.09 });
    m.Th(kLock, kUnlock).mu = 3.0;
    m.Th(kLock, kInstant).mu = 0.5;
    m.Th(kLock, kAlteration).mu = 0.55;
    m.Th(kCombat, kInstant).mu = 0.2;

    std::array<double, C::K> n{};
    n[kLock] = 1.0;
    const C::Tick t = C::MakeTick(m, n, {});
    CHECK(t.v[kUnlock] == doctest::Approx(3.0));
    CHECK(t.v[kInstant] == 0.0);
    CHECK(t.v[kAlteration] == 0.0);
    CHECK(t.W[kInstant] == 0.0);   // not in the variance either
    CHECK(t.W[kUnlock] > 0.0);

    // A sword-like row (instant only): nothing from the lock, no lock explanation.
    C::Attr sword;
    sword.a = { { static_cast<std::uint16_t>(kInstant), 1.0 } };
    CHECK(C::NeedTerms(t, sword).mu == 0.0);
    C::RowScore rs;
    C::Explain(m, t, sword, rs);
    CHECK(rs.Learned());
    CHECK_FALSE(C::Top3(m, t, sword)[0].Valid());

    // An Alteration unlock spell: only lock x utility_unlock.
    C::Attr unlock;
    unlock.a = { { static_cast<std::uint16_t>(kUnlock), 1.0 }, { static_cast<std::uint16_t>(kAlteration), 1.0 },
        { static_cast<std::uint16_t>(kInstant), 1.0 } };
    CHECK(C::NeedTerms(t, unlock).mu == doctest::Approx(3.0));
    C::Explain(m, t, unlock, rs);
    CHECK(rs.exNeed == static_cast<std::int16_t>(kLock));
    CHECK(rs.exCol == static_cast<std::int16_t>(kUnlock));

    // An unscoped need still reaches its columns.
    std::array<double, C::K> nc{};
    nc[kCombat] = 1.0;
    const C::Tick tc = C::MakeTick(m, nc, {});
    CHECK(tc.v[kInstant] == doctest::Approx(0.2));
}

TEST_CASE("lock hold: the unlock filters keep the last lock 5 s after the crosshair leaves it (0.24.43)")
{
    using namespace Huginn::Core::Lock;
    LockHold h;
    CHECK(h.Update(kNoLock, 0.0) == kNoLock);
    CHECK(h.Update(kApprentice, 1.0) == kApprentice);
    // A glance away: still the Apprentice lock.
    CHECK(h.Update(kNoLock, 2.0) == kApprentice);
    CHECK(h.Update(kNoLock, 1.0 + kLockHoldSec) == kApprentice);
    // Gone after the hold.
    CHECK(h.Update(kNoLock, 1.1 + kLockHoldSec) == kNoLock);
    CHECK(h.Update(kNoLock, 2.0 + kLockHoldSec) == kNoLock);

    // Another lock takes over at once.
    CHECK(h.Update(kNovice, 20.0) == kNovice);
    CHECK(h.Update(kExpert, 21.0) == kExpert);
    CHECK(h.Update(kNoLock, 22.0) == kExpert);

    // A lock that needs a key is shown as it is and forgets the held one.
    CHECK(h.Update(kRequiresKey, 23.0) == kRequiresKey);
    CHECK(h.Update(kNoLock, 23.5) == kNoLock);
}

TEST_CASE("need scope: weapon_charge_deficit raises only a filled soul gem (0.24.46)")
{
    // 2026-12-01 08:14:44: the Apprentice staff in hand at 23% raised the full
    // Staff of Open Novice Lock in the pack to rank 2 with the label "Low
    // Charge" (weapon_charge_deficit x weapon_enchanted +1.28, bootstrap
    // weight 1.51 from the obvious pair's prior). The drained weapon is
    // enchanted too; the answer is a soul gem.
    constexpr std::size_t kCharge = static_cast<std::size_t>(Needs::NeedId::weapon_charge_deficit);
    constexpr std::size_t kGem = static_cast<std::size_t>(Effect::Col::soulgem_charge);
    constexpr std::size_t kEnchanted = static_cast<std::size_t>(Effect::Col::weapon_enchanted);
    constexpr std::size_t kCurrent = static_cast<std::size_t>(Effect::Col::weapon_charge);
    CHECK(NeedScope::kScoped[1] == Needs::NeedId::weapon_charge_deficit);
    CHECK(NeedScope::Scoped(kCharge));
    CHECK(NeedScope::Reaches(kCharge, kGem));
    CHECK_FALSE(NeedScope::Reaches(kCharge, kEnchanted));
    CHECK_FALSE(NeedScope::Reaches(kCharge, kCurrent));

    C::Model m;
    m.theta.assign(C::K * C::J, C::Weight{ 0.0, 0.09 });
    m.Th(kCharge, kEnchanted).mu = 1.51;
    m.Th(kCharge, kGem).mu = 1.40;
    std::array<double, C::K> n{};
    n[kCharge] = 0.85;
    const C::Tick t = C::MakeTick(m, n, {});
    CHECK(t.v[kGem] == doctest::Approx(1.40 * 0.85));
    CHECK(t.v[kEnchanted] == 0.0);
}
