#include "EffectMapper.h"

#include "core/LockReach.h"
#include "core/MiniRegex.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <span>

namespace Huginn::Core::Effect
{
    namespace
    {
        constexpr float kDurationCap = 3600.0f;          // one hour: the D() and Level horizon
        constexpr std::uint32_t kDurationSentinel = 86400;  // a day or more: "permanent"
        constexpr float kFullRestore = 9999.0f;

        bool StartsWith(std::string_view s, std::string_view p) noexcept { return s.substr(0, p.size()) == p; }
        bool HasKeyword(const std::vector<std::string>& kws, std::string_view k) noexcept
        {
            return std::find(kws.begin(), kws.end(), k) != kws.end();
        }
        bool HasKeywordPrefix(const std::vector<std::string>& kws, std::string_view p) noexcept
        {
            return std::any_of(kws.begin(), kws.end(), [&](const std::string& k) { return StartsWith(k, p); });
        }

        enum class Rule : std::uint8_t { Amount, Level, P, PD, PG, PGD, PArea, Hunger, Thirst };

        Rule RuleOf(Col c)
        {
            if (LevelOf(c) == Level::Family) return Rule::P;
            const std::string_view n = Name(c);
            switch (c) {
                case Col::defense_ethereal: return Rule::PD;
                case Col::control_paralysis: return Rule::PD;
                case Col::control_stagger: return Rule::PG;
                case Col::control_slow: return Rule::PGD;
                case Col::control_disarm:
                case Col::control_grab: return Rule::P;
                case Col::control_silence:
                case Col::control_sleep:
                case Col::control_blind: return Rule::PD;
                case Col::summon_reanimate: return Rule::PG;
                case Col::vision_light:
                case Col::vision_detect_life: return Rule::PArea;
                case Col::vision_night_eye: return Rule::PD;
                case Col::vision_clairvoyance: return Rule::P;
                case Col::movement_speed: return Rule::Level;
                case Col::movement_jump_fall: return Rule::PD;
                case Col::movement_water_walking: return Rule::P;
                case Col::utility_carry_weight: return Rule::Level;
                case Col::utility_water_breathing: return Rule::PD;
                case Col::utility_telekinesis: return Rule::P;
                case Col::utility_unlock: return Rule::PG;
                case Col::utility_slow_time: return Rule::PD;
                case Col::utility_teleport:
                case Col::utility_transmute:
                case Col::utility_size: return Rule::P;
                case Col::shout_recovery: return Rule::Level;
                case Col::soul_trap: return Rule::PD;
                case Col::survival_hunger: return Rule::Hunger;
                case Col::survival_thirst: return Rule::Thirst;
                case Col::survival_warmth: return Rule::Level;
                case Col::survival_fatigue:
                case Col::survival_intoxication: return Rule::P;
                case Col::meta_potion_duration: return Rule::Level;
                case Col::drain_skill: return Rule::Level;
                default: break;
            }
            if (StartsWith(n, "restore_") || StartsWith(n, "damage_") || StartsWith(n, "absorb_") ||
                StartsWith(n, "self_harm_")) {
                return Rule::Amount;
            }
            if (StartsWith(n, "fortify_vital_") || StartsWith(n, "regen_") || StartsWith(n, "drain_vital_") ||
                StartsWith(n, "weaken_regen_") || StartsWith(n, "resist_") || StartsWith(n, "weakness_") ||
                StartsWith(n, "fortify_skill_") || StartsWith(n, "fortify_combat_") || StartsWith(n, "weaken_combat_") ||
                StartsWith(n, "defense_")) {
                return Rule::Level;
            }
            if (StartsWith(n, "influence_")) return Rule::PGD;
            if (StartsWith(n, "summon_") || StartsWith(n, "stealth_")) return Rule::PD;
            return Rule::P;  // cure_*, transform_*, meta_xp_gain ...
        }

        float ClipDuration(std::uint32_t d) noexcept
        {
            return d >= kDurationSentinel ? kDurationCap : std::min(static_cast<float>(d), kDurationCap);
        }

        float DurationFactor(std::uint32_t d) noexcept
        {
            if (d == 0) return 1.0f;
            return static_cast<float>(std::log1p(ClipDuration(d)) / std::log1p(kDurationCap));
        }

        int VitalIndex(Col c) noexcept
        {
            switch (c) {
                case Col::restore_health: return 0;
                case Col::restore_magicka: return 1;
                case Col::restore_stamina: return 2;
                default: return -1;
            }
        }

        /// 0.24.31: a column the player's own vitals drive -- what a restore
        /// or a regeneration does for whoever it lands on. One cast at someone
        /// else keeps only its family (Grade).
        bool IsPlayerVital(Col c) noexcept
        {
            switch (c) {
                case Col::restore_health:
                case Col::restore_magicka:
                case Col::restore_stamina:
                case Col::regen_health:
                case Col::regen_magicka:
                case Col::regen_stamina: return true;
                default: return false;
            }
        }

        /// 0.24.34: where a vital restore or regeneration row lands -- the one
        /// routing Grade, the overshoot's amounts (MapItem), the totals and the
        /// rate per magicka (Extras) and the perk rows read. Only a spell or a
        /// scroll is cast where its delivery says (0.24.31); a potion lands on
        /// the drinker whatever its effect record says.
        enum class VitalRoute : std::uint8_t
        {
            NotVital,     // not a restore or regeneration of a vital
            Player,       // the player's own vital column
            Other,        // a health restore or regeneration cast at someone else: restore_health_other
            FamilyOnly,   // magicka or stamina cast at someone else: its family only
        };
        VitalRoute RouteVital(Col c, int delivery, bool castable) noexcept
        {
            if (!IsPlayerVital(c)) return VitalRoute::NotVital;
            if (!castable || delivery == kDeliverySelf) return VitalRoute::Player;
            return (c == Col::restore_health || c == Col::regen_health) ? VitalRoute::Other : VitalRoute::FamilyOnly;
        }

        float HungerSize(const MagicEffectRecord& m)
        {
            for (const auto& k : m.keywords) {
                if (StartsWith(k, "CCSM_RestoreHunger")) {
                    const std::string_view s = std::string_view(k).substr(18);
                    if (s == "Tiny") return 0.25f;
                    if (s == "Small") return 0.5f;
                    if (s == "Medium") return 0.75f;
                    if (s == "Large") return 1.0f;
                }
            }
            const std::string n = Lower(m.name);
            if (n.find("very small") != std::string::npos || n.find("tiny") != std::string::npos) return 0.25f;
            if (n.find("small") != std::string::npos) return 0.5f;
            if (n.find("medium") != std::string::npos) return 0.75f;
            if (n.find("large") != std::string::npos) return 1.0f;
            return 0.5f;
        }

        Col SlotColumn(std::uint32_t mask) noexcept
        {
            if (mask & 0x4) return Col::armour_slot_body;
            if (mask & 0x200) return Col::armour_slot_shield;
            if (mask & (0x1 | 0x2 | 0x800 | 0x1000)) return Col::armour_slot_head;
            if (mask & (0x8 | 0x10)) return Col::armour_slot_hands;
            if (mask & (0x80 | 0x100)) return Col::armour_slot_feet;
            if (mask & 0x20) return Col::armour_slot_amulet;
            if (mask & 0x40) return Col::armour_slot_ring;
            return Col::_Count;
        }

        Col WeaponTypeColumn(const ItemRecord& it) noexcept
        {
            switch (it.weaponType) {
                case 1: return Col::weapon_type_sword;
                case 2: return Col::weapon_type_dagger;
                case 3: return Col::weapon_type_war_axe;
                case 4: return Col::weapon_type_mace;
                case 5: return Col::weapon_type_greatsword;
                case 6: return HasKeyword(it.keywords, "WeapTypeWarhammer") ? Col::weapon_type_warhammer
                                                                            : Col::weapon_type_battleaxe;
                case 7: return Col::weapon_type_bow;
                case 9: return Col::weapon_type_crossbow;
                default: return Col::_Count;
            }
        }

        bool IsBolt(const ItemRecord& it)
        {
            if (it.ammoNonBolt) return !*it.ammoNonBolt;
            if (HasKeyword(it.keywords, "OCF_AmmoTypeBolt")) return true;
            if (HasKeyword(it.keywords, "OCF_AmmoTypeArrow")) return false;
            return Lower(it.name).find("bolt") != std::string::npos;
        }

        void Set(Cap& cap, Col c, float v)
        {
            if (c == Col::_Count || !(v > 0.0f)) return;
            for (auto& x : cap) {
                if (x.col == c) {
                    x.v = std::max(x.v, v);
                    return;
                }
            }
            cap.push_back(Value{ c, v });
        }

        /// Is this kept row the one that counts for column `c` of its item?
        /// A visible row always is; a hidden row only when no visible row of
        /// the item sets `c` (Simonrim repeats rows hidden at perk magnitudes).
        /// ... and a row of unknown strength only when no row that counts for
        /// `c` has a known strength.
        struct Eligibility
        {
            std::array<bool, kColumnCount> visibleHas{};
            std::array<bool, kColumnCount> knownHas{};
            explicit Eligibility(const ItemMapping& m) : Eligibility(m.rows) {}
            explicit Eligibility(const std::vector<KeptRow>& rows)
            {
                for (const auto& r : rows) {
                    if (!r.visible) continue;
                    if (r.col != Col::_Count) visibleHas[Index(r.col)] = true;
                    if (r.col2 != Col::_Count) visibleHas[Index(r.col2)] = true;
                }
                for (const auto& r : rows) {
                    if (r.unknown) continue;
                    for (const Col c : { r.col, r.col2 }) {
                        if (c != Col::_Count && (r.visible || !visibleHas[Index(c)])) knownHas[Index(c)] = true;
                    }
                }
            }
            [[nodiscard]] bool operator()(const KeptRow& r, Col c) const noexcept
            {
                return Visible(r, c) && (!r.unknown || !knownHas[Index(c)]);
            }
            /// The visibility test alone (the primary row's candidates).
            [[nodiscard]] bool Visible(const KeptRow& r, Col c) const noexcept
            {
                return c != Col::_Count && (r.visible || !visibleHas[Index(c)]);
            }
        };

        float RowValue(const KeptRow& r, Col c, const Populations& pops)
        {
            if (r.fullRestore) return 1.0f;
            const std::uint32_t group = pops.GradeGroup(c, r);
            // A zero magnitude through the engine's data: below every real value.
            if (r.graded && !(r.raw > 0.0f)) return 1.0f / static_cast<float>(pops.Size(c, group) + 1);
            if (r.graded) return pops.Percentile(c, group, r.raw) * r.post;
            return r.post;
        }

        // Group ids for grouped populations.
        constexpr std::uint32_t kGroupArrow = 1;
        constexpr std::uint32_t kGroupBolt = 2;
        // Weapon groups: a vanilla type is its column's index (< the column count, 244); a
        // sub-type is kGroupSubtype | a hash of its name; a type's fallback
        // population (every weapon of the type, sub-types included) is
        // kGroupTypeAll | the type's index.
        constexpr std::uint32_t kGroupSubtype = 0x80000000u;
        constexpr std::uint32_t kGroupTypeAll = 0x40000000u;
        // The timed populations (Populations::kGroupTimed) share Key()'s
        // group field with these: keep the ids apart. Arrow and bolt groups,
        // vanilla weapon types (column indices) and the gold_value kinds are
        // all small; sub-type and type-all ids carry their own high bits.
        static_assert(Populations::kGroupTimed > kColumnCount && Populations::kGroupTimed > kGroupBolt);
        static_assert((Populations::kGroupTimed & (kGroupSubtype | kGroupTypeAll)) == 0);

        /// A row's GetRandomPercent share (core/EffectConditions.h): its
        /// expected strength. A graded row scales what is graded (so the
        /// population sees the expected magnitude too), a presence row its value.
        void ApplyChance(KeptRow& k, float chance) noexcept
        {
            if (!(chance < 1.0f)) return;
            k.total *= chance;
            if (k.graded) k.raw *= chance;
            else k.post *= chance;
        }

        /// The OCF sub-type keywords that differ from their vanilla weapon
        /// type (OCF_WeapType<Name>1H/2H): a quarterstaff is typed Warhammer
        /// (811 in the LoreRim dump) or Battleaxe (146), a halberd Battleaxe,
        /// a pike or a two-handed spear Greatsword. The vanilla ones (Sword1H,
        /// Greatsword2H ... Bow, Crossbow) and the movement classes (Pole*)
        /// are not sub-types.
        std::string_view WeaponSubtype(const std::vector<std::string>& keywords) noexcept
        {
            constexpr std::string_view kPrefix = "OCF_WeapType";
            std::string_view best;
            for (const auto& k : keywords) {
                const std::string_view kv = k;
                if (kv.substr(0, kPrefix.size()) != kPrefix) continue;
                const std::string_view n = kv.substr(kPrefix.size());
                if (n.empty() || n.substr(0, 4) == "Pole" || n.substr(0, 3) == "Bow" || n.substr(0, 8) == "Crossbow") continue;
                if (n == "Sword1H" || n == "Dagger1H" || n == "WarAxe1H" || n == "Mace1H" || n == "Greatsword2H" ||
                    n == "Battleaxe2H" || n == "Warhammer2H") {
                    continue;
                }
                if (best.empty() || n < best) best = n;  // several: the first by name, so the choice is stable
            }
            return best;
        }

        /// The group of a (vanilla type, sub-type) pair: a sub-type keyword
        /// can sit on more than one vanilla type (Glaive2H on 33 greatswords
        /// and 4 battleaxes, Katana1H on 417 swords, 2 greatswords and a
        /// dagger), and each type has its own damage scale, so the pair is
        /// the key.
        std::uint32_t SubtypeGroup(std::string_view name, std::uint32_t typeGroup) noexcept
        {
            std::uint32_t h = 2166136261u;  // FNV-1a over the type, then the name
            for (int i = 0; i < 4; ++i) {
                h ^= (typeGroup >> (8 * i)) & 0xFFu;
                h *= 16777619u;
            }
            for (const char c : name) {
                h ^= static_cast<unsigned char>(c);
                h *= 16777619u;
            }
            return kGroupSubtype | (h & 0x3FFFFFFFu);
        }
    }

    // =========================================================================
    std::string_view ValueRuleName(Col c)
    {
        static constexpr std::string_view kNames[] = { "Amount", "Level", "P", "PD", "PG", "PGD", "PArea", "Hunger", "Thirst" };
        return kNames[static_cast<std::size_t>(RuleOf(c))];
    }

    float Get(const Cap& cap, Col c) noexcept
    {
        for (const auto& v : cap) {
            if (v.col == c) return v.v;
        }
        return 0.0f;
    }

    bool HasEffectColumn(const Cap& cap) noexcept
    {
        return std::any_of(cap.begin(), cap.end(), [](const Value& v) { return IsEffect(v.col); });
    }

    std::string FormatCap(const Cap& cap)
    {
        std::string out;
        char buf[32];
        for (const auto& v : cap) {
            if (!out.empty()) out += ';';
            out += Name(v.col);
            out += '=';
            const auto r = std::to_chars(buf, buf + sizeof(buf), v.v, std::chars_format::general, 4);
            out.append(buf, r.ptr);
        }
        return out;
    }

    bool DescribesItem(const Cap& cap, Kind kind) noexcept
    {
        if (HasEffectColumn(cap)) return true;
        switch (kind) {
            case Kind::Weapon: return Get(cap, Col::weapon_damage) > 0.0f;
            case Kind::Ammo: return Get(cap, Col::ammo_damage) > 0.0f;
            case Kind::Light: return Get(cap, Col::kind_light) > 0.0f;
            case Kind::SoulGem: return Get(cap, Col::soulgem_capacity) > 0.0f;
            default: return false;
        }
    }

    // The narcotic column's marks (effects.csv `narcotic`: alcohol and drugs,
    // one group; 0.24.9 named it alcohol, 0.24.16 renamed it). Evidence: the
    // LoreRim dump of 2026-10-10 and the live load order (houseCARL).
    namespace
    {
        // Item keywords. OCF_AlchDrinkAlcohol (OCF, distributed by KID) tags 35
        // of LoreRim's 56 drinks; the Alcohol* family (LoreRim - Food
        // Tweaks.esp) 55 of them, the mods' drinks OCF misses included.
        // OCF_AlchDrug / OCF_AlchDrugSkooma: the Skoomas and Sleeping Tree Sap
        // (not Sweet Skooma: the effect marks below catch it).
        // MAG_FoodTypeDrugs: Simonrim's (Gourmet) Skoomas. VendorItemAlcohol,
        // CACO_IsAlcohol, VendorItemSkooma: the old ItemClassifier's tier 1
        // (CACO); none in LoreRim.
        constexpr std::array<std::string_view, 12> kNarcoticItemKeywords{
            "OCF_AlchDrinkAlcohol", "AlcoholWine", "AlcoholMead", "AlcoholSpirit", "AlcoholGrain",
            "AlcoholRectifiedSpirit", "OCF_AlchDrug", "OCF_AlchDrugSkooma", "MAG_FoodTypeDrugs",
            "VendorItemAlcohol", "CACO_IsAlcohol", "VendorItemSkooma",
        };
        // Effect (MGEF) keywords. Feat_KW_Alcohol (Requiem - Special Feats.esp):
        // the "Alcohol" effect on all 56 LoreRim drinks; BOOB_AlcoholBadEffect
        // (BOOB - Requiem.esp): their Inebriation, and Balmora Blue's. The
        // MAG_ ones are the old classifier's tier 1b (Simonrim's Apothecary /
        // Gourmet): MAG_FoodItemDrugs is on Simonrim's Skooma effects.
        constexpr std::array<std::string_view, 5> kNarcoticEffectKeywords{
            "Feat_KW_Alcohol", "BOOB_AlcoholBadEffect", "MAG_DrinkAlcoholFortify", "MAG_DrinkAlcoholDamage",
            "MAG_FoodItemDrugs",
        };
        // Effects that only a drink or a drug carries, by defining plugin and
        // local id (how OverrideTable keys an MGEF). Carriers: houseCARL's
        // reverse carrier walk over the LoreRim-5 load order, 2026-10-30.
        struct MgefMark
        {
            std::string_view plugin;   // lower case
            std::uint32_t local;
        };
        constexpr std::array<MgefMark, 6> kNarcoticEffects{ {
            // The drink drawback: vanilla FoodDamageStaminaRate ("Damage Stamina
            // Regeneration"), LoreRim's REQ_Alcohol_DamageRegeneration
            // ("Inebriation"). Vanilla tags no drink, so this marks its drinks;
            // in LoreRim its 57 carriers are the 56 drinks and Balmora Blue.
            { "skyrim.esm", 0x10C645 },
            // dunSleepingTreeDruggedAlch ("Drugged"): its two carriers are
            // Sleeping Tree Sap and Redwater Skooma, vanilla's only drug mark.
            { "skyrim.esm", 0x0E3CBB },
            // DLC1dunRedwaterSkoomaEffect: Redwater Skooma alone.
            { "dawnguard.esm", 0x01391E },
            // Requiem's Skooma: REQ_AlchDamageHealthSkoomaSide ("Damage Health")
            // and REQ_Effect_Drug_Skooma01_FX ("Spiritedness"). Carriers, each:
            // Skooma, Skooma Pipe and Sweet Skooma (Unmarked Locations Pack,
            // which has no drug keyword).
            { "requiem.esp", 0x0693C3 },
            { "requiem.esp", 0x191518 },
            // WindhelmSSE's 0WHMoonshine ("Drugged"): both Windhelm Homebrews,
            // the food and the guard-scene potion (which has no keyword).
            { "windhelmsse.esp", 0x367FBC },
        } };

        bool AnyOf(const std::vector<std::string>& kws, std::span<const std::string_view> marks) noexcept
        {
            return std::any_of(kws.begin(), kws.end(), [&](const std::string& k) {
                return std::find(marks.begin(), marks.end(), std::string_view(k)) != marks.end();
            });
        }

        bool IsNarcoticEffect(const MagicEffectRecord& m)
        {
            const std::uint32_t local = OverrideTable::LocalId(m.formId);
            if (std::none_of(kNarcoticEffects.begin(), kNarcoticEffects.end(),
                             [&](const MgefMark& k) { return k.local == local; })) {
                return false;   // the common case, with no plugin name to lower
            }
            const std::string plugin = Lower(m.plugin);
            return std::any_of(kNarcoticEffects.begin(), kNarcoticEffects.end(),
                               [&](const MgefMark& k) { return k.local == local && k.plugin == plugin; });
        }
    }

    bool IsNarcotic(const ItemRecord& it, const EffectTable& effects)
    {
        // Taken, not applied: a poison goes on a blade, so it is never one
        // (the dump has a Poisoned Firebrand Wine poison; it carries no mark).
        if (it.kind != Kind::Potion && it.kind != Kind::Food) return false;
        if (AnyOf(it.keywords, kNarcoticItemKeywords)) return true;
        for (const auto& row : it.effects) {
            if (row.effect >= effects.size()) continue;
            const auto& m = effects[row.effect];
            if (AnyOf(m.keywords, kNarcoticEffectKeywords) || IsNarcoticEffect(m)) return true;
        }
        return false;
    }

    School SchoolFromName(std::string_view s) noexcept
    {
        if (s == "Alteration") return School::Alteration;
        if (s == "Conjuration") return School::Conjuration;
        if (s == "Destruction") return School::Destruction;
        if (s == "Illusion") return School::Illusion;
        if (s == "Restoration") return School::Restoration;
        return School::None;
    }

    std::string_view SchoolName(School s) noexcept
    {
        switch (s) {
            case School::Alteration: return "Alteration";
            case School::Conjuration: return "Conjuration";
            case School::Destruction: return "Destruction";
            case School::Illusion: return "Illusion";
            case School::Restoration: return "Restoration";
            default: return "";
        }
    }

    RowTally& RowTally::operator+=(const RowTally& o) noexcept
    {
        rows += o.rows;
        hidden += o.hidden;
        hiddenKept += o.hiddenKept;
        visible += o.visible;
        helper += o.helper;
        wrapperUnknown += o.wrapperUnknown;
        carrier += o.carrier;
        counted += o.counted;
        mapped += o.mapped;
        return *this;
    }

    std::vector<EffectClass> ClassifyAll(const EffectTable& effects, const OverrideTable* overrides)
    {
        std::vector<EffectClass> out;
        out.reserve(effects.size());
        for (const auto& e : effects) out.push_back(ClassifyEffect(e, overrides));
        return out;
    }

    namespace
    {
        bool IsGraded(Rule r) noexcept
        {
            return r == Rule::Amount || r == Rule::Level || r == Rule::PG || r == Rule::PGD || r == Rule::PArea;
        }

        /// A graded column whose strength the record does not hold: a magnitude
        /// of 0, or a Light with no light radius (its magnitude is not its
        /// strength), or an area column with neither area nor magnitude.
        bool UnknownStrength(const EffectRow& row, const MagicEffectRecord& m, Rule rule) noexcept
        {
            if (rule == Rule::PArea) {
                return m.archetype == kArchLight ? m.lightRadius <= 0 : (row.area == 0 && row.magnitude == 0.0f);
            }
            return IsGraded(rule) && row.magnitude == 0.0f;
        }
    }

    void ResolveZeroMagnitudes(const std::vector<ItemRecord>& items, const EffectTable& effects,
                               std::vector<EffectClass>& classes)
    {
        std::vector<bool> done(effects.size(), false);
        auto visit = [&](const EffectRow& row) {
            if (row.effect >= effects.size() || done[row.effect]) return;
            auto& cls = classes[row.effect];
            if (cls.route != Route::Data || !cls.Mapped()) return;
            const auto& m = effects[row.effect];
            if (!UnknownStrength(row, m, RuleOf(cls.col))) return;
            done[row.effect] = true;
            cls.zeroNone = DescriptionSaysNone(m.description);
            if (const auto d = DescriptionColumn(m.description, m.detrimental)) cls.zeroColumn = *d;
            const auto n = DescriptionNumber(m.description);
            cls.zeroNumber = n.value;
            cls.zeroPercent = n.percent;
            if (const auto nc = NameColumn(m.name)) cls.zeroNamed = FamilyKey(*nc) == FamilyKey(cls.col);
            bool empty = true;
            for (const char c : m.description) {
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n') empty = false;
            }
            cls.zeroDescEmpty = empty;
        };
        for (const auto& it : items) {
            for (const auto& row : it.effects) {
                visit(row);
                if (row.effect < effects.size()) {
                    for (const auto& p : effects[row.effect].payload) visit(p);
                }
            }
        }
    }

    bool InScope(const ItemRecord& it, const EffectTable& effects)
    {
        if (IsBadItemName(it.name)) return false;
        switch (it.kind) {
            case Kind::Spell: {
                if (!SpellShapeInScope(it.spellType, it.castingType)) return false;
                if (!(it.magickaCost < 5000.0f)) return false;
                const bool visible = std::any_of(it.effects.begin(), it.effects.end(), [&](const EffectRow& r) {
                    return r.effect < effects.size() && !effects[r.effect].HiddenInUI();
                });
                if (!visible) return false;
                if (it.taughtByTome) return *it.taughtByTome;
                return it.magickaCost > 0.5f;
            }
            case Kind::Scroll: return it.value > 0;
            case Kind::Potion:
            case Kind::Poison:
            case Kind::Food: return it.playable;
            case Kind::Weapon: return it.playable && it.value > 0 && it.weaponType != kWeaponHandToHand;
            case Kind::Ammo:
            case Kind::Armour: return it.playable && it.value > 0;
            case Kind::SoulGem:
            case Kind::Light: return true;
            default: return false;
        }
    }

    // =========================================================================
    // MapItem
    // =========================================================================
    namespace
    {
        bool HiddenWhitelisted(Col c)
        {
            if (c == Col::stealth_invisibility) return false;  // perk / cloak variants
            switch (FamilyKey(c)) {
                case Col::damage: case Col::absorb: case Col::restore: case Col::fortify_vital: case Col::regen:
                case Col::drain_vital: case Col::weaken_regen: case Col::resist: case Col::weakness: case Col::defense:
                case Col::control: case Col::fortify_skill: case Col::fortify_combat: case Col::weaken_combat:
                case Col::movement: case Col::survival: case Col::cure: case Col::stealth:
                    return true;
                default:
                    return false;
            }
        }

        /// The hidden row's name must not name another family (damage and
        /// absorb count as one).
        bool NameAgrees(const EffectClass& cls, Col c)
        {
            if (cls.nameFamily == Col::_Count) return true;
            const Col a = cls.nameFamily;
            const Col b = FamilyKey(c);
            if (a == b) return true;
            const auto dmgAbs = [](Col x) { return x == Col::damage || x == Col::absorb; };
            return dmgAbs(a) && dmgAbs(b);
        }

        enum class Zero : std::uint8_t { None, Unmapped, Describe, Named, Unresolved };

        /// A data-route row whose strength is unknown: what to do with it
        /// (core/EffectMapper.h, ResolveZeroMagnitudes). Unresolved rows are
        /// settled per item: a carrier next to a kept row, else unmapped.
        Zero ZeroCase(const EffectRow& row, const MagicEffectRecord& m, const EffectClass& cls)
        {
            if (cls.route != Route::Data || !cls.Mapped()) return Zero::None;
            if (!UnknownStrength(row, m, RuleOf(cls.col))) return Zero::None;
            if (cls.zeroNone) return Zero::Unmapped;
            if (cls.zeroColumn != Col::_Count) return Zero::Describe;
            if (cls.zeroNamed) return Zero::Named;
            return Zero::Unresolved;
        }

        /// The side-effect rule (core/EffectRules.h, SelfHarmColumn): a harm
        /// column on a row that harms the item's user becomes its self_harm*
        /// column; any other class is returned as it is.
        EffectClass AsSelfHarm(const EffectClass& in)
        {
            const Col sh = SelfHarmColumn(in.col);
            if (sh == Col::_Count) return in;
            EffectClass d = in;
            d.col = sh;
            d.col2 = Col::_Count;
            return d;
        }

        KeptRow MakeRow(const EffectRow& row, const MagicEffectRecord& m, const EffectClass& cls, bool visible,
                        bool constantItem, float zeroFactor = kNeutralStrength, bool zeroStated = false);

        /// The kept row of a Describe / Named zero (its class goes to *cls).
        /// Describe: the column the description names; its stated number is
        /// the magnitude when plain, a value of p/100 when a percentage (kept
        /// out of the population: percentages and points never share one), and
        /// with no number the strength is unknown. Named: the row's own column,
        /// strength unknown. An unknown strength on a graded column is
        /// kNeutralStrength, never the top.
        KeptRow ZeroRow(const EffectRow& row, const MagicEffectRecord& m, const EffectClass& in, Zero z, bool visible,
                        bool constantItem, EffectClass* cls, bool harmsUser = false)
        {
            EffectClass d = in;
            if (z == Zero::Describe) {
                d.col = in.zeroColumn;
                d.col2 = Col::_Count;
                d.route = Route::Description;
            }
            else {
                d.route = Route::Name;
            }
            if (harmsUser) d = AsSelfHarm(d);
            EffectRow r2 = row;
            float factor = 0.0f;
            if (IsGraded(RuleOf(d.col))) {
                if (z == Zero::Describe && in.zeroNumber > 0.0f && !in.zeroPercent) r2.magnitude = in.zeroNumber;
                else if (z == Zero::Describe && in.zeroNumber > 0.0f) factor = std::min(in.zeroNumber / 100.0f, 1.0f);
                else factor = kNeutralStrength;
            }
            const bool stated = z == Zero::Describe && in.zeroNumber > 0.0f;  // a percentage, when factor is set
            KeptRow k = MakeRow(r2, m, d, visible, constantItem, factor > 0.0f ? factor : kNeutralStrength, stated);
            if (factor > 0.0f && k.graded) {  // a magnitude that is not the strength (a Light with no radius)
                k.graded = false;
                k.raw = 0.0f;
                k.post *= factor;
                k.unknown = !stated;
            }
            if (cls) *cls = d;
            return k;
        }

        KeptRow MakeRow(const EffectRow& row, const MagicEffectRecord& m, const EffectClass& cls, bool visible,
                        bool constantItem, float zeroFactor, bool zeroStated)
        {
            KeptRow k;
            k.col = cls.col;
            k.col2 = cls.col2;
            k.visible = visible;
            k.cureByArchetype = cls.cureByArchetype;
            k.hostile = m.hostile || (m.flags & kFlagHostile) != 0;  // cleared by MapItem for a row that harms the user
            k.delivery = m.delivery;
            k.duration = row.duration;
            k.area = row.area;
            k.school = SchoolFromName(m.school);

            const float mag = std::fabs(row.magnitude);
            const float d = ClipDuration(row.duration);
            switch (RuleOf(cls.col)) {
                case Rule::Amount:
                    k.raw = mag * std::max(d, 1.0f);
                    k.graded = true;
                    if (VitalIndex(cls.col) >= 0) {
                        // 0.24.34: a vital restore grades its rate, the
                        // magnitude -- per second over time or concentrated,
                        // all of it at once when instant -- and keeps its
                        // total for total_restore_* and the overshoot.
                        k.total = k.raw;
                        k.raw = mag;
                        if (row.magnitude >= kFullRestore) k.fullRestore = true;
                    }
                    break;
                case Rule::Level:
                    // Timed: graded within the column's timed population
                    // (Populations::RowGroup), not against constant gear. A row
                    // of an hour or more (sentinels included) reads mag *
                    // 3600/3600 = mag, gear's scale, so it stays with gear.
                    k.timed = !(constantItem || row.duration == 0 || d >= kDurationCap);
                    k.raw = k.timed ? mag * d / kDurationCap : mag;
                    k.graded = true;
                    break;
                case Rule::P: k.post = 1.0f; break;
                case Rule::PD: k.post = DurationFactor(row.duration); break;
                case Rule::PG:
                    k.raw = mag;
                    k.graded = true;
                    break;
                case Rule::PGD:
                    k.raw = mag;
                    k.graded = true;
                    k.post = DurationFactor(row.duration);
                    break;
                case Rule::PArea:
                    // "P x G(area or radius)": a Light effect's strength is its
                    // light's radius (a stated number stands in when it has
                    // none); anything else grades its area or magnitude.
                    k.raw = m.archetype == kArchLight
                                ? (m.lightRadius > 0 ? static_cast<float>(m.lightRadius) : mag)
                                : std::max(static_cast<float>(row.area), mag);
                    k.graded = true;
                    break;
                case Rule::Hunger: k.post = HungerSize(m); break;
                case Rule::Thirst: k.post = 0.5f; break;
            }
            // A graded column with no magnitude. Through a script route (keyword,
            // name, description, override) the script carries the amount and the
            // record says 0: the strength is unknown, so the value is
            // `zeroFactor` -- kNeutralStrength, or a stated percentage p/100 --
            // never the top. Through the engine's own data (route Data) an
            // unknown strength was settled before this (ZeroCase / ZeroRow);
            // what still grades 0 here (a Level row of magnitude 0) grades at
            // the bottom of the population it grades in (1/(N+1), N that
            // population's size, Populations::GradeGroup; zeros are not in it).
            if (k.graded && !(k.raw > 0.0f) && !k.fullRestore) {
                k.raw = 0.0f;
                k.total = 0.0f;
                if (cls.route != Route::Data) {
                    k.graded = false;
                    k.post *= zeroFactor;
                    k.unknown = !zeroStated;
                }
            }
            return k;
        }
    }

    ItemMapping MapItem(const ItemRecord& it, const EffectTable& effects, const std::vector<EffectClass>& classes)
    {
        ItemMapping m;
        m.kind = it.kind;
        m.formId = it.formId;
        m.inScope = InScope(it, effects);
        m.constantItem = it.kind == Kind::Armour || it.castingType == kCastConstant || it.enchantCastingType == kCastConstant;

        bool hydrated = false;
        bool aura = false;
        bool hazard = false;
        struct Pending
        {
            std::size_t index;
            bool descEmpty;
        };
        std::vector<Pending> unresolved;

        // 0.23.30: what a row's conditions say (core/EffectConditions.h): the
        // MGEF's (classified once) and the effect item's, both of which must pass.
        auto gateOf = [](const EffectRow& r, const MagicEffectRecord& mg, const EffectClass& cls) {
            Gate g = cls.gate;
            if (!r.conditions.empty()) MergeGate(g, ReadGate(r.conditions, SubjectIsUser(mg)));
            return g;
        };
        // Where a mapped row goes: a bane (a target-family gate on a row that
        // lands on others, on a column that does not already name its target)
        // stays out of cap(i) until the bane columns exist (roadmap); a perk
        // row goes beside it (perkRows); anything else into it. The chance
        // scales the row in every case. True when the row is in cap(i).
        auto place = [&m](KeptRow k, const Gate& g, const MagicEffectRecord& lands, RowOutcome& o) {
            o.chance = g.chance;
            ApplyChance(k, g.chance);
            if (g.targetFamily && LandsOnOthers(lands) && !NamesItsTarget(k.col)) {
                o.bane = true;
                m.factRows.push_back(std::move(k));
                return false;
            }
            if (g.PerkGated()) {
                o.perk = true;
                m.factRows.push_back(k);
                m.perkRows.push_back(PerkRow{ std::move(k), g.perks });
                return false;
            }
            m.rows.push_back(std::move(k));
            return true;
        };

        for (const auto& row : it.effects) {
            RowOutcome o;
            ++m.tally.rows;
            if (row.effect >= effects.size()) {
                m.outcomes.push_back(o);
                continue;
            }
            // A spell or scroll casts by its own delivery, whatever its effects'
            // records say: LoreRim's "Healing Aura on Target" (a target-actor
            // spell) carries the self-delivered Restore Health of its "on Self"
            // twin, and read by the effect it was a self heal (2026-11-13).
            // Every rule below that asks where the row lands reads this.
            const MagicEffectRecord* lands = &effects[row.effect];
            MagicEffectRecord asCast;
            if ((it.kind == Kind::Spell || it.kind == Kind::Scroll) && it.delivery >= 0 &&
                it.delivery != lands->delivery) {
                asCast = *lands;
                asCast.delivery = it.delivery;
                lands = &asCast;
            }
            const auto& mg = *lands;
            const auto& cls = classes[row.effect];
            o.cls = cls;
            o.hidden = mg.HiddenInUI();
            // A harm row on a food or potion is a side effect (self_harm*),
            // decided after the row's keep and strength checks, which read
            // the MGEF's own column. Whatever column such a row keeps
            // (self_harm*, survival_intoxication's "Drugged", any other), its
            // hostility is aimed at the drinker: it does not set `hostile`
            // ("the item acts on others"). Direct rows only: see the wrapper
            // branch below.
            const bool harmsUser = HarmsUser(it.kind, mg);
            if (cls.hydrated) hydrated = true;

            if (!o.hidden) {
                ++m.tally.visible;
                if (mg.archetype == kArchCloak) aura = true;
                if (mg.archetype == kArchSpawnHazard) hazard = true;
                if (cls.route == Route::Helper) {
                    ++m.tally.helper;
                }
                else if (cls.route == Route::Wrapper) {
                    if (!mg.payload.empty()) {
                        o.counted = true;
                        // The payload spell's effects describe the wrapper. Their
                        // own hidden flag does not matter: the payload is never
                        // shown in the UI by itself.
                        //
                        // No side-effect rule here (HarmsUser, 0.23.16), on
                        // purpose: a cloak's or hazard's payload hits the
                        // actors around the user, not the user, so its harm
                        // stays a target-harm column and its hostility sets
                        // `hostile` even on a food or potion. No food or potion
                        // in the three dumps carries a wrapper today.
                        //
                        // 0.23.30: graded over the WRAPPER's duration. A cloak
                        // re-applies its payload (typically 1 s) to whoever is
                        // near for as long as it lasts, and a hazard for as long
                        // as it stands, so "10 per second for 60 s" is 600, not
                        // 10 (the dump audit: median wrapper 30 s, median payload
                        // 1 s; 113 of 137 forms graded a tick of 1 s or less).
                        // A payload longer than its wrapper keeps its own.
                        const Gate wrapperGate = gateOf(row, mg, cls);
                        for (const auto& p : mg.payload) {
                            if (p.effect >= effects.size()) continue;
                            const auto& pc = classes[p.effect];
                            if (!pc.Mapped() || pc.route == Route::Helper) continue;
                            const auto& pm = effects[p.effect];
                            const Zero z = ZeroCase(p, pm, pc);
                            if (z == Zero::Unmapped || z == Zero::Unresolved) continue;  // nothing to say about it
                            EffectRow pr = p;
                            pr.duration = std::max(p.duration, row.duration);
                            KeptRow k = (z == Zero::Describe || z == Zero::Named)
                                            ? ZeroRow(pr, pm, pc, z, true, m.constantItem, nullptr)
                                            : MakeRow(pr, pm, pc, true, m.constantItem);
                            Gate g = wrapperGate;
                            MergeGate(g, gateOf(p, pm, pc));
                            RowOutcome po;
                            if (place(std::move(k), g, pm, po)) o.kept = true;
                            o.perk = o.perk || po.perk;
                            o.bane = o.bane || po.bane;
                            o.chance = std::min(o.chance, po.chance);
                            o.mapped = true;
                        }
                    }
                    else if (cls.wrapperDescription != Col::_Count) {
                        // No payload to read (none, or a dump without the
                        // column): the wrapper's own description, as for any
                        // effect nothing else maps. Like the payload above, it
                        // describes what hits the actors around: no
                        // side-effect rule (deliberate, 0.23.16).
                        EffectClass d = cls;
                        d.col = cls.wrapperDescription;
                        d.col2 = Col::_Count;
                        d.route = Route::Description;
                        o.cls = d;
                        o.counted = true;
                        o.mapped = true;
                        o.kept = place(MakeRow(row, mg, d, true, m.constantItem), gateOf(row, mg, cls), mg, o);
                    }
                    else {
                        // A wrapper with nothing to read is not counted, like a
                        // helper: the payload is where its mechanics live.
                        ++m.tally.wrapperUnknown;
                    }
                }
                else {
                    const Zero z = ZeroCase(row, mg, cls);
                    if (z == Zero::Unresolved) {
                        // Settled below, once the item's other rows are known.
                        unresolved.push_back({ m.outcomes.size(), cls.zeroDescEmpty });
                    }
                    else if (z == Zero::Unmapped) {
                        o.counted = true;  // the description says no column applies
                        o.cls.col = Col::_Count;
                        o.cls.col2 = Col::_Count;
                        o.cls.route = Route::Unmapped;
                    }
                    else {
                        o.counted = true;
                        if (cls.Mapped()) {
                            o.mapped = true;
                            KeptRow k;
                            if (z == Zero::Describe || z == Zero::Named) {
                                k = ZeroRow(row, mg, cls, z, true, m.constantItem, &o.cls, harmsUser);
                            }
                            else {
                                if (harmsUser) o.cls = AsSelfHarm(cls);
                                k = MakeRow(row, mg, o.cls, true, m.constantItem);
                            }
                            if (harmsUser) k.hostile = false;
                            o.kept = place(std::move(k), gateOf(row, mg, cls), mg, o);
                        }
                    }
                }
            }
            else {
                ++m.tally.hidden;
                if (cls.Mapped() && cls.route != Route::Helper && HiddenWhitelisted(cls.col) &&
                    !cls.helperName && NameAgrees(cls, cls.col)) {
                    const Zero z = ZeroCase(row, mg, cls);
                    if (z == Zero::Describe || z == Zero::Named || z == Zero::None) {
                        KeptRow k;
                        if (z == Zero::None) {
                            if (harmsUser) o.cls = AsSelfHarm(cls);
                            k = MakeRow(row, mg, o.cls, false, m.constantItem);
                        }
                        else {
                            k = ZeroRow(row, mg, cls, z, false, m.constantItem, &o.cls, harmsUser);
                        }
                        if (harmsUser) k.hostile = false;
                        o.kept = place(std::move(k), gateOf(row, mg, cls), mg, o);
                        if (o.kept) ++m.tally.hiddenKept;
                    }
                }
            }
            if (o.counted) ++m.tally.counted;
            if (o.mapped) ++m.tally.mapped;
            m.outcomes.push_back(o);
        }

        // Visible rows whose strength is unknown and that nothing reads: a
        // CARRIER (not counted) only when it is provably a companion -- no
        // description, next to a visible row the item keeps (Requiem's
        // "Dispel Armor" on a weapon enchantment, Earthquake's zero row
        // beside "Earthquake Damage", the Mystic/Dread variants beside a kept
        // "Bound Armor"). Anything else is counted as unmapped.
        if (!unresolved.empty()) {
            bool keptVisible = false;
            for (const auto& o : m.outcomes) {
                if (o.kept && !o.hidden) keptVisible = true;
            }
            for (const auto& u : unresolved) {
                auto& o = m.outcomes[u.index];
                if (keptVisible && u.descEmpty) {
                    o.carrier = true;
                    ++m.tally.carrier;
                }
                else {
                    o.counted = true;
                    o.cls.col = Col::_Count;
                    o.cls.col2 = Col::_Count;
                    o.cls.route = Route::Unmapped;
                    ++m.tally.counted;
                }
            }
        }

        if (hydrated) {
            for (auto& r : m.rows) {
                if (r.col == Col::survival_thirst) r.post = 1.0f;
            }
        }

        // Restore amounts (absolute) for the overshoot cross-feature: the item's
        // TOTAL per vital (effects.csv), summed over the rows that count for the
        // column (visible ones when there are any, so Simonrim's hidden perk
        // variants are not added on top). 0.24.31: a spell's or scroll's row
        // cast at someone else (Healing Touch, Healing Aura on Target) restores
        // them, not the user: its overshoot of the user's gap meant nothing, and
        // at full health it read as a full overshoot against the heal.
        {
            const Eligibility eligible(m);
            const bool castable = it.kind == Kind::Spell || it.kind == Kind::Scroll;
            for (const auto& r : m.rows) {
                const int v = VitalIndex(r.col);
                if (v < 0 || !eligible(r, r.col)) continue;
                if (RouteVital(r.col, r.delivery, castable) != VitalRoute::Player) continue;
                const auto vi = static_cast<std::size_t>(v);
                if (r.fullRestore) m.fullRestore[vi] = true;
                else m.restoreAmount[vi] += r.total;   // 0.24.34: raw is the rate
                m.restoreSeconds[vi] = std::max(m.restoreSeconds[vi], static_cast<float>(r.duration));
            }
        }

        // ---- item features, weapon and armour stats -------------------------
        auto fix = [&](Col c, float v) { Set(m.fixed, c, v); };
        const bool isStaff = it.kind == Kind::Weapon && it.weaponType == kWeaponStaff;
        switch (it.kind) {
            case Kind::Spell: fix(Col::kind_spell, 1.0f); break;
            case Kind::Scroll: fix(Col::kind_scroll, 1.0f); break;
            case Kind::Potion: fix(Col::kind_potion, 1.0f); break;
            case Kind::Poison: fix(Col::kind_poison, 1.0f); break;
            case Kind::Food: fix(Col::kind_food, 1.0f); break;
            case Kind::Weapon: fix(isStaff ? Col::kind_staff : Col::kind_weapon, 1.0f); break;
            case Kind::Ammo: fix(Col::kind_ammo, 1.0f); break;
            case Kind::Armour: fix(Col::kind_armour, 1.0f); break;
            case Kind::SoulGem: fix(Col::kind_soulgem, 1.0f); break;
            case Kind::Light: fix(Col::kind_light, 1.0f); break;
            default: break;
        }
        if (IsNarcotic(it, effects)) fix(Col::narcotic, 1.0f);
        m.consumable = it.kind == Kind::Potion || it.kind == Kind::Poison || it.kind == Kind::Food ||
                       it.kind == Kind::Scroll || it.kind == Kind::Ammo || it.kind == Kind::SoulGem;
        if (m.consumable) fix(Col::consumable, 1.0f);
        m.value = it.value;
        if (it.kind == Kind::Spell) m.magickaCost = it.magickaCost;
        if (it.kind == Kind::Weapon) m.chargeCost = it.chargeCost;   // 0.24.45
        if ((it.kind == Kind::Spell || it.kind == Kind::Scroll) && it.castingType == kCastConcentration) {
            fix(Col::concentration, 1.0f);
        }
        if (aura) fix(Col::aura, 1.0f);
        if (hazard || HasKeyword(it.keywords, "MagicRune") || HasKeyword(it.keywords, "CircleSpell") ||
            HasKeyword(it.keywords, "WallSpell")) {
            fix(Col::ground_area, 1.0f);
        }
        for (const auto& row : it.effects) {
            if (row.effect >= effects.size()) continue;
            const auto& kws = effects[row.effect].keywords;
            if (HasKeyword(kws, "MagicRune") || HasKeyword(kws, "CircleSpell") || HasKeyword(kws, "WallSpell")) {
                fix(Col::ground_area, 1.0f);
            }
        }

        if (it.kind == Kind::Weapon && !isStaff) {
            const Col tc = WeaponTypeColumn(it);
            if (tc != Col::_Count) {
                fix(tc, 1.0f);
                // 0.23.30: stats are graded within the OCF sub-type when there
                // is one (a quarterstaff among quarterstaffs, not warhammers),
                // with the vanilla type as the fallback population. No new
                // column: weapon_type_* stays the vanilla type (what the game's
                // animations and perks key on).
                const auto typeGroup = static_cast<std::uint32_t>(tc);
                const std::string_view sub = WeaponSubtype(it.keywords);
                const std::uint32_t g = sub.empty() ? typeGroup : SubtypeGroup(sub, typeGroup);
                const std::uint32_t all = kGroupTypeAll | typeGroup;
                const bool fb = !sub.empty();
                m.grouped.push_back({ Col::weapon_damage, g, it.damage, false, 0, 0, all, fb });
                m.grouped.push_back({ Col::weapon_crit, g, it.critDamage, false, 0, 0, all, fb });
                m.grouped.push_back({ Col::weapon_speed, g, it.speed, true, 0.5f, 2.0f, all, fb });
                m.grouped.push_back({ Col::weapon_reach, g, it.reach, true, 0.0f, 0.0f, all, fb });
            }
            const bool ranged = it.weaponType == kWeaponBow || it.weaponType == kWeaponCrossbow;
            fix(ranged ? Col::weapon_ranged : Col::weapon_melee, 1.0f);
            if (it.twoHanded) fix(Col::weapon_two_handed, 1.0f);
            if (HasKeyword(it.keywords, "WeapMaterialSilver") || HasKeywordPrefix(it.keywords, "DBWR_Silver")) {
                fix(Col::weapon_silver, 1.0f);
            }
            if (HasKeyword(it.keywords, "VendorItemTool") &&
                (Lower(it.name).find("pickaxe") != std::string::npos || HasKeyword(it.keywords, "OCF_CanMineOre") ||
                 HasKeyword(it.keywords, "WeapTypePickaxe"))) {
                fix(Col::weapon_pickaxe, 1.0f);
            }
        }
        if (it.kind == Kind::Weapon && it.enchanted) fix(Col::weapon_enchanted, 1.0f);
        if (it.kind == Kind::Ammo) {
            const bool bolt = IsBolt(it);
            fix(bolt ? Col::ammo_bolt : Col::ammo_arrow, 1.0f);
            m.grouped.push_back({ Col::ammo_damage, bolt ? kGroupBolt : kGroupArrow, it.damage, false, 0, 0 });
        }
        if (it.kind == Kind::Armour) {
            const Col sc = SlotColumn(it.slotMask);
            if (sc != Col::_Count) fix(sc, 1.0f);
            const Col wc = it.armourWeight == ArmourWeight::Heavy ? Col::armour_weight_heavy
                           : it.armourWeight == ArmourWeight::Light ? Col::armour_weight_light
                                                                    : Col::armour_weight_clothing;
            fix(wc, 1.0f);
            const auto g = static_cast<std::uint32_t>(Index(sc)) * 4u + static_cast<std::uint32_t>(it.armourWeight);
            if (it.armorRating > 0.0f) m.grouped.push_back({ Col::armour_rating, g, it.armorRating, false, 0, 0 });
            if (it.enchanted) fix(Col::armour_enchanted, 1.0f);
            if (HasKeyword(it.keywords, "Survival_ArmorWarm") || HasKeyword(it.keywords, "MAG_SurvivalArmorWarm")) {
                fix(Col::armour_warm, 1.0f);
            }
            if (HasKeyword(it.keywords, "Survival_ArmorCold") || HasKeyword(it.keywords, "MAG_SurvivalArmorCold")) {
                fix(Col::armour_cold, 1.0f);
            }
        }
        if (it.kind == Kind::SoulGem) {
            fix(Col::soulgem_capacity, std::clamp(static_cast<float>(it.soulCapacity) / 5.0f, 0.0f, 1.0f));
            fix(Col::soulgem_charge, std::clamp(static_cast<float>(it.soulContained) / 5.0f, 0.0f, 1.0f));
        }
        if (it.kind == Kind::Light && it.lightRadius > 0) {
            fix(Col::light_radius,
                std::min(1.0f, static_cast<float>(std::log1p(it.lightRadius) / std::log1p(1024.0))));
        }
        // 0.24.29: how far its unlock rows reach (core/LockReach.h). Direct
        // rows only (m.outcomes is one per row of it.effects); an unlock that
        // comes through a wrapper's payload leaves the reach unknown.
        Lock::ItemReach reach;
        for (std::size_t i = 0; i < m.outcomes.size() && i < it.effects.size(); ++i) {
            const auto& o = m.outcomes[i];
            if (!o.kept || (o.cls.col != Col::utility_unlock && o.cls.col2 != Col::utility_unlock)) continue;
            const auto e = it.effects[i].effect;
            if (e < effects.size()) reach.Add(Lock::RowReach(effects[e].name, effects[e].description));
        }
        m.unlockReach = reach.Value();
        m.costliest = CostliestColumn(it, m);
        return m;
    }

    Col CostliestColumn(const ItemRecord& item, const ItemMapping& m) noexcept
    {
        // The game's own per-effect cost (EffectRow::cost, the effect item's
        // cost the engine computed at load), as MagicItem::GetCostliestEffectItem
        // compares it; a tie to the earlier row, as the game's strict > does.
        Col best = Col::_Count;
        float bestCost = 0.0f;
        for (std::size_t i = 0; i < m.outcomes.size() && i < item.effects.size(); ++i) {
            const auto& o = m.outcomes[i];
            if (!o.kept || o.cls.col == Col::_Count) continue;
            if (o.cls.col == Col::self_harm || FamilyOf(o.cls.col) == Col::self_harm) continue;
            const float cost = item.effects[i].cost;
            if (!(cost > bestCost)) continue;
            best = o.cls.col;
            bestCost = cost;
        }
        return best;
    }

    namespace
    {
        /// 0.24.34: the totals and the rate per magicka of an item's vital
        /// restores (effects.csv total_restore_*, rate_per_magicka), as
        /// Populations::Add and Grade both read them. Slots: the player's
        /// health, magicka, stamina (the rows Grade puts on restore_*), then
        /// a heal for someone else (restore_health_other's rows).
        struct RestoreExtras
        {
            std::array<float, 4> total{};
            std::array<bool, 4> full{};
            float perMagicka = 0.0f;
        };
        constexpr std::array<Col, 4> kTotalCols{ Col::total_restore_health, Col::total_restore_magicka,
                                                 Col::total_restore_stamina, Col::total_restore_health_other };

        RestoreExtras Extras(const ItemMapping& m)
        {
            RestoreExtras x;
            const Eligibility eligible(m);
            const bool castable = m.kind == Kind::Spell || m.kind == Kind::Scroll;
            const bool costed = m.kind == Kind::Spell && m.magickaCost > 0.0f;
            bool healsOthers = false;
            for (const auto& r : m.rows) {
                for (const Col c : { r.col, r.col2 }) {
                    const int v = VitalIndex(c);
                    if (v < 0) continue;   // a restore; a regeneration has a rate, no amount to total
                    // As Grade: any kept heal that reaches others makes the item one.
                    if (castable && c == Col::restore_health && (r.delivery != kDeliverySelf || r.area > 0)) healsOthers = true;
                    if (!eligible(r, c)) continue;
                    // RouteVital, as Grade routes the row: the player's own
                    // restore, or a heal for someone else; magicka or stamina
                    // cast at someone else is its family only and restores
                    // nothing the totals or the rate per magicka read.
                    const VitalRoute route = RouteVital(c, r.delivery, castable);
                    if (route != VitalRoute::Player && route != VitalRoute::Other) continue;
                    if (costed && !r.fullRestore && r.raw > 0.0f) x.perMagicka = std::max(x.perMagicka, r.raw / m.magickaCost);
                    const auto s = static_cast<std::size_t>(route == VitalRoute::Other ? 3 : v);
                    if (r.fullRestore) x.full[s] = true;
                    else x.total[s] += r.total;
                }
            }
            // restore_health_other takes the player's heal too when it reaches
            // others (an area on a self spell), as Grade values it.
            if (healsOthers) {
                x.total[3] = std::max(x.total[3], x.total[0]);
                x.full[3] = x.full[3] || x.full[0];
            }
            else {
                x.total[3] = 0.0f;
                x.full[3] = false;
            }
            return x;
        }
    }

    // =========================================================================
    // Populations
    // =========================================================================
    std::uint32_t Populations::RowGroup(const KeptRow& r) noexcept
    {
        return r.timed ? kGroupTimed : 0u;
    }

    std::uint32_t Populations::GradeGroup(Col c, const KeptRow& r) const
    {
        const std::uint32_t g = RowGroup(r);
        return (g == kGroupTimed && Size(c, g) < minTimedGroup_) ? 0u : g;
    }

    std::vector<Populations::ColumnRaw> Populations::ColumnRaws(const ItemMapping& m)
    {
        // The best raw per (column, RowGroup), in column order, group 0 first.
        std::map<std::uint32_t, std::array<float, kColumnCount>> best;
        const Eligibility eligible(m);
        for (const auto& r : m.rows) {
            if (!r.graded || r.fullRestore || !(r.raw > 0.0f)) continue;
            auto& slot = best[RowGroup(r)];  // value-initialised: zeros
            for (const Col c : { r.col, r.col2 }) {
                if (!eligible(r, c)) continue;
                slot[Index(c)] = std::max(slot[Index(c)], r.raw);
            }
        }
        std::vector<ColumnRaw> out;
        for (std::size_t i = 0; i < kColumnCount; ++i) {
            for (const auto& [group, slot] : best) {
                if (slot[i] > 0.0f) out.push_back(ColumnRaw{ static_cast<Col>(i), group, slot[i] });
            }
        }
        return out;
    }

    void Populations::Add(const ItemMapping& m)
    {
        if (!m.inScope) return;
        for (const auto& v : ColumnRaws(m)) pops_[Key(v.col, v.group)].push_back(v.raw);
        for (const auto& g : m.grouped) {
            pops_[Key(g.col, g.group)].push_back(g.raw);
            if (g.fallback != 0) pops_[Key(g.col, g.fallback)].push_back(g.raw);
        }
        if (m.kind == Kind::Spell && m.magickaCost > 0.0f) pops_[Key(Col::magicka_cost, 0)].push_back(m.magickaCost);
        {
            const auto x = Extras(m);   // 0.24.34
            for (std::size_t s = 0; s < kTotalCols.size(); ++s) {
                if (!x.full[s] && x.total[s] > 0.0f) pops_[Key(kTotalCols[s], 0)].push_back(x.total[s]);
            }
            if (x.perMagicka > 0.0f) pops_[Key(Col::rate_per_magicka, 0)].push_back(x.perMagicka);
        }
        if (m.consumable) pops_[Key(Col::gold_value, static_cast<std::uint32_t>(m.kind))].push_back(static_cast<float>(m.value));
        finalized_ = false;
    }

    void Populations::Finalize()
    {
        for (auto& [k, v] : pops_) std::sort(v.begin(), v.end());
        finalized_ = true;
    }

    float Populations::Percentile(Col col, std::uint32_t group, float x) const
    {
        const auto it = pops_.find(Key(col, group));
        if (it == pops_.end() || it->second.empty()) return 1.0f;
        const auto& v = it->second;
        const auto n = static_cast<float>(std::upper_bound(v.begin(), v.end(), x) - v.begin());
        // An instance value below the whole population (a value no catalog
        // item has) still reads as present.
        return std::max(n, 1.0f) / static_cast<float>(v.size());
    }

    float Populations::Median(Col col, std::uint32_t group) const
    {
        const auto it = pops_.find(Key(col, group));
        if (it == pops_.end() || it->second.empty()) return 0.0f;
        const auto& v = it->second;
        const std::size_t n = v.size();
        return n % 2 ? v[n / 2] : 0.5f * (v[n / 2 - 1] + v[n / 2]);
    }

    std::size_t Populations::Size(Col col, std::uint32_t group) const
    {
        const auto it = pops_.find(Key(col, group));
        return it == pops_.end() ? 0 : it->second.size();
    }

    // =========================================================================
    // Grade
    // =========================================================================
    namespace
    {
        /// Index of the primary kept row (largest value; first on a tie), or -1.
        /// A row of unknown strength ranks at its presence value (before the
        /// kNeutralStrength factor): the neutral value says "strength unknown"
        /// for its column, not "a minor effect", so it must not hand the
        /// item's delivery, timing and school to a lesser row (LoreRim's Calm
        /// keeping timing_over_time, Warming Aura its school). For the same
        /// reason it stays a candidate even where a known row sets its column
        /// (it only loses the column's VALUE to that row).
        /// A side effect (self_harm*) is the primary row only when the item
        /// keeps nothing else: it is not what the item is for.
        int PrimaryRow(const std::vector<KeptRow>& rows, const Populations& pops)
        {
            const Eligibility eligible(rows);
            int best = -1;
            float bestV = -1.0f;
            for (const bool sideEffects : { false, true }) {
                for (std::size_t i = 0; i < rows.size(); ++i) {
                    const auto& r = rows[i];
                    if ((FamilyKey(r.col) == Col::self_harm) != sideEffects) continue;
                    if (!eligible.Visible(r, r.col)) continue;
                    const float v = r.unknown ? r.post / kNeutralStrength : RowValue(r, r.col, pops);
                    if (v > bestV) {
                        bestV = v;
                        best = static_cast<int>(i);
                    }
                }
                if (best >= 0) break;
            }
            return best;
        }

        /// The rows an item's delivery, timing, school, area, duration and
        /// hostility come from: its kept rows, or -- when it keeps none, all
        /// its rows firing only with a perk or on a target family (0.23.30) --
        /// those rows: they still say how the item is cast.
        const std::vector<KeptRow>& FactRows(const ItemMapping& m) noexcept
        {
            return m.rows.empty() ? m.factRows : m.rows;
        }
    }

    School PrimarySchool(const ItemMapping& m, const Populations& pops)
    {
        // effects.csv: school_* (and so school_fortified) is for magic items --
        // spells, scrolls, staves -- not enchanted weapons, armour or potions.
        const bool magic = m.kind == Kind::Spell || m.kind == Kind::Scroll ||
                           (m.kind == Kind::Weapon && Get(m.fixed, Col::kind_staff) > 0.0f);
        if (!magic) return School::None;
        const auto& facts = FactRows(m);
        const int p = PrimaryRow(facts, pops);
        return p >= 0 ? facts[static_cast<std::size_t>(p)].school : School::None;
    }

    Cap Grade(const ItemMapping& m, const Populations& pops, const Populations* grouped)
    {
        std::array<float, kColumnCount> val{};
        const Eligibility eligible(m);
        auto put = [&](Col c, float v) {
            if (c == Col::_Count) return;
            val[Index(c)] = std::max(val[Index(c)], v);
        };

        bool anyHostile = false;
        bool anyFullRestore = false;
        bool anyCureArchetype = false;
        std::uint32_t maxArea = 0;
        std::uint32_t maxDur = 0;
        bool longLasting = false;
        bool healsOthers = false;
        float othersHeal = 0.0f;
        float othersRegen = 0.0f;
        bool anySummon = false;
        bool slowHeal = false;   // 0.24.33: heal_slow
        bool fastHeal = false;   // 0.24.34: a heal row under kSlowHealSec (the item's fastest heal decides)
        // Only a spell or a scroll is cast where its delivery says, as the
        // overshoot reads it (MapItem): a potion lands on the drinker whatever
        // its effect record says.
        const bool castable = m.kind == Kind::Spell || m.kind == Kind::Scroll;
        for (const auto& r : m.rows) {
            for (const Col c : { r.col, r.col2 }) {
                // Any kept heal that reaches others, visible or not: Breath of
                // Life's visible row heals the caster and a hidden twin with
                // an area heals the allies around.
                // A potion never does (0.24.34, the user: potions are only for the
                // player character): it lands on the drinker whatever its
                // effect record's delivery or area says.
                if (castable && c == Col::restore_health && (r.delivery != kDeliverySelf || r.area > 0)) healsOthers = true;
                if (!eligible(r, c)) continue;
                if (c == Col::restore_health || c == Col::regen_health) {
                    if (r.duration >= kSlowHealSec) slowHeal = true;
                    else fastHeal = true;
                }
                const float v = RowValue(r, c, pops);
                // 0.24.31: a restore or regeneration cast at someone else (touch,
                // aimed, at an actor or a location) does not restore the player,
                // so it does not take the player's vital columns, whose weights
                // the player's own wounds drive (health_deficit x restore_health
                // 4.19 in the bootstrap): Healing Aura on Target ranked first for
                // 90 s while the player was at 1-20% health (2026-11-14). Its
                // family (restore, regen) keeps the value -- what kind of item it
                // is -- and a heal's goes to restore_health_other below.
                const VitalRoute route = RouteVital(c, r.delivery, castable);
                if (route == VitalRoute::Other || route == VitalRoute::FamilyOnly) {
                    put(FamilyOf(c), v);
                    if (c == Col::restore_health) othersHeal = std::max(othersHeal, v);
                    if (c == Col::regen_health) othersRegen = std::max(othersRegen, v);
                    continue;
                }
                put(c, v);
            }
            for (const Col c : { r.col, r.col2 }) {
                if (c != Col::_Count && (c == Col::summon || FamilyOf(c) == Col::summon)) anySummon = true;
            }
            anyFullRestore = anyFullRestore || r.fullRestore;
            if (FamilyKey(r.col) == Col::cure && r.cureByArchetype) anyCureArchetype = true;
        }
        const auto& facts = FactRows(m);
        for (const auto& r : facts) {
            anyHostile = anyHostile || r.hostile;
            maxArea = std::max(maxArea, r.area);
            maxDur = std::max(maxDur, r.duration);
            if (r.duration >= kDurationSentinel) longLasting = true;
        }
        // restore_health_other: a conjunctive column, valued as restore_health.
        if (healsOthers) put(Col::restore_health_other, std::max(val[Index(Col::restore_health)], othersHeal));
        // A health regeneration cast at someone else heals them too, so it is a
        // heal for others -- unless it rides a summon (Dead Thrall: the
        // thrall's own regeneration, not a heal the player casts).
        if (othersRegen > 0.0f && !anySummon) put(Col::restore_health_other, othersRegen);
        // Families: max over their specifics.
        for (std::size_t i = 0; i < kColumnCount; ++i) {
            if (val[i] <= 0.0f) continue;
            const Col fam = FamilyOf(static_cast<Col>(i));
            if (fam != Col::_Count) val[Index(fam)] = std::max(val[Index(fam)], val[i]);
        }

        const int primary = PrimaryRow(facts, pops);
        if (primary >= 0) {
            const auto& p = facts[static_cast<std::size_t>(primary)];
            switch (p.delivery) {
                case kDeliverySelf: put(Col::delivery_self, 1.0f); break;
                case kDeliveryTouch: put(Col::delivery_touch, 1.0f); break;
                case kDeliveryAimed:
                case kDeliveryTargetActor: put(Col::delivery_aimed, 1.0f); break;
                case kDeliveryTargetLocation: put(Col::delivery_target_location, 1.0f); break;
                default: break;
            }
            if (m.constantItem) put(Col::timing_constant, 1.0f);
            else if (p.duration > 0) put(Col::timing_over_time, 1.0f);
            else put(Col::timing_instant, 1.0f);
            if (m.kind == Kind::Spell || m.kind == Kind::Scroll ||
                (m.kind == Kind::Weapon && Get(m.fixed, Col::kind_staff) > 0.0f)) {
                switch (p.school) {
                    case School::Alteration: put(Col::school_alteration, 1.0f); break;
                    case School::Conjuration: put(Col::school_conjuration, 1.0f); break;
                    case School::Destruction: put(Col::school_destruction, 1.0f); break;
                    case School::Illusion: put(Col::school_illusion, 1.0f); break;
                    case School::Restoration: put(Col::school_restoration, 1.0f); break;
                    default: break;
                }
            }
        }
        if (!facts.empty()) {
            if (maxArea > 0) put(Col::area, std::min(1.0f, static_cast<float>(std::log1p(maxArea) / std::log1p(1000.0))));
            if (anyHostile) put(Col::hostile, 1.0f);
            if (maxDur > 0) put(Col::duration, DurationFactor(maxDur));
            if (longLasting) put(Col::long_lasting, 1.0f);
        }
        if (!m.rows.empty()) {
            if (anyFullRestore) put(Col::full_restore, 1.0f);
            // A slow heal: every heal row runs kSlowHealSec or longer (0.24.34:
            // the fastest decides, so a quick heal with a long regeneration
            // rider is not one). A constant item heals nobody when used, and a
            // concentration spell's 1 s rows are recast every second.
            if (slowHeal && !fastHeal && !m.constantItem && Get(m.fixed, Col::concentration) <= 0.0f) put(Col::heal_slow, 1.0f);
            if (val[Index(Col::cure)] > 0.0f && anyCureArchetype) put(Col::cure_instant, 1.0f);
        }

        for (const auto& f : m.fixed) put(f.col, f.v);
        const Populations& gp = grouped ? *grouped : pops;
        for (const auto& g : m.grouped) {
            // A sub-type too small to grade on its own: its vanilla type's population.
            const std::uint32_t grp = (g.hasFallback && gp.Size(g.col, g.group) < kMinSubtypeGroup) ? g.fallback : g.group;
            if (g.ratioToMedian) {
                const float med = gp.Median(g.col, grp);
                if (med > 0.0f && g.raw > 0.0f) {
                    float r = g.raw / med;
                    if (g.hi > 0.0f) r = std::clamp(r, g.lo, g.hi);
                    put(g.col, r);
                }
            }
            else if (g.raw > 0.0f) {
                put(g.col, gp.Percentile(g.col, grp, g.raw));
            }
        }
        if (m.kind == Kind::Spell && m.magickaCost > 0.0f) {
            put(Col::magicka_cost, pops.Percentile(Col::magicka_cost, 0, m.magickaCost));
        }
        {
            // 0.24.34: the vital restores' totals and the rate per magicka.
            const auto x = Extras(m);
            for (std::size_t s = 0; s < kTotalCols.size(); ++s) {
                if (x.full[s]) put(kTotalCols[s], 1.0f);
                else if (x.total[s] > 0.0f) put(kTotalCols[s], pops.Percentile(kTotalCols[s], 0, x.total[s]));
            }
            if (x.perMagicka > 0.0f) put(Col::rate_per_magicka, pops.Percentile(Col::rate_per_magicka, 0, x.perMagicka));
            // A health regeneration cast at someone else is a heal for others
            // (restore_health_other, above) with no amount to total -- its
            // magnitude is a rate of the target's regeneration -- so its total
            // column takes the value restore_health_other gives it, and it
            // meets total_restore_health_other x downtime as a restore-based
            // heal for others does.
            if (othersRegen > 0.0f && !anySummon) put(Col::total_restore_health_other, othersRegen);
        }
        if (m.consumable) {
            put(Col::gold_value, pops.Percentile(Col::gold_value, static_cast<std::uint32_t>(m.kind),
                                                 static_cast<float>(m.value)));
        }

        Cap cap;
        for (std::size_t i = 0; i < kColumnCount; ++i) {
            if (val[i] > 0.0f) cap.push_back(Value{ static_cast<Col>(i), val[i] });
        }
        return cap;
    }

    Populations HeldPopulations(const std::vector<const ItemMapping*>& held)
    {
        Populations pops;
        pops.SetMinTimedGroup(1);
        for (const auto* m : held) {
            if (m) pops.Add(*m);
        }
        pops.Finalize();
        return pops;
    }

    std::vector<PerkValue> GradePerkRows(const ItemMapping& m, const Populations& pops)
    {
        std::vector<PerkValue> out;
        for (const auto& pr : m.perkRows) {
            for (const Col c : { pr.row.col, pr.row.col2 }) {
                if (c == Col::_Count) continue;
                const float v = RowValue(pr.row, c, pops);
                if (!(v > 0.0f)) continue;
                // 0.24.31: as Grade -- a perk's restore cast at someone else
                // does not take the player's vital column.
                const VitalRoute route = RouteVital(c, pr.row.delivery, m.kind == Kind::Spell || m.kind == Kind::Scroll);
                if (route == VitalRoute::Other || route == VitalRoute::FamilyOnly) {
                    out.push_back(PerkValue{ pr.perks, FamilyOf(c), v });
                    if (c == Col::restore_health) out.push_back(PerkValue{ pr.perks, Col::restore_health_other, v });
                    continue;
                }
                out.push_back(PerkValue{ pr.perks, c, v });
            }
        }
        return out;
    }

    bool PerksMet(const std::vector<std::vector<std::uint32_t>>& perks, const std::function<bool(std::uint32_t)>& hasPerk)
    {
        for (const auto& clause : perks) {
            const bool any = std::any_of(clause.begin(), clause.end(),
                                         [&](std::uint32_t id) { return id != 0 && hasPerk && hasPerk(id); });
            if (!any) return false;
        }
        return true;
    }

    Cap WithPerks(const Cap& cap, const std::vector<PerkValue>& rows, const std::function<bool(std::uint32_t)>& hasPerk)
    {
        if (rows.empty()) return cap;
        std::array<float, kColumnCount> val{};
        for (const auto& v : cap) val[Index(v.col)] = v.v;
        bool changed = false;
        for (const auto& r : rows) {
            if (r.col == Col::_Count || !PerksMet(r.perks, hasPerk)) continue;
            for (const Col c : { r.col, FamilyOf(r.col) }) {
                if (c == Col::_Count || !(r.v > val[Index(c)])) continue;
                val[Index(c)] = r.v;
                changed = true;
            }
        }
        if (!changed) return cap;
        Cap out;
        for (std::size_t i = 0; i < kColumnCount; ++i) {
            if (val[i] > 0.0f) out.push_back(Value{ static_cast<Col>(i), val[i] });
        }
        return out;
    }

    BuildResult BuildCaps(const std::vector<ItemRecord>& items, const EffectTable& effects,
                          const OverrideTable* overrides)
    {
        BuildResult out;
        out.classes = ClassifyAll(effects, overrides);
        ResolveZeroMagnitudes(items, effects, out.classes);
        out.mappings.reserve(items.size());
        for (const auto& it : items) {
            out.mappings.push_back(MapItem(it, effects, out.classes));
            const auto& m = out.mappings.back();
            if (m.inScope) {
                out.pops.Add(m);
                out.tally += m.tally;
            }
        }
        out.pops.Finalize();
        out.caps.resize(out.mappings.size());
        for (std::size_t i = 0; i < out.mappings.size(); ++i) {
            if (out.mappings[i].inScope) out.caps[i] = Grade(out.mappings[i], out.pops);
        }
        return out;
    }
}
