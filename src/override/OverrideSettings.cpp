#include "OverrideConfig.h"
#include "IniLoad.h"
#include "core/HardGates.h"   // 0.24.56: AllyHealReach

namespace Huginn::Override
{
    void Settings::LoadFromIni(const CSimpleIniA& ini)
    {
        // Helper lambda for reading float values with defaults
        auto readFloat = [&ini](const char* section, const char* key, float defaultVal) -> float {
            return static_cast<float>(ini.GetDoubleValue(section, key, defaultVal));
        };

        // Helper lambda for reading bool values with defaults
        auto readBool = [&ini](const char* section, const char* key, bool defaultVal) -> bool {
            return ini.GetBoolValue(section, key, defaultVal);
        };

        // =============================================================================
        // [Overrides] section
        // =============================================================================

        const char* section = "Overrides";

        // Critical Health
        criticalHealthThreshold = readFloat(section, "fCriticalHealthThreshold", Defaults::CRITICAL_HEALTH_THRESHOLD);
        criticalHealthHysteresis = readFloat(section, "fCriticalHealthHysteresis", Defaults::CRITICAL_HEALTH_HYSTERESIS);

        // Weapon Charge
        weaponChargeThreshold = readFloat(section, "fWeaponChargeThreshold", Defaults::WEAPON_CHARGE_THRESHOLD);
        weaponChargeHysteresis = readFloat(section, "fWeaponChargeHysteresis", Defaults::WEAPON_CHARGE_HYSTERESIS);

        // Low Ammo
        lowAmmoThreshold = readFloat(section, "fLowAmmoThreshold", Defaults::LOW_AMMO_THRESHOLD);
        lowAmmoHysteresis = readFloat(section, "fLowAmmoHysteresis", Defaults::LOW_AMMO_HYSTERESIS);
        enableLowAmmo = readBool(section, "bEnableLowAmmo", Defaults::ENABLE_LOW_AMMO);

        // Critical Magicka
        criticalMagickaThreshold = readFloat(section, "fCriticalMagickaThreshold", Defaults::CRITICAL_MAGICKA_THRESHOLD);
        criticalMagickaHysteresis = readFloat(section, "fCriticalMagickaHysteresis", Defaults::CRITICAL_MAGICKA_HYSTERESIS);
        enableCriticalMagicka = readBool(section, "bEnableCriticalMagicka", Defaults::ENABLE_CRITICAL_MAGICKA);

        // Critical Stamina
        criticalStaminaThreshold = readFloat(section, "fCriticalStaminaThreshold", Defaults::CRITICAL_STAMINA_THRESHOLD);
        criticalStaminaHysteresis = readFloat(section, "fCriticalStaminaHysteresis", Defaults::CRITICAL_STAMINA_HYSTERESIS);
        enableCriticalStamina = readBool(section, "bEnableCriticalStamina", Defaults::ENABLE_CRITICAL_STAMINA);

        // Anti-flicker
        minOverrideDurationMs = readFloat(section, "fMinOverrideDurationMs", Defaults::MIN_OVERRIDE_DURATION_MS);

        // Potion selection
        allowImpurePotions = readBool(section, "bAllowImpurePotions", Defaults::ALLOW_IMPURE_POTIONS);

        // Spell fallback (no potion -> best self-cast restore spell affordable now)
        healthSpellFallback = readBool(section, "bHealthSpellFallback", Defaults::HEALTH_SPELL_FALLBACK);
        magickaSpellFallback = readBool(section, "bMagickaSpellFallback", Defaults::MAGICKA_SPELL_FALLBACK);
        staminaSpellFallback = readBool(section, "bStaminaSpellFallback", Defaults::STAMINA_SPELL_FALLBACK);
        logger::info("[OverrideSettings] Spell fallback: health={} magicka={} stamina={}"sv,
            healthSpellFallback, magickaSpellFallback, staminaSpellFallback);

        // Emergency placement (pinned to the configured slot vs marked in place)
        pinHealthToSlot = readBool(section, "bPinHealthToSlot", Defaults::PIN_HEALTH_TO_SLOT);
        pinMagickaToSlot = readBool(section, "bPinMagickaToSlot", Defaults::PIN_MAGICKA_TO_SLOT);
        pinStaminaToSlot = readBool(section, "bPinStaminaToSlot", Defaults::PIN_STAMINA_TO_SLOT);
        logger::info("[OverrideSettings] Pinned to slot: health={} magicka={} stamina={}"sv,
            pinHealthToSlot, pinMagickaToSlot, pinStaminaToSlot);

        // Enable flags
        enableCriticalHealth = readBool(section, "bEnableCriticalHealth", Defaults::ENABLE_CRITICAL_HEALTH);
        enableDrowning = readBool(section, "bEnableDrowning", Defaults::ENABLE_DROWNING);
        enableWeaponCharge = readBool(section, "bEnableWeaponCharge", Defaults::ENABLE_WEAPON_CHARGE);
        enablePoisoned = readBool(section, "bEnablePoisoned", Defaults::ENABLE_POISONED);

        // Critical Ally Health (0.24.35)
        enableCriticalAllyHealth = readBool(section, "bEnableCriticalAllyHealth", Defaults::ENABLE_CRITICAL_ALLY_HEALTH);
        criticalAllyHealthThreshold = readFloat(section, "fCriticalAllyHealthThreshold", Defaults::CRITICAL_ALLY_HEALTH_THRESHOLD);
        criticalAllyHealthHysteresis = readFloat(section, "fCriticalAllyHealthHysteresis", Defaults::CRITICAL_ALLY_HEALTH_HYSTERESIS);
        criticalAllyHealthMaxDistance = readFloat(section, "fCriticalAllyHealthMaxDistance", Defaults::CRITICAL_ALLY_HEALTH_MAX_DISTANCE);
        // 0.24.56: the heal gate reads this reach too (no_ally_aimed's pass), so
        // 0 or below -- which would shut the override and the gate for good --
        // reads the default. bEnableCriticalAllyHealth turns the override off.
        if (const float reach = Core::Gate::AllyHealReach(criticalAllyHealthMaxDistance,
                Defaults::CRITICAL_ALLY_HEALTH_MAX_DISTANCE);
            reach != criticalAllyHealthMaxDistance) {
            logger::warn("[OverrideSettings] fCriticalAllyHealthMaxDistance={} is not a positive distance: {:.0f} used"sv,
                criticalAllyHealthMaxDistance, reach);
            criticalAllyHealthMaxDistance = reach;
        }
        logger::info("[OverrideSettings] Critical Ally Health: threshold={:.0f}%, hysteresis={:.0f}%, max distance={:.0f}, enabled={}"sv,
            criticalAllyHealthThreshold * 100.0f, criticalAllyHealthHysteresis * 100.0f, criticalAllyHealthMaxDistance,
            enableCriticalAllyHealth);

        // Log loaded values
        logger::info("[OverrideSettings] Critical Health: threshold={:.0f}%, hysteresis={:.0f}%, enabled={}"sv,
            criticalHealthThreshold * 100.0f,
            criticalHealthHysteresis * 100.0f,
            enableCriticalHealth);

        logger::info("[OverrideSettings] Weapon Charge: threshold={:.0f}%, hysteresis={:.0f}%, enabled={}"sv,
            weaponChargeThreshold * 100.0f,
            weaponChargeHysteresis * 100.0f,
            enableWeaponCharge);

        logger::info("[OverrideSettings] Drowning: enabled={}"sv, enableDrowning);
        logger::info("[OverrideSettings] Poisoned (cure): enabled={}"sv, enablePoisoned);

        logger::info("[OverrideSettings] Low Ammo: threshold={:.0f}, hysteresis={:.0f}, enabled={}"sv,
            lowAmmoThreshold, lowAmmoHysteresis, enableLowAmmo);

        logger::info("[OverrideSettings] Critical Magicka: threshold={:.0f}%, hysteresis={:.0f}%, enabled={}"sv,
            criticalMagickaThreshold * 100.0f, criticalMagickaHysteresis * 100.0f, enableCriticalMagicka);

        logger::info("[OverrideSettings] Critical Stamina: threshold={:.0f}%, hysteresis={:.0f}%, enabled={}"sv,
            criticalStaminaThreshold * 100.0f, criticalStaminaHysteresis * 100.0f, enableCriticalStamina);

        logger::info("[OverrideSettings] Anti-flicker duration: {:.0f}ms"sv, minOverrideDurationMs);

        logger::info("[OverrideSettings] Allow impure potions: {}"sv, allowImpurePotions);
    }

}  // namespace Huginn::Override
