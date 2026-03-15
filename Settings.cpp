// Settings.cpp
#include "Settings.h"
#include "pch.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    constexpr const char* kMainConfigFile = ".\\Data\\SKSE\\Plugins\\RegenOverhaul.ini";

    constexpr const char* kOverrideDir = ".\\Data\\SKSE\\Plugins\\RegenOverhaulCustomINI";

    // Sections
    constexpr const char* kSectionDebug = "Debug";
    constexpr const char* kSectionGlobalModifiers = "Global.Modifiers";
    constexpr const char* kSectionHitSuppression = "Combat.HitSuppression";

    constexpr const char* kSectionPlayerFeatures = "Player.Features";
    constexpr const char* kSectionPlayerOffsets = "Player.Offsets";
    constexpr const char* kSectionPlayerPenalties = "Player.Penalties";

    constexpr const char* kSectionNPCFeatures = "NPC.Features";
    constexpr const char* kSectionNPCOffsets = "NPC.Offsets";
    constexpr const char* kSectionNPCPenalties = "NPC.Penalties";

    constexpr const char* kSectionCarryWeight = "CarryWeight.RegenScaling";



    inline bool HasKey(const char* file, const char* section, const char* key)
    {
        char buf[256]{};
        constexpr std::string_view kSentinel = "__RA__MISSING_KEY__";

        const DWORD n = GetPrivateProfileStringA(section, key, kSentinel.data(), buf, (DWORD)sizeof(buf), file);
        return n != 0 && std::string_view(buf) != kSentinel;
    }

    inline bool ReadBoolFile(const char* file, const char* section, const char* key, bool defaultValue)
    {
        char buf[64]{};
        const char* def = defaultValue ? "1" : "0";

        const DWORD n = GetPrivateProfileStringA(section, key, def, buf, (DWORD)sizeof(buf), file);
        if (n == 0) {
            return defaultValue;
        }

        if (_stricmp(buf, "true") == 0) {
            return true;
        }
        if (_stricmp(buf, "false") == 0) {
            return false;
        }

        char* end = nullptr;
        const long v = std::strtol(buf, &end, 10);
        if (end == buf) {
            return defaultValue;
        }

        return v != 0;
    }

    inline float ReadFloatFile(const char* file, const char* section, const char* key, float defaultValue)
    {
        char buf[64]{};
        std::string def = std::to_string(defaultValue);

        const DWORD n = GetPrivateProfileStringA(section, key, def.c_str(), buf, (DWORD)sizeof(buf), file);
        if (n == 0) {
            return defaultValue;
        }

        char* end = nullptr;
        const float v = std::strtof(buf, &end);
        if (end == buf) {
            return defaultValue;
        }

        return v;
    }

    inline bool FloatDifferent(float a, float b)
    {
        return std::fabs(a - b) > 1e-6f;
    }

    inline std::vector<std::string> BuildOverrideFileList()
    {
        std::vector<std::string> out;

        std::error_code ec;
        const std::filesystem::path dir{ kOverrideDir };
        if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) {
            return out;
        }

        for (const auto& it : std::filesystem::directory_iterator(dir, ec)) {
            if (ec) {
                break;
            }

            if (!it.is_regular_file(ec)) {
                continue;
            }

            const auto p = it.path();

            auto ext = p.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                [](unsigned char c) { return (char)std::tolower(c); });

            if (ext != ".ini") {
                continue;
            }

            out.push_back(p.string());
        }

        std::sort(out.begin(), out.end());
        return out;
    }

    struct OverrideResultBool
    {
        bool value{ false };
        std::string sourceFile{};  
        bool overridden{ false };
    };

    struct OverrideResultFloat
    {
        float value{ 0.0f };
        std::string sourceFile{};  
        bool overridden{ false };
    };

    inline OverrideResultBool ReadBoolMergedWithSource(
        const char* section,
        const char* key,
        bool defaultValue,
        const std::vector<std::string>& overrideFiles)
    {
        OverrideResultBool out{};
        out.value = ReadBoolFile(kMainConfigFile, section, key, defaultValue);

        for (const auto& f : overrideFiles) {
            if (HasKey(f.c_str(), section, key)) {
                out.value = ReadBoolFile(f.c_str(), section, key, out.value);
                out.sourceFile = f;
                out.overridden = true;
            }
        }

        return out;
    }

    inline OverrideResultFloat ReadFloatMergedWithSource(
        const char* section,
        const char* key,
        float defaultValue,
        const std::vector<std::string>& overrideFiles)
    {
        OverrideResultFloat out{};
        out.value = ReadFloatFile(kMainConfigFile, section, key, defaultValue);

        for (const auto& f : overrideFiles) {
            if (HasKey(f.c_str(), section, key)) {
                out.value = ReadFloatFile(f.c_str(), section, key, out.value);
                out.sourceFile = f;
                out.overridden = true;
            }
        }

        return out;
    }

    struct OverrideAuditEntry
    {
        std::string section;
        std::string key;
        std::string oldValue;
        std::string newValue;
        std::string sourceFile;
    };

    inline std::string BoolToStr(bool v)
    {
        return v ? "1" : "0";
    }

    inline std::string FloatToStr(float v)
    {
        return std::to_string(v);
    }

    inline void MaybeAuditBool(
        std::vector<OverrideAuditEntry>& audit,
        bool debugEnabled,
        const char* section,
        const char* key,
        bool oldVal,
        bool newVal,
        const OverrideResultBool& src)
    {
        if (!debugEnabled) {
            return;
        }

        if (!src.overridden) {
            return;
        }

        if (oldVal == newVal) {
            return;
        }

        OverrideAuditEntry e{};
        e.section = section;
        e.key = key;
        e.oldValue = BoolToStr(oldVal);
        e.newValue = BoolToStr(newVal);
        e.sourceFile = src.sourceFile.empty() ? kMainConfigFile : src.sourceFile;
        audit.emplace_back(std::move(e));
    }

    inline void MaybeAuditFloat(
        std::vector<OverrideAuditEntry>& audit,
        bool debugEnabled,
        const char* section,
        const char* key,
        float oldVal,
        float newVal,
        const OverrideResultFloat& src)
    {
        if (!debugEnabled) {
            return;
        }

        if (!src.overridden) {
            return;
        }

        if (!FloatDifferent(oldVal, newVal)) {
            return;
        }

        OverrideAuditEntry e{};
        e.section = section;
        e.key = key;
        e.oldValue = FloatToStr(oldVal);
        e.newValue = FloatToStr(newVal);
        e.sourceFile = src.sourceFile.empty() ? kMainConfigFile : src.sourceFile;
        audit.emplace_back(std::move(e));
    }

    bool g_enableDebugLogging = false;

    // Global modifiers
    bool g_allowMagickaRateMult = true;
    bool g_allowStaminaRateMult = true;
    bool g_allowHealthRateMult = true;

    bool g_applyCombatMagickaRegenMult_global = true;
    bool g_applyCombatStaminaRegenMult_global = true;
    bool g_applyCombatHealthRegenMult_global = true;
    bool g_applyCombatHealthRegenMultiplyAV_global = true;

    // Player features
    bool g_enableFixedMagickaRegen_player = false;
    bool g_enableFixedStaminaRegen_player = false;
    bool g_enableFixedHealthRegen_player = false;

    // NPC features
    bool g_enableFixedMagickaRegen_npc = false;
    bool g_enableFixedStaminaRegen_npc = false;
    bool g_enableFixedHealthRegen_npc = false;

    // Player offsets
    float g_magickaRateOffset_player = 0.0f;
    float g_magickaRateMultOffset_player = 0.0f;
    float g_staminaRateOffset_player = 0.0f;
    float g_staminaRateMultOffset_player = 0.0f;
    float g_healthRateOffset_player = 0.0f;
    float g_healthRateMultOffset_player = 0.0f;

    // NPC offsets
    float g_magickaRateOffset_npc = 0.0f;
    float g_magickaRateMultOffset_npc = 0.0f;
    float g_staminaRateOffset_npc = 0.0f;
    float g_staminaRateMultOffset_npc = 0.0f;
    float g_healthRateOffset_npc = 0.0f;
    float g_healthRateMultOffset_npc = 0.0f;

    // Player penalties
    bool g_enableCombatMagickaPenalty_player = true;
    bool g_enableCombatStaminaPenalty_player = true;

    // Player health penalties: default GameSetting OFF, MultiplyAV ON
    bool g_enableCombatHealthPenalty_GameSetting_player = false;
    bool g_enableCombatHealthPenalty_MultiplyAV_player = true;

    // NPC penalties (vanilla like default: off)
    bool g_enableCombatMagickaPenalty_npc = false;
    bool g_enableCombatStaminaPenalty_npc = false;
    bool g_enableCombatHealthPenalty_GameSetting_npc = false;
    bool g_enableCombatHealthPenalty_MultiplyAV_npc = false;

    // Cached override logging data (printed after ApplyLogLevel() in main)
    std::vector<std::string> g_overrideFilesCached{};
    std::vector<OverrideAuditEntry> g_overrideAuditCached{};

    // NPC custom combat regen multipliers (default neutral)
    bool  g_enableCustomCombatRegenMultipliers_npc = false;
    float g_customCombatMagickaRegenRateMult_npc = 1.0f;
    float g_customCombatStaminaRegenRateMult_npc = 1.0f;
    float g_customCombatHealthRegenRateMult_npc = 1.0f;

    // Hit suppression defaults
    bool  g_hitSupp_enable = false;
    bool g_hitSupp_onlyInCombat_player = true;
    bool g_hitSupp_onlyInCombat_npc = true;

    bool  g_hitSupp_affectPlayer = true;
    bool  g_hitSupp_affectNPCs = true;

    bool g_hitSupp_affectHealth_player = true;
    bool g_hitSupp_affectMagicka_player = true;
    bool g_hitSupp_affectStamina_player = true;

    bool g_hitSupp_affectHealth_npc = true;
    bool g_hitSupp_affectMagicka_npc = true;
    bool g_hitSupp_affectStamina_npc = true;

    // Player
    float g_hitSupp_dur_health_player = 2.0f;
    float g_hitSupp_dur_magicka_player = 1.0f;
    float g_hitSupp_dur_stamina_player = 0.5f;

    // NPC
    float g_hitSupp_dur_health_npc = 1.2f;
    float g_hitSupp_dur_magicka_npc = 0.8f;
    float g_hitSupp_dur_stamina_npc = 0.4f;

    float g_hitSupp_mult_player = 0.0f;
    float g_hitSupp_mult_npc = 0.3f;

    bool g_hitSupp_meleeOnly_player = false;
    bool g_hitSupp_meleeOnly_npc = false;

    // Carry weight penalty defaults
    bool  g_cw_enable = false;

    bool  g_cw_affectPlayer = true;
    bool  g_cw_affectNPCs = false;

    bool  g_cw_affectHealth = false;
    bool  g_cw_affectMagicka = true;
    bool  g_cw_affectStamina = true;

    float g_cw_startRatio = 0.50f;
    float g_cw_fullRatio = 1.00f;
    float g_cw_multAtFull = 0.75f;

    float g_cw_overencumberedMult = 0.40f;
    float g_cw_combatMult = 1.00f;  

    inline bool IsPlayer(Settings::ActorType type)
    {
        return type == Settings::ActorType::Player;
    }
}

namespace Settings
{
    void Load()
    {
        const auto overrideFiles = BuildOverrideFileList();
        g_overrideFilesCached = overrideFiles;

        {
            const auto r = ReadBoolMergedWithSource(kSectionDebug, "EnableDebugLogging", g_enableDebugLogging, overrideFiles);
            g_enableDebugLogging = r.value;
        }

        std::vector<OverrideAuditEntry> audit;
        audit.reserve(64);

        // Global modifiers
        {
            const bool oldVal = g_allowMagickaRateMult;
            const auto r = ReadBoolMergedWithSource(kSectionGlobalModifiers, "AllowMagickaRateMult", g_allowMagickaRateMult, overrideFiles);
            g_allowMagickaRateMult = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionGlobalModifiers, "AllowMagickaRateMult", oldVal, g_allowMagickaRateMult, r);
        }
        {
            const bool oldVal = g_allowStaminaRateMult;
            const auto r = ReadBoolMergedWithSource(kSectionGlobalModifiers, "AllowStaminaRateMult", g_allowStaminaRateMult, overrideFiles);
            g_allowStaminaRateMult = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionGlobalModifiers, "AllowStaminaRateMult", oldVal, g_allowStaminaRateMult, r);
        }
        {
            const bool oldVal = g_allowHealthRateMult;
            const auto r = ReadBoolMergedWithSource(kSectionGlobalModifiers, "AllowHealthRateMult", g_allowHealthRateMult, overrideFiles);
            g_allowHealthRateMult = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionGlobalModifiers, "AllowHealthRateMult", oldVal, g_allowHealthRateMult, r);
        }

        {
            const bool oldVal = g_applyCombatMagickaRegenMult_global;
            const auto r = ReadBoolMergedWithSource(kSectionGlobalModifiers, "ApplyCombatMagickaRegenMult", g_applyCombatMagickaRegenMult_global, overrideFiles);
            g_applyCombatMagickaRegenMult_global = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionGlobalModifiers, "ApplyCombatMagickaRegenMult", oldVal, g_applyCombatMagickaRegenMult_global, r);
        }
        {
            const bool oldVal = g_applyCombatStaminaRegenMult_global;
            const auto r = ReadBoolMergedWithSource(kSectionGlobalModifiers, "ApplyCombatStaminaRegenMult", g_applyCombatStaminaRegenMult_global, overrideFiles);
            g_applyCombatStaminaRegenMult_global = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionGlobalModifiers, "ApplyCombatStaminaRegenMult", oldVal, g_applyCombatStaminaRegenMult_global, r);
        }
        {
            const bool oldVal = g_applyCombatHealthRegenMult_global;
            const auto r = ReadBoolMergedWithSource(kSectionGlobalModifiers, "ApplyCombatHealthRegenMult", g_applyCombatHealthRegenMult_global, overrideFiles);
            g_applyCombatHealthRegenMult_global = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionGlobalModifiers, "ApplyCombatHealthRegenMult", oldVal, g_applyCombatHealthRegenMult_global, r);
        }
        {
            const bool oldVal = g_applyCombatHealthRegenMultiplyAV_global;
            const auto r = ReadBoolMergedWithSource(kSectionGlobalModifiers, "ApplyCombatHealthRegenMultiplyAV", g_applyCombatHealthRegenMultiplyAV_global, overrideFiles);
            g_applyCombatHealthRegenMultiplyAV_global = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionGlobalModifiers, "ApplyCombatHealthRegenMultiplyAV", oldVal, g_applyCombatHealthRegenMultiplyAV_global, r);
        }

        // Player features
        {
            const bool oldVal = g_enableFixedMagickaRegen_player;
            const auto r = ReadBoolMergedWithSource(kSectionPlayerFeatures, "EnableFixedMagickaRegen", g_enableFixedMagickaRegen_player, overrideFiles);
            g_enableFixedMagickaRegen_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionPlayerFeatures, "EnableFixedMagickaRegen", oldVal, g_enableFixedMagickaRegen_player, r);
        }
        {
            const bool oldVal = g_enableFixedStaminaRegen_player;
            const auto r = ReadBoolMergedWithSource(kSectionPlayerFeatures, "EnableFixedStaminaRegen", g_enableFixedStaminaRegen_player, overrideFiles);
            g_enableFixedStaminaRegen_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionPlayerFeatures, "EnableFixedStaminaRegen", oldVal, g_enableFixedStaminaRegen_player, r);
        }
        {
            const bool oldVal = g_enableFixedHealthRegen_player;
            const auto r = ReadBoolMergedWithSource(kSectionPlayerFeatures, "EnableFixedHealthRegen", g_enableFixedHealthRegen_player, overrideFiles);
            g_enableFixedHealthRegen_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionPlayerFeatures, "EnableFixedHealthRegen", oldVal, g_enableFixedHealthRegen_player, r);
        }

        // NPC features
        {
            const bool oldVal = g_enableFixedMagickaRegen_npc;
            const auto r = ReadBoolMergedWithSource(kSectionNPCFeatures, "EnableFixedMagickaRegen", g_enableFixedMagickaRegen_npc, overrideFiles);
            g_enableFixedMagickaRegen_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionNPCFeatures, "EnableFixedMagickaRegen", oldVal, g_enableFixedMagickaRegen_npc, r);
        }
        {
            const bool oldVal = g_enableFixedStaminaRegen_npc;
            const auto r = ReadBoolMergedWithSource(kSectionNPCFeatures, "EnableFixedStaminaRegen", g_enableFixedStaminaRegen_npc, overrideFiles);
            g_enableFixedStaminaRegen_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionNPCFeatures, "EnableFixedStaminaRegen", oldVal, g_enableFixedStaminaRegen_npc, r);
        }
        {
            const bool oldVal = g_enableFixedHealthRegen_npc;
            const auto r = ReadBoolMergedWithSource(kSectionNPCFeatures, "EnableFixedHealthRegen", g_enableFixedHealthRegen_npc, overrideFiles);
            g_enableFixedHealthRegen_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionNPCFeatures, "EnableFixedHealthRegen", oldVal, g_enableFixedHealthRegen_npc, r);
        }

        // Player offsets
        {
            const float oldVal = g_magickaRateOffset_player;
            const auto r = ReadFloatMergedWithSource(kSectionPlayerOffsets, "MagickaRateOffset", g_magickaRateOffset_player, overrideFiles);
            g_magickaRateOffset_player = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionPlayerOffsets, "MagickaRateOffset", oldVal, g_magickaRateOffset_player, r);
        }
        {
            const float oldVal = g_magickaRateMultOffset_player;
            const auto r = ReadFloatMergedWithSource(kSectionPlayerOffsets, "MagickaRateMultOffset", g_magickaRateMultOffset_player, overrideFiles);
            g_magickaRateMultOffset_player = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionPlayerOffsets, "MagickaRateMultOffset", oldVal, g_magickaRateMultOffset_player, r);
        }
        {
            const float oldVal = g_staminaRateOffset_player;
            const auto r = ReadFloatMergedWithSource(kSectionPlayerOffsets, "StaminaRateOffset", g_staminaRateOffset_player, overrideFiles);
            g_staminaRateOffset_player = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionPlayerOffsets, "StaminaRateOffset", oldVal, g_staminaRateOffset_player, r);
        }
        {
            const float oldVal = g_staminaRateMultOffset_player;
            const auto r = ReadFloatMergedWithSource(kSectionPlayerOffsets, "StaminaRateMultOffset", g_staminaRateMultOffset_player, overrideFiles);
            g_staminaRateMultOffset_player = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionPlayerOffsets, "StaminaRateMultOffset", oldVal, g_staminaRateMultOffset_player, r);
        }
        {
            const float oldVal = g_healthRateOffset_player;
            const auto r = ReadFloatMergedWithSource(kSectionPlayerOffsets, "HealthRateOffset", g_healthRateOffset_player, overrideFiles);
            g_healthRateOffset_player = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionPlayerOffsets, "HealthRateOffset", oldVal, g_healthRateOffset_player, r);
        }
        {
            const float oldVal = g_healthRateMultOffset_player;
            const auto r = ReadFloatMergedWithSource(kSectionPlayerOffsets, "HealthRateMultOffset", g_healthRateMultOffset_player, overrideFiles);
            g_healthRateMultOffset_player = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionPlayerOffsets, "HealthRateMultOffset", oldVal, g_healthRateMultOffset_player, r);
        }

        // NPC offsets
        {
            const float oldVal = g_magickaRateOffset_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCOffsets, "MagickaRateOffset", g_magickaRateOffset_npc, overrideFiles);
            g_magickaRateOffset_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCOffsets, "MagickaRateOffset", oldVal, g_magickaRateOffset_npc, r);
        }
        {
            const float oldVal = g_magickaRateMultOffset_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCOffsets, "MagickaRateMultOffset", g_magickaRateMultOffset_npc, overrideFiles);
            g_magickaRateMultOffset_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCOffsets, "MagickaRateMultOffset", oldVal, g_magickaRateMultOffset_npc, r);
        }
        {
            const float oldVal = g_staminaRateOffset_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCOffsets, "StaminaRateOffset", g_staminaRateOffset_npc, overrideFiles);
            g_staminaRateOffset_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCOffsets, "StaminaRateOffset", oldVal, g_staminaRateOffset_npc, r);
        }
        {
            const float oldVal = g_staminaRateMultOffset_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCOffsets, "StaminaRateMultOffset", g_staminaRateMultOffset_npc, overrideFiles);
            g_staminaRateMultOffset_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCOffsets, "StaminaRateMultOffset", oldVal, g_staminaRateMultOffset_npc, r);
        }
        {
            const float oldVal = g_healthRateOffset_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCOffsets, "HealthRateOffset", g_healthRateOffset_npc, overrideFiles);
            g_healthRateOffset_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCOffsets, "HealthRateOffset", oldVal, g_healthRateOffset_npc, r);
        }
        {
            const float oldVal = g_healthRateMultOffset_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCOffsets, "HealthRateMultOffset", g_healthRateMultOffset_npc, overrideFiles);
            g_healthRateMultOffset_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCOffsets, "HealthRateMultOffset", oldVal, g_healthRateMultOffset_npc, r);
        }

        // Player penalties
        {
            const bool oldVal = g_enableCombatMagickaPenalty_player;
            const auto r = ReadBoolMergedWithSource(kSectionPlayerPenalties, "EnableCombatMagickaPenalty", g_enableCombatMagickaPenalty_player, overrideFiles);
            g_enableCombatMagickaPenalty_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionPlayerPenalties, "EnableCombatMagickaPenalty", oldVal, g_enableCombatMagickaPenalty_player, r);
        }
        {
            const bool oldVal = g_enableCombatStaminaPenalty_player;
            const auto r = ReadBoolMergedWithSource(kSectionPlayerPenalties, "EnableCombatStaminaPenalty", g_enableCombatStaminaPenalty_player, overrideFiles);
            g_enableCombatStaminaPenalty_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionPlayerPenalties, "EnableCombatStaminaPenalty", oldVal, g_enableCombatStaminaPenalty_player, r);
        }
        {
            const bool oldVal = g_enableCombatHealthPenalty_GameSetting_player;
            const auto r = ReadBoolMergedWithSource(kSectionPlayerPenalties, "EnableCombatHealthPenalty_GameSetting", g_enableCombatHealthPenalty_GameSetting_player, overrideFiles);
            g_enableCombatHealthPenalty_GameSetting_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionPlayerPenalties, "EnableCombatHealthPenalty_GameSetting", oldVal, g_enableCombatHealthPenalty_GameSetting_player, r);
        }
        {
            const bool oldVal = g_enableCombatHealthPenalty_MultiplyAV_player;
            const auto r = ReadBoolMergedWithSource(kSectionPlayerPenalties, "EnableCombatHealthPenalty_MultiplyAV", g_enableCombatHealthPenalty_MultiplyAV_player, overrideFiles);
            g_enableCombatHealthPenalty_MultiplyAV_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionPlayerPenalties, "EnableCombatHealthPenalty_MultiplyAV", oldVal, g_enableCombatHealthPenalty_MultiplyAV_player, r);
        }

        // NPC penalties
        {
            const bool oldVal = g_enableCombatMagickaPenalty_npc;
            const auto r = ReadBoolMergedWithSource(kSectionNPCPenalties, "EnableCombatMagickaPenalty", g_enableCombatMagickaPenalty_npc, overrideFiles);
            g_enableCombatMagickaPenalty_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionNPCPenalties, "EnableCombatMagickaPenalty", oldVal, g_enableCombatMagickaPenalty_npc, r);
        }
        {
            const bool oldVal = g_enableCombatStaminaPenalty_npc;
            const auto r = ReadBoolMergedWithSource(kSectionNPCPenalties, "EnableCombatStaminaPenalty", g_enableCombatStaminaPenalty_npc, overrideFiles);
            g_enableCombatStaminaPenalty_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionNPCPenalties, "EnableCombatStaminaPenalty", oldVal, g_enableCombatStaminaPenalty_npc, r);
        }
        {
            const bool oldVal = g_enableCombatHealthPenalty_GameSetting_npc;
            const auto r = ReadBoolMergedWithSource(kSectionNPCPenalties, "EnableCombatHealthPenalty_GameSetting", g_enableCombatHealthPenalty_GameSetting_npc, overrideFiles);
            g_enableCombatHealthPenalty_GameSetting_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionNPCPenalties, "EnableCombatHealthPenalty_GameSetting", oldVal, g_enableCombatHealthPenalty_GameSetting_npc, r);
        }
        {
            const bool oldVal = g_enableCombatHealthPenalty_MultiplyAV_npc;
            const auto r = ReadBoolMergedWithSource(kSectionNPCPenalties, "EnableCombatHealthPenalty_MultiplyAV", g_enableCombatHealthPenalty_MultiplyAV_npc, overrideFiles);
            g_enableCombatHealthPenalty_MultiplyAV_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionNPCPenalties, "EnableCombatHealthPenalty_MultiplyAV", oldVal, g_enableCombatHealthPenalty_MultiplyAV_npc, r);
        }

        // NPC custom combat multipliers
        {
            const bool oldVal = g_enableCustomCombatRegenMultipliers_npc;
            const auto r = ReadBoolMergedWithSource(kSectionNPCPenalties, "EnableCustomCombatRegenMultipliers", g_enableCustomCombatRegenMultipliers_npc, overrideFiles);
            g_enableCustomCombatRegenMultipliers_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionNPCPenalties, "EnableCustomCombatRegenMultipliers", oldVal, g_enableCustomCombatRegenMultipliers_npc, r);
        }
        {
            const float oldVal = g_customCombatMagickaRegenRateMult_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCPenalties, "CustomCombatMagickaRegenRateMult", g_customCombatMagickaRegenRateMult_npc, overrideFiles);
            g_customCombatMagickaRegenRateMult_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCPenalties, "CustomCombatMagickaRegenRateMult", oldVal, g_customCombatMagickaRegenRateMult_npc, r);
        }
        {
            const float oldVal = g_customCombatStaminaRegenRateMult_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCPenalties, "CustomCombatStaminaRegenRateMult", g_customCombatStaminaRegenRateMult_npc, overrideFiles);
            g_customCombatStaminaRegenRateMult_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCPenalties, "CustomCombatStaminaRegenRateMult", oldVal, g_customCombatStaminaRegenRateMult_npc, r);
        }
        {
            const float oldVal = g_customCombatHealthRegenRateMult_npc;
            const auto r = ReadFloatMergedWithSource(kSectionNPCPenalties, "CustomCombatHealthRegenRateMult", g_customCombatHealthRegenRateMult_npc, overrideFiles);
            g_customCombatHealthRegenRateMult_npc = r.value;
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionNPCPenalties, "CustomCombatHealthRegenRateMult", oldVal, g_customCombatHealthRegenRateMult_npc, r);
        }

        // Hit suppression
        {
            const bool oldVal = g_hitSupp_enable;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "Enable", g_hitSupp_enable, overrideFiles);
            g_hitSupp_enable = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "Enable", oldVal, g_hitSupp_enable, r);
        }
        // PlayerMultiplier
        {
            const float oldVal = g_hitSupp_mult_player;
            const auto r = ReadFloatMergedWithSource(kSectionHitSuppression, "PlayerMultiplier", g_hitSupp_mult_player, overrideFiles);
            g_hitSupp_mult_player = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionHitSuppression, "PlayerMultiplier", oldVal, g_hitSupp_mult_player, r);
        }

        // NPCMultiplier
        {
            const float oldVal = g_hitSupp_mult_npc;
            const auto r = ReadFloatMergedWithSource(kSectionHitSuppression, "NPCMultiplier", g_hitSupp_mult_npc, overrideFiles);
            g_hitSupp_mult_npc = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionHitSuppression, "NPCMultiplier", oldVal, g_hitSupp_mult_npc, r);
        }

        {
            const bool oldVal = g_hitSupp_onlyInCombat_player;
            const auto r = ReadBoolMergedWithSource(
                kSectionHitSuppression,
                "PlayerOnlyInCombat",
                g_hitSupp_onlyInCombat_player,
                overrideFiles
            );
            g_hitSupp_onlyInCombat_player = r.value;
            MaybeAuditBool(
                audit,
                g_enableDebugLogging,
                kSectionHitSuppression,
                "PlayerOnlyInCombat",
                oldVal,
                g_hitSupp_onlyInCombat_player,
                r
            );
        }
        {
            const bool oldVal = g_hitSupp_onlyInCombat_npc;
            const auto r = ReadBoolMergedWithSource(
                kSectionHitSuppression,
                "NPCOnlyInCombat",
                g_hitSupp_onlyInCombat_npc,
                overrideFiles
            );
            g_hitSupp_onlyInCombat_npc = r.value;
            MaybeAuditBool(
                audit,
                g_enableDebugLogging,
                kSectionHitSuppression,
                "NPCOnlyInCombat",
                oldVal,
                g_hitSupp_onlyInCombat_npc,
                r
            );
        }

        {
            const bool oldVal = g_hitSupp_affectPlayer;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "AffectPlayer", g_hitSupp_affectPlayer, overrideFiles);
            g_hitSupp_affectPlayer = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "AffectPlayer", oldVal, g_hitSupp_affectPlayer, r);
        }
        {
            const bool oldVal = g_hitSupp_affectNPCs;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "AffectNPCs", g_hitSupp_affectNPCs, overrideFiles);
            g_hitSupp_affectNPCs = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "AffectNPCs", oldVal, g_hitSupp_affectNPCs, r);
        }

        // Hit suppression - per type resource toggles
        {
            const bool oldVal = g_hitSupp_affectHealth_player;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "PlayerAffectHealth", g_hitSupp_affectHealth_player, overrideFiles);
            g_hitSupp_affectHealth_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "PlayerAffectHealth", oldVal, g_hitSupp_affectHealth_player, r);
        }
        {
            const bool oldVal = g_hitSupp_affectMagicka_player;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "PlayerAffectMagicka", g_hitSupp_affectMagicka_player, overrideFiles);
            g_hitSupp_affectMagicka_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "PlayerAffectMagicka", oldVal, g_hitSupp_affectMagicka_player, r);
        }
        {
            const bool oldVal = g_hitSupp_affectStamina_player;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "PlayerAffectStamina", g_hitSupp_affectStamina_player, overrideFiles);
            g_hitSupp_affectStamina_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "PlayerAffectStamina", oldVal, g_hitSupp_affectStamina_player, r);
        }

        {
            const bool oldVal = g_hitSupp_affectHealth_npc;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "NPCAffectHealth", g_hitSupp_affectHealth_npc, overrideFiles);
            g_hitSupp_affectHealth_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "NPCAffectHealth", oldVal, g_hitSupp_affectHealth_npc, r);
        }
        {
            const bool oldVal = g_hitSupp_affectMagicka_npc;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "NPCAffectMagicka", g_hitSupp_affectMagicka_npc, overrideFiles);
            g_hitSupp_affectMagicka_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "NPCAffectMagicka", oldVal, g_hitSupp_affectMagicka_npc, r);
        }
        {
            const bool oldVal = g_hitSupp_affectStamina_npc;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "NPCAffectStamina", g_hitSupp_affectStamina_npc, overrideFiles);
            g_hitSupp_affectStamina_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "NPCAffectStamina", oldVal, g_hitSupp_affectStamina_npc, r);
        }
        // Hit suppression

        // PlayerHealthHitDuration
        {
            const float oldVal = g_hitSupp_dur_health_player;
            const auto r = ReadFloatMergedWithSource(kSectionHitSuppression, "PlayerHealthHitDuration", g_hitSupp_dur_health_player, overrideFiles);
            g_hitSupp_dur_health_player = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionHitSuppression, "PlayerHealthHitDuration", oldVal, g_hitSupp_dur_health_player, r);
        }
        // PlayerMagickaHitDuration
        {
            const float oldVal = g_hitSupp_dur_magicka_player;
            const auto r = ReadFloatMergedWithSource(kSectionHitSuppression, "PlayerMagickaHitDuration", g_hitSupp_dur_magicka_player, overrideFiles);
            g_hitSupp_dur_magicka_player = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionHitSuppression, "PlayerMagickaHitDuration", oldVal, g_hitSupp_dur_magicka_player, r);
        }
        // PlayerStaminaHitDuration
        {
            const float oldVal = g_hitSupp_dur_stamina_player;
            const auto r = ReadFloatMergedWithSource(kSectionHitSuppression, "PlayerStaminaHitDuration", g_hitSupp_dur_stamina_player, overrideFiles);
            g_hitSupp_dur_stamina_player = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionHitSuppression, "PlayerStaminaHitDuration", oldVal, g_hitSupp_dur_stamina_player, r);
        }

        // NPCHealthHitDuration
        {
            const float oldVal = g_hitSupp_dur_health_npc;
            const auto r = ReadFloatMergedWithSource(kSectionHitSuppression, "NPCHealthHitDuration", g_hitSupp_dur_health_npc, overrideFiles);
            g_hitSupp_dur_health_npc = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionHitSuppression, "NPCHealthHitDuration", oldVal, g_hitSupp_dur_health_npc, r);
        }
        // NPCMagickaHitDuration
        {
            const float oldVal = g_hitSupp_dur_magicka_npc;
            const auto r = ReadFloatMergedWithSource(kSectionHitSuppression, "NPCMagickaHitDuration", g_hitSupp_dur_magicka_npc, overrideFiles);
            g_hitSupp_dur_magicka_npc = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionHitSuppression, "NPCMagickaHitDuration", oldVal, g_hitSupp_dur_magicka_npc, r);
        }
        // NPCStaminaHitDuration
        {
            const float oldVal = g_hitSupp_dur_stamina_npc;
            const auto r = ReadFloatMergedWithSource(kSectionHitSuppression, "NPCStaminaHitDuration", g_hitSupp_dur_stamina_npc, overrideFiles);
            g_hitSupp_dur_stamina_npc = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionHitSuppression, "NPCStaminaHitDuration", oldVal, g_hitSupp_dur_stamina_npc, r);
        }
        {
            const bool oldVal = g_hitSupp_meleeOnly_player;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "PlayerMeleeOnly", g_hitSupp_meleeOnly_player, overrideFiles);
            g_hitSupp_meleeOnly_player = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "PlayerMeleeOnly", oldVal, g_hitSupp_meleeOnly_player, r);
        }
        {
            const bool oldVal = g_hitSupp_meleeOnly_npc;
            const auto r = ReadBoolMergedWithSource(kSectionHitSuppression, "NPCMeleeOnly", g_hitSupp_meleeOnly_npc, overrideFiles);
            g_hitSupp_meleeOnly_npc = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionHitSuppression, "NPCMeleeOnly", oldVal, g_hitSupp_meleeOnly_npc, r);
        }
        // CarryWeight
        {
            const bool oldVal = g_cw_enable;
            const auto r = ReadBoolMergedWithSource(kSectionCarryWeight, "Enable", g_cw_enable, overrideFiles);
            g_cw_enable = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionCarryWeight, "Enable", oldVal, g_cw_enable, r);
        }
        {
            const bool oldVal = g_cw_affectPlayer;
            const auto r = ReadBoolMergedWithSource(kSectionCarryWeight, "AffectPlayer", g_cw_affectPlayer, overrideFiles);
            g_cw_affectPlayer = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionCarryWeight, "AffectPlayer", oldVal, g_cw_affectPlayer, r);
        }
        {
            const bool oldVal = g_cw_affectNPCs;
            const auto r = ReadBoolMergedWithSource(kSectionCarryWeight, "AffectNPCs", g_cw_affectNPCs, overrideFiles);
            g_cw_affectNPCs = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionCarryWeight, "AffectNPCs", oldVal, g_cw_affectNPCs, r);
        }

        {
            const bool oldVal = g_cw_affectHealth;
            const auto r = ReadBoolMergedWithSource(kSectionCarryWeight, "AffectHealth", g_cw_affectHealth, overrideFiles);
            g_cw_affectHealth = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionCarryWeight, "AffectHealth", oldVal, g_cw_affectHealth, r);
        }
        {
            const bool oldVal = g_cw_affectMagicka;
            const auto r = ReadBoolMergedWithSource(kSectionCarryWeight, "AffectMagicka", g_cw_affectMagicka, overrideFiles);
            g_cw_affectMagicka = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionCarryWeight, "AffectMagicka", oldVal, g_cw_affectMagicka, r);
        }
        {
            const bool oldVal = g_cw_affectStamina;
            const auto r = ReadBoolMergedWithSource(kSectionCarryWeight, "AffectStamina", g_cw_affectStamina, overrideFiles);
            g_cw_affectStamina = r.value;
            MaybeAuditBool(audit, g_enableDebugLogging, kSectionCarryWeight, "AffectStamina", oldVal, g_cw_affectStamina, r);
        }
        {
            const float oldVal = g_cw_startRatio;
            const auto r = ReadFloatMergedWithSource(kSectionCarryWeight, "StartRatio", g_cw_startRatio, overrideFiles);
            g_cw_startRatio = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionCarryWeight, "StartRatio", oldVal, g_cw_startRatio, r);
        }
        {
            const float oldVal = g_cw_fullRatio;
            const auto r = ReadFloatMergedWithSource(kSectionCarryWeight, "FullRatio", g_cw_fullRatio, overrideFiles);
            g_cw_fullRatio = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionCarryWeight, "FullRatio", oldVal, g_cw_fullRatio, r);
        }
        {
            const float oldVal = g_cw_multAtFull;
            const auto r = ReadFloatMergedWithSource(kSectionCarryWeight, "MultAtFull", g_cw_multAtFull, overrideFiles);
            g_cw_multAtFull = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionCarryWeight, "MultAtFull", oldVal, g_cw_multAtFull, r);
        }

        {
            const float oldVal = g_cw_overencumberedMult;
            const auto r = ReadFloatMergedWithSource(kSectionCarryWeight, "OverencumberedMult", g_cw_overencumberedMult, overrideFiles);
            g_cw_overencumberedMult = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionCarryWeight, "OverencumberedMult", oldVal, g_cw_overencumberedMult, r);
        }
        {
            const float oldVal = g_cw_combatMult;
            const auto r = ReadFloatMergedWithSource(kSectionCarryWeight, "CombatMult", g_cw_combatMult, overrideFiles);
            g_cw_combatMult = (std::max)(0.0f, r.value);
            MaybeAuditFloat(audit, g_enableDebugLogging, kSectionCarryWeight, "CombatMult", oldVal, g_cw_combatMult, r);
        }



        // -------------------------
        // CarryWeight: 
        // -------------------------
        {
            // Ratios 0..1
            g_cw_startRatio = (std::clamp)(g_cw_startRatio, 0.0f, 1.0f);
            g_cw_fullRatio = (std::clamp)(g_cw_fullRatio, 0.0f, 1.0f);

            if (g_cw_fullRatio < g_cw_startRatio) {
                g_cw_fullRatio = g_cw_startRatio;
            }

            // Multis 0..1
            g_cw_multAtFull = (std::clamp)(g_cw_multAtFull, 0.0f, 1.0f);
            g_cw_overencumberedMult = (std::clamp)(g_cw_overencumberedMult, 0.0f, 1.0f);
            g_cw_combatMult = (std::clamp)(g_cw_combatMult, 0.0f, 1.0f);

            // Overencumbered darf nicht besser sein als Full
            if (g_cw_overencumberedMult > g_cw_multAtFull) {
                const float oldOver = g_cw_overencumberedMult;
                g_cw_overencumberedMult = g_cw_multAtFull;

                if (g_enableDebugLogging) {
                    logs::debug(
                        "CarryWeight.RegenScaling: OverencumberedMult capped to MultAtFull ({} -> {})",
                        oldOver, g_cw_overencumberedMult
                    );
                }
            }
        }



        if (g_enableDebugLogging) {
            g_overrideAuditCached = audit;
        }
        else {
            g_overrideAuditCached.clear();
        }
    }

    void LogOverrideSummary()
    {
        if (!g_enableDebugLogging) {
            return;
        }

        logs::debug("RegenOverhaul: main ini: {}", kMainConfigFile);
        logs::debug("RegenOverhaul: override dir: {}", kOverrideDir);
        logs::debug("RegenOverhaul: override files ({})", g_overrideFilesCached.size());
        for (const auto& f : g_overrideFilesCached) {
            logs::debug("  {}", f);
        }

        logs::debug("RegenOverhaul: applied overrides ({})", g_overrideAuditCached.size());
        for (const auto& e : g_overrideAuditCached) {
            logs::debug("  [{}] {}: {} -> {} (from {})",
                e.section,
                e.key,
                e.oldValue,
                e.newValue,
                e.sourceFile);
        }
    }

    // Debug
    bool EnableDebugLogging() { return g_enableDebugLogging; }

    // Global modifiers
    bool AllowMagickaRateMult() { return g_allowMagickaRateMult; }
    bool AllowStaminaRateMult() { return g_allowStaminaRateMult; }
    bool AllowHealthRateMult() { return g_allowHealthRateMult; }

    bool ApplyCombatMagickaRegenMult_Global() { return g_applyCombatMagickaRegenMult_global; }
    bool ApplyCombatStaminaRegenMult_Global() { return g_applyCombatStaminaRegenMult_global; }
    bool ApplyCombatHealthRegenMult_Global() { return g_applyCombatHealthRegenMult_global; }
    bool ApplyCombatHealthRegenMultiplyAV_Global() { return g_applyCombatHealthRegenMultiplyAV_global; }

    // Features
    bool EnableFixedMagickaRegen(ActorType type) { return IsPlayer(type) ? g_enableFixedMagickaRegen_player : g_enableFixedMagickaRegen_npc; }
    bool EnableFixedStaminaRegen(ActorType type) { return IsPlayer(type) ? g_enableFixedStaminaRegen_player : g_enableFixedStaminaRegen_npc; }
    bool EnableFixedHealthRegen(ActorType type) { return IsPlayer(type) ? g_enableFixedHealthRegen_player : g_enableFixedHealthRegen_npc; }

    // Offsets
    float MagickaRateOffset(ActorType type) { return IsPlayer(type) ? g_magickaRateOffset_player : g_magickaRateOffset_npc; }
    float MagickaRateMultOffset(ActorType type) { return IsPlayer(type) ? g_magickaRateMultOffset_player : g_magickaRateMultOffset_npc; }

    float StaminaRateOffset(ActorType type) { return IsPlayer(type) ? g_staminaRateOffset_player : g_staminaRateOffset_npc; }
    float StaminaRateMultOffset(ActorType type) { return IsPlayer(type) ? g_staminaRateMultOffset_player : g_staminaRateMultOffset_npc; }

    float HealthRateOffset(ActorType type) { return IsPlayer(type) ? g_healthRateOffset_player : g_healthRateOffset_npc; }
    float HealthRateMultOffset(ActorType type) { return IsPlayer(type) ? g_healthRateMultOffset_player : g_healthRateMultOffset_npc; }

    // Penalties
    bool EnableCombatMagickaPenalty(ActorType type) { return IsPlayer(type) ? g_enableCombatMagickaPenalty_player : g_enableCombatMagickaPenalty_npc; }
    bool EnableCombatStaminaPenalty(ActorType type) { return IsPlayer(type) ? g_enableCombatStaminaPenalty_player : g_enableCombatStaminaPenalty_npc; }

    bool EnableCombatHealthPenalty_GameSetting(ActorType type) { return IsPlayer(type) ? g_enableCombatHealthPenalty_GameSetting_player : g_enableCombatHealthPenalty_GameSetting_npc; }

    bool EnableCombatHealthPenalty_MultiplyAV(ActorType type) { return IsPlayer(type) ? g_enableCombatHealthPenalty_MultiplyAV_player : g_enableCombatHealthPenalty_MultiplyAV_npc; }

    // NPC custom combat regen multipliers
    bool EnableCustomCombatRegenMultipliers() { return g_enableCustomCombatRegenMultipliers_npc; }

    float CustomCombatMagickaRegenRateMult() { return g_customCombatMagickaRegenRateMult_npc; }

    float CustomCombatStaminaRegenRateMult() { return g_customCombatStaminaRegenRateMult_npc; }


    float CustomCombatHealthRegenRateMult() { return g_customCombatHealthRegenRateMult_npc; }

    // Hit suppression
    bool  EnableHitSuppression() { return g_hitSupp_enable; }
    float HitSuppressionMultiplier(ActorType type)
    {
        return IsPlayer(type) ? g_hitSupp_mult_player : g_hitSupp_mult_npc;
    }

    bool HitSuppressionOnlyInCombat(ActorType type)
    {
        return IsPlayer(type) ? g_hitSupp_onlyInCombat_player : g_hitSupp_onlyInCombat_npc;
    }

    bool  HitSuppressionAffectPlayer() { return g_hitSupp_affectPlayer; }
    bool  HitSuppressionAffectNPCs() { return g_hitSupp_affectNPCs; }

    bool HitSuppressionAffectHealth(ActorType type) { return IsPlayer(type) ? g_hitSupp_affectHealth_player : g_hitSupp_affectHealth_npc; }
    bool HitSuppressionAffectMagicka(ActorType type) { return IsPlayer(type) ? g_hitSupp_affectMagicka_player : g_hitSupp_affectMagicka_npc; }
    bool HitSuppressionAffectStamina(ActorType type) { return IsPlayer(type) ? g_hitSupp_affectStamina_player : g_hitSupp_affectStamina_npc; }

    float HitSuppressionDurationSeconds(ActorType type, std::uint32_t av)
    {
        const bool player = IsPlayer(type);

        if (av == 24) { // Health
            return player ? g_hitSupp_dur_health_player : g_hitSupp_dur_health_npc;
        }
        if (av == 25) { // Magicka
            return player ? g_hitSupp_dur_magicka_player : g_hitSupp_dur_magicka_npc;
        }
        if (av == 26) { // Stamina
            return player ? g_hitSupp_dur_stamina_player : g_hitSupp_dur_stamina_npc;
        }

        return 0.0f;
    }

    bool HitSuppressionMeleeOnly(ActorType type)
    {
        return IsPlayer(type) ? g_hitSupp_meleeOnly_player : g_hitSupp_meleeOnly_npc;
    }

    // CarryWeight
    bool EnableCarryWeightPenalty() { return g_cw_enable; }

    bool CarryWeightAffectActor(ActorType type)
    {
        return IsPlayer(type) ? g_cw_affectPlayer : g_cw_affectNPCs;
    }

    bool CarryWeightAffectHealth() { return g_cw_affectHealth; }
    bool CarryWeightAffectMagicka() { return g_cw_affectMagicka; }
    bool CarryWeightAffectStamina() { return g_cw_affectStamina; }

    float CarryWeightStartRatio() { return g_cw_startRatio; }
    float CarryWeightFullRatio() { return g_cw_fullRatio; }
    float CarryWeightMultAtFull() { return g_cw_multAtFull; }

    float CarryWeightOverencumberedMult() { return g_cw_overencumberedMult; }
    float CarryWeightCombatMult() { return g_cw_combatMult; }


}
