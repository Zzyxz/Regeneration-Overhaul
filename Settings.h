// Settings.h
#pragma once
#include <string>
#include <cstdint>


namespace Settings
{
    enum class ActorType { Player, NPC };

    void Load();

    void LogOverrideSummary();

    bool EnableDebugLogging();

    bool AllowMagickaRateMult();
    bool AllowStaminaRateMult();
    bool AllowHealthRateMult();

    bool ApplyCombatMagickaRegenMult_Global();
    bool ApplyCombatStaminaRegenMult_Global();
    bool ApplyCombatHealthRegenMult_Global();
    bool ApplyCombatHealthRegenMultiplyAV_Global();

    bool EnableFixedMagickaRegen(ActorType type);
    bool EnableFixedStaminaRegen(ActorType type);
    bool EnableFixedHealthRegen(ActorType type);

    float MagickaRateOffset(ActorType type);
    float MagickaRateMultOffset(ActorType type);

    float StaminaRateOffset(ActorType type);
    float StaminaRateMultOffset(ActorType type);

    float HealthRateOffset(ActorType type);
    float HealthRateMultOffset(ActorType type);

    bool EnableCombatMagickaPenalty(ActorType type);
    bool EnableCombatStaminaPenalty(ActorType type);

    bool EnableCombatHealthPenalty_GameSetting(ActorType type);
    bool EnableCombatHealthPenalty_MultiplyAV(ActorType type);

    bool EnableCustomCombatRegenMultipliers();  // NPC only
    float CustomCombatMagickaRegenRateMult();   // NPC only
    float CustomCombatStaminaRegenRateMult();   // NPC only
    float CustomCombatHealthRegenRateMult();    // NPC only

    // Hit suppression (Combat.HitSuppression)
    bool  EnableHitSuppression();
    float HitSuppressionMultiplier(ActorType type);
    bool HitSuppressionOnlyInCombat(ActorType type);
    bool  HitSuppressionAffectPlayer();
    bool  HitSuppressionAffectNPCs();

    // Hit suppression (Combat.HitSuppression)
    bool HitSuppressionAffectHealth(ActorType type);
    bool HitSuppressionAffectMagicka(ActorType type);
    bool HitSuppressionAffectStamina(ActorType type);
    float HitSuppressionDurationSeconds(ActorType type, std::uint32_t av);

    bool HitSuppressionMeleeOnly(ActorType type);

    // CarryWeight
    bool  EnableCarryWeightPenalty();
    bool  CarryWeightAffectActor(ActorType type);

    bool  CarryWeightAffectHealth();
    bool  CarryWeightAffectMagicka();
    bool  CarryWeightAffectStamina();

    float CarryWeightStartRatio();
    float CarryWeightFullRatio();
    float CarryWeightMultAtFull();

    float CarryWeightOverencumberedMult();
    float CarryWeightCombatMult();


}
