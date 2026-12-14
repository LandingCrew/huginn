// Engine B, pinned (0.24.57): the old engine (D2) retired without moving the
// live score by a bit.
//
// Until 0.24.57 every row engine B ranked carried format v1's D2 feature as
// 0 / 1 -- ln learn mult 0, util missing 1 (the D2 switch off, the
// default since 0.24.17) -- so mu held w(util missing) x 1 on every row and
// w(ln learn mult) x 0. 0.24.57 deleted that machinery and reads the util
// missing weight as the constant every row's mu carries (Model::rowConst).
// The numbers below were taken from the code BEFORE that change (1d3b19ae,
// rows built as engine B built them) and must hold after it, to the last
// bit: the score (mu, var, s-hat, logit) of single rows, the ranking pass
// with the summon upgrade gate, what the allocation adds, the online update
// (P, log p, every weight it moves, the b moves) under outcomes "picks", and
// under outcomes "three" the outside option u0 and the update against it.
//
// The model is the bootstrap shipped until 0.24.64 (R6's fit), frozen as
// tests/core/fixtures/bootstrap/Huginn_Bootstrap_0.24.64.json when 0.24.65
// shipped the 2026-12-11 fit: the pins are the code's, not the file's.
//
// HUGINN_PIN_CAPTURE=1 prints every pinned value as a C hex float.

#include "core/Bootstrap.h"
#include "core/ChoiceLive.h"
#include "core/ChoiceScore.h"
#include "core/ChoiceUpdate.h"

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace Huginn::Core;
namespace C = Huginn::Core::Choice;

namespace
{
    std::string ReadFile(const std::string& rel)
    {
        std::ifstream in(std::string(HUGINN_REPO_ROOT) + "/" + rel, std::ios::binary);
        REQUIRE_MESSAGE(in.good(), "cannot open " << rel);
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    bool Capture()
    {
#ifdef _MSC_VER
        char* buf = nullptr;
        std::size_t len = 0;
        const bool on = _dupenv_s(&buf, &len, "HUGINN_PIN_CAPTURE") == 0 && buf != nullptr && buf[0] == '1';
        std::free(buf);
        return on;
#else
        const char* v = std::getenv("HUGINN_PIN_CAPTURE");
        return v && v[0] == '1';
#endif
    }

    std::uint64_t Bits(double d)
    {
        std::uint64_t u = 0;
        std::memcpy(&u, &d, sizeof u);
        return u;
    }

    /// FNV-1a over the bit patterns of a run of doubles.
    struct Hash
    {
        std::uint64_t h = 1469598103934665603ull;
        void Add(double d)
        {
            const std::uint64_t u = Bits(d);
            for (int i = 0; i < 8; ++i) {
                h ^= (u >> (8 * i)) & 0xFF;
                h *= 1099511628211ull;
            }
        }
        /// A column added after the pin was taken: its weights are not in the
        /// hash (the pin covers every weight that existed, in order), and
        /// PutUpdate checks the update leaves them at the bootstrap's value.
        static bool AddedSincePin(std::size_t j)
        {
            return j == static_cast<std::size_t>(Effect::Col::skill_matches_hand);   // 0.24.65
        }

        void AddModel(const C::Model& m)
        {
            for (std::size_t i = 0; i < m.theta.size(); ++i) {
                if (AddedSincePin(i % C::J)) continue;
                Add(m.theta[i].mu);
                Add(m.theta[i].var);
            }
            for (std::size_t i = 0; i < m.strength.size(); ++i) {
                if (AddedSincePin(i % C::J)) continue;
                Add(m.strength[i].mu);
                Add(m.strength[i].var);
            }
            for (const auto& r : m.recent) {
                for (std::size_t j = 0; j < r.theta.size(); ++j) {
                    if (AddedSincePin(j)) continue;
                    Add(r.theta[j].mu);
                    Add(r.theta[j].var);
                }
            }
            Add(m.covered.mu);
            Add(m.covered.var);
        }
    };

    /// What an engine B row carried besides its attributes (the eligible
    /// flag, and before 0.24.57 the D2 feature at 0 / 1).
    void EngineB(C::Features& f, bool eligible)
    {
        if (eligible) f[static_cast<std::size_t>(C::Feature::eligible)] = 1.0;
    }

    /// The bootstrap shipped until 0.24.64 (the pins were taken under it).
    constexpr const char* kFile0_24_64 = "tests/core/fixtures/bootstrap/Huginn_Bootstrap_0.24.64.json";

    C::Model Shipped()
    {
        const auto r = Bootstrap::Read(ReadFile(kFile0_24_64));
        REQUIRE(r.Ok());
        return Bootstrap::MapToBuild(*r.doc).model;
    }

    std::uint16_t Col(Effect::Col c) { return static_cast<std::uint16_t>(c); }
    std::size_t Need(Needs::NeedId k) { return static_cast<std::size_t>(k); }

    /// Four rows: a health potion, a fire spell, a summon, a heal for others.
    std::vector<C::Attr> Rows(const C::Model& m)
    {
        using E = Effect::Col;
        std::vector<C::Attr> out;
        const std::vector<std::vector<C::SparseCol>> caps{
            { { Col(E::restore), 0.6 }, { Col(E::restore_health), 0.8 } },
            { { Col(E::damage), 0.7 }, { Col(E::damage_health_fire), 0.9 } },
            { { Col(E::summon), 1.0 }, { Col(E::summon_creature), 1.0 } },
            { { Col(E::restore_health_other), 0.9 }, { Col(E::restore), 0.4 } },
        };
        const std::vector<std::vector<C::SparseCol>> cross{
            { { Col(E::overshoot_health), -0.2 } }, {}, {}, { { Col(E::stack_count), 0.3 } },
        };
        for (std::size_t i = 0; i < caps.size(); ++i) out.push_back(C::MakeAttr(m.grading, caps[i], cross[i]));
        return out;
    }

    std::array<double, C::K> NeedVector()
    {
        std::array<double, C::K> n{};
        n[Need(Needs::NeedId::health_deficit)] = 0.6;
        n[Need(Needs::NeedId::magicka_deficit)] = 0.3;
        n[Need(Needs::NeedId::in_combat)] = 1.0;
        n[Need(Needs::NeedId::ally_injured)] = 0.7;
        return n;
    }

    std::vector<double> Recent(const C::Model& m)
    {
        std::vector<double> r(m.recent.size(), 0.0);
        if (!r.empty()) r[0] = 0.45;
        if (r.size() > 3) r[3] = 0.12;
        return r;
    }

    std::vector<C::RowExtra> Extras()
    {
        std::vector<C::RowExtra> x(4);
        const std::array<double, 4> covered{ 0.0, 0.25, 0.5, 0.0 };
        const std::array<double, 4> bMu{ 0.31, -0.12, 0.05, 0.0 };
        const std::array<double, 4> bVar{ 0.08, 0.15, 0.2, 0.25 };
        for (std::size_t i = 0; i < 4; ++i) {
            x[i].covered = covered[i];
            x[i].bMu = bMu[i];
            x[i].bVar = bVar[i];
            EngineB(x[i].feat, true);
        }
        return x;
    }

    struct Pinned
    {
        std::vector<std::uint64_t> got;
        void Put(double d) { got.push_back(Bits(d)); }
    };

    void Report(const char* what, const Pinned& p)
    {
        if (!Capture()) return;
        std::printf("%s:", what);
        for (const auto u : p.got) std::printf(" 0x%016llXull,", static_cast<unsigned long long>(u));
        std::printf("\n");
    }

    void Expect(const Pinned& p, const std::vector<std::uint64_t>& want)
    {
        REQUIRE(p.got.size() == want.size());
        for (std::size_t i = 0; i < want.size(); ++i) {
            INFO("value " << i);
            CHECK(p.got[i] == want[i]);
        }
    }

    std::vector<C::Member> Members(const C::Model& m, bool withSlots)
    {
        const auto attrs = Rows(m);
        const auto x = Extras();
        std::vector<C::Member> set;
        for (std::size_t i = 0; i < attrs.size(); ++i) {
            C::Member mb;
            mb.attr = attrs[i];
            mb.covered = x[i].covered;
            mb.form = 0x1000u + static_cast<std::uint32_t>(i);
            mb.offPage = i == 3;
            mb.feat = x[i].feat;
            if (withSlots && i < 3) mb.feat[static_cast<std::size_t>(C::Feature::slot0) + i] = 1.0;
            mb.bMu = x[i].bMu;
            mb.bVar = x[i].bVar;
            set.push_back(mb);
        }
        // a held row, never a candidate (not eligible), off the page
        C::Member held;
        held.attr = attrs[0];
        held.form = 0x2000u;
        held.offPage = true;
        EngineB(held.feat, false);
        set.push_back(held);
        return set;
    }

    void PutUpdate(Pinned& p, C::Model m, const C::Tick& t, const std::vector<C::Member>& set, std::size_t chosen)
    {
        const C::Model before = m;
        const auto res = C::Update(m, t, set, chosen);
        // The columns the hash leaves out: no pinned row carries them, so the
        // update must not move them.
        for (std::size_t i = 0; i < m.theta.size(); ++i) {
            if (!Hash::AddedSincePin(i % C::J)) continue;
            CHECK(m.theta[i].mu == before.theta[i].mu);
            CHECK(m.theta[i].var == before.theta[i].var);
        }
        for (const double v : res.P) p.Put(v);
        p.Put(res.logpChosen);
        p.Put(static_cast<double>(res.weightsMoved));
        for (const auto& b : res.b) {
            p.Put(static_cast<double>(b.form));
            p.Put(b.dPrec);
            p.Put(b.grad);
        }
        Hash h;
        h.AddModel(m);
        p.got.push_back(h.h);
    }
}

TEST_CASE("engine B pinned: a row's score under the 0.24.64 bootstrap")
{
    const auto m = Shipped();
    const auto t = C::MakeTick(m, NeedVector(), Recent(m));
    const auto attrs = Rows(m);
    auto x = Extras();
    Pinned p;
    for (std::size_t i = 0; i < attrs.size(); ++i) {
        x[i].offPage = i == 2;
        const auto s = C::Score(m, t, attrs[i], x[i]);
        p.Put(s.mu);
        p.Put(s.var);
        p.Put(s.shat);
        p.Put(s.logit);
        p.Put(static_cast<double>(s.exNeed));
        p.Put(static_cast<double>(s.exCol));
    }
    Report("score", p);
    Expect(p, {
        0x4006F53C14A7C237ull, 0x3FCBBA330427DEACull, 0x4006F53C14A7C237ull, 0x4006F53C14A7C237ull,
        0x0000000000000000ull, 0x403A000000000000ull, 0x3FC2653BFFAEA320ull, 0x3FD879890F53F214ull,
        0x3FD9329DFFD75190ull, 0x3FC2653BFFAEA320ull, 0x403F000000000000ull, 0x4008000000000000ull,
        0x3FE6F43A73436E94ull, 0x3FE9635B612DDE90ull, 0x3FF37A1D39A1B74Aull, 0xBFFF9E80B77577A6ull,
        0x403F000000000000ull, 0x402E000000000000ull, 0x4006937C974310C0ull, 0x3FE976DE32C8BF24ull,
        0x4006937C974310C0ull, 0x4006937C974310C0ull, 0x404E800000000000ull, 0x403D000000000000ull,
    });
}

TEST_CASE("engine B pinned: the ranking pass, the upgrade gate and the allocation")
{
    const auto m = Shipped();
    const auto t = C::MakeTick(m, NeedVector(), Recent(m));
    auto attrs = Rows(m);
    auto x = Extras();
    // the summon at the limit against a source that is not a row (the gate's extra entry)
    std::vector<C::GateRow> gates(4);
    gates[2] = C::GateRow{ true, 0.1 };
    attrs.push_back(attrs[2]);
    C::RowExtra src;
    src.bMu = 0.02;
    src.bVar = 0.25;
    EngineB(src.feat, false);
    x.push_back(src);
    gates.push_back(C::GateRow{});
    std::vector<C::LiveScore> out;
    C::ScoreForRanking(m, t, attrs, x, gates, 4, 0.6, 4, out);
    Pinned p;
    for (const auto& ls : out) {
        p.Put(ls.s.mu);
        p.Put(ls.s.var);
        p.Put(ls.s.shat);
        p.Put(ls.needMu);
        for (const auto& term : ls.top) p.Put(term.value);
        const auto l = C::AfterAllocation(m, ls.s.mu, false, 2);
        p.Put(l.mu);
        p.Put(l.logit);
        const auto off = C::AfterAllocation(m, ls.s.mu, true, -1);
        p.Put(off.logit);
    }
    for (const auto& e : x) p.Put(e.covered);
    Report("rank", p);
    Expect(p, {
        0x4006F53C14A7C237ull, 0x3FCBBA330427DEACull, 0x4006F53C14A7C237ull, 0x40039E4217F70210ull,
        0x400019080EC23AA3ull, 0x3FC2589770CA6D77ull, 0x3FB8EB0318B9346Aull, 0x4006F53C14A7C237ull,
        0x4006F53C14A7C237ull, 0x3FC68ED1C1C2ABF0ull, 0x3FC2653BFFAEA320ull, 0x3FD879890F53F214ull,
        0x3FD9329DFFD75190ull, 0x3FD9FFECD2A33BDFull, 0x3FE21CD8E93AC19Dull, 0x3F6C86660B21C725ull,
        0x3F4D9A8ABC4E52DEull, 0x3FC2653BFFAEA320ull, 0x3FC2653BFFAEA320ull, 0xC00465FB3890AD46ull,
        0x3FED9192A11B4BCEull, 0x3FE42409EEBBC6DCull, 0x3FF37A1D39A1B74Aull, 0x3FF0F51F02CF9325ull,
        0x3FF10B2E9CCB7D41ull, 0x3FAB9812B0DCAC3Eull, 0x3F865810E3272C3Full, 0x3FED9192A11B4BCEull,
        0x3FED9192A11B4BCEull, 0xBFFC4FD4A0898909ull, 0x4006937C974310C0ull, 0x3FE976DE32C8BF24ull,
        0x4006937C974310C0ull, 0x4005B763E2406514ull, 0x400520DA935EECF5ull, 0x3FB8761F410DE74Aull,
        0x3FADBB3F05CF4CDAull, 0x4006937C974310C0ull, 0x4006937C974310C0ull, 0x3FC072D9EB779480ull,
        0x0000000000000000ull, 0x3FD0000000000000ull, 0x3FD2C54FA450458Bull, 0x0000000000000000ull,
        0x0000000000000000ull,
    });
}

TEST_CASE("engine B pinned: the update under outcomes picks")
{
    const auto m = Shipped();
    REQUIRE_FALSE(m.three);
    const auto t = C::MakeTick(m, NeedVector(), Recent(m));
    const auto set = Members(m, true);
    Pinned p;
    p.Put(t.u0);
    PutUpdate(p, m, t, set, 1);
    PutUpdate(p, m, t, set, 3);   // the heal for others: owned by ally_injured
    Report("update", p);
    Expect(p, {
        0xFFF0000000000000ull, 0x3FE8B20B8D1F5CE5ull, 0x3FA9DF5B7DF048C8ull, 0x3FB6F50B1EE95801ull,
        0x3FA97B61CB3B287Bull, 0x3FA39A73A70C1072ull, 0xC007E19361D77293ull, 0x404B800000000000ull,
        0x40B0000000000000ull, 0x3FC68C6E63A8A4C1ull, 0xBFE8B20B8D1F5CE5ull, 0x40B0010000000000ull,
        0x3FA890AA1E60C3FAull, 0x3FEE620A4820FB74ull, 0x40B0020000000000ull, 0x3FB4E602A74F9693ull,
        0xBFB6F50B1EE95801ull, 0x40B0030000000000ull, 0x3FA836B782D30E48ull, 0xBFA97B61CB3B287Bull,
        0x40C0000000000000ull, 0x3FA2DA4E79F98E37ull, 0xBFA39A73A70C1072ull, 0x6EB60BA3136B9224ull,
        0x3FE8B20B8D1F5CE5ull, 0x3FA9DF5B7DF048C8ull, 0x3FB6F50B1EE95801ull, 0x3FA97B61CB3B287Bull,
        0x3FA39A73A70C1072ull, 0xC00800B9831AE37Dull, 0x404B800000000000ull, 0x40B0000000000000ull,
        0x3FC68C6E63A8A4C1ull, 0xBFE8B20B8D1F5CE5ull, 0x40B0010000000000ull, 0x3FA890AA1E60C3FAull,
        0xBFA9DF5B7DF048C8ull, 0x40B0020000000000ull, 0x3FB4E602A74F9693ull, 0xBFB6F50B1EE95801ull,
        0x40B0030000000000ull, 0x3FA836B782D30E48ull, 0x3FEE6849E34C4D78ull, 0x40C0000000000000ull,
        0x3FA2DA4E79F98E37ull, 0xBFA39A73A70C1072ull, 0x03340AD4FB69D26Bull,
    });
}

TEST_CASE("engine B pinned: the outside option under outcomes three")
{
    auto m = Shipped();
    m.three = true;
    m.u0Bias = -0.3;
    m.u0Need[Need(Needs::NeedId::health_deficit)] = 0.4;
    m.u0Need[Need(Needs::NeedId::in_combat)] = -0.2;
    for (std::size_t f = 0; f < m.recent.size(); ++f) m.recent[f].u0 = 0.05 * static_cast<double>(f + 1);
    const auto t = C::MakeTick(m, NeedVector(), Recent(m));
    const auto set = Members(m, false);
    Pinned p;
    p.Put(t.u0);
    for (const double v : C::Probabilities(m, t, set)) p.Put(v);
    PutUpdate(p, m, t, set, 0);
    Report("three", p);
    Expect(p, {
        0xBFCB53F7CED91688ull, 0x3FE7DA2BBA7E5E2Eull, 0x3FA8FD31C3914747ull, 0x3FB62C5D41B205E3ull,
        0x3FA89CA1FED11E34ull, 0x3FA2EF171F3F41FAull, 0x3FE7DA2BBA7E5E2Eull, 0x3FA8FD31C3914747ull,
        0x3FB62C5D41B205E3ull, 0x3FA89CA1FED11E34ull, 0x3FA2EF171F3F41FAull, 0xBFD2CE929F28BF3Dull,
        0x404B800000000000ull, 0x40B0000000000000ull, 0x3FC84AF5A97FEE59ull, 0x3FD04BA88B0343A4ull,
        0x40B0010000000000ull, 0x3FA7C4F7E3888BCCull, 0xBFA8FD31C3914747ull, 0x40B0020000000000ull,
        0x3FB440B58A36DEE2ull, 0xBFB62C5D41B205E3ull, 0x40B0030000000000ull, 0x3FA76DC2E402FAB1ull,
        0xBFA89CA1FED11E34ull, 0x40C0000000000000ull, 0x3FA23BD7D8F597F7ull, 0xBFA2EF171F3F41FAull,
        0x1A44425BC2A7FA78ull,
    });
}
