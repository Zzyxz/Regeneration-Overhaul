#include <Windows.h>
#include "Hooks.h"
#include "Settings.h"

#include <RE/A/Actor.h>
#include <RE/A/ActorValueOwner.h>
#include <RE/G/GameSettingCollection.h>
#include <RE/S/ScriptEventSourceHolder.h>
#include <RE/T/TESHitEvent.h>
#include <SKSE/SKSE.h>

#include <RE/T/TESForm.h>
#include <RE/S/SpellItem.h>
#include <RE/E/Effect.h>
#include <RE/E/EffectSetting.h>
#include <RE/H/Hazard.h>
#include <RE/T/TESObjectWEAP.h>


#include <immintrin.h>
#include <atomic>
#include <cstdint>
#include <algorithm>

#define RO_HIT_PERF_DEBUG 0
#if RO_HIT_PERF_DEBUG
#define HITPERF_ONLY(x) do { x; } while (0)
#else
#define HITPERF_ONLY(x) do {} while (0)
#endif



namespace Hooks
{
    using AVRegen_t = __m128 (*)(RE::Actor*, std::uint32_t);

    namespace
    {
        inline AVRegen_t g_engineAVRegen = nullptr;

        // Cached GameSettings pointers
        inline std::atomic<RE::Setting*> g_combatHealth{ nullptr };
        inline std::atomic<RE::Setting*> g_combatMagicka{ nullptr };
        inline std::atomic<RE::Setting*> g_combatStamina{ nullptr };

#if RO_HIT_PERF_DEBUG
        struct HitPerf
        {
            std::atomic<std::uint64_t> total{ 0 };
            std::atomic<std::uint64_t> earlyDisabled{ 0 };
            std::atomic<std::uint64_t> earlyNull{ 0 };
            std::atomic<std::uint64_t> earlyNoActor{ 0 };
            std::atomic<std::uint64_t> earlyGating{ 0 };
            std::atomic<std::uint64_t> earlyBlocked{ 0 };
            std::atomic<std::uint64_t> earlySelf{ 0 };
            std::atomic<std::uint64_t> earlyThrottle{ 0 };
            std::atomic<std::uint64_t> earlyCloakHazard{ 0 };

            std::atomic<std::uint64_t> sourceCacheHit{ 0 };
            std::atomic<std::uint64_t> sourceCacheMiss{ 0 };

            std::atomic<std::uint64_t> committed{ 0 };
            std::atomic<std::uint64_t> lastLogMs{ 0 };
        };

        inline HitPerf g_hitPerf;
        static constexpr std::uint64_t kPerfLogIntervalMs = 5000;
#endif

#if RO_HIT_PERF_DEBUG
        inline void MaybeLogHitPerf(std::uint64_t now)
        {
            if (!Settings::EnableDebugLogging()) {
                return;
            }

            const std::uint64_t last = g_hitPerf.lastLogMs.load(std::memory_order_relaxed);
            if (last != 0 && (now - last) < kPerfLogIntervalMs) {
                return;
            }

            std::uint64_t expected = last;
            if (!g_hitPerf.lastLogMs.compare_exchange_strong(expected, now, std::memory_order_relaxed)) {
                return;
            }

            SKSE::log::info(
                "HitPerf: total={} committed={} throttle={} cloak/hazard={} cacheHit={} cacheMiss={}",
                g_hitPerf.total.load(),
                g_hitPerf.committed.load(),
                g_hitPerf.earlyThrottle.load(),
                g_hitPerf.earlyCloakHazard.load(),
                g_hitPerf.sourceCacheHit.load(),
                g_hitPerf.sourceCacheMiss.load()
            );
        }
#endif


        struct HitStamp
        {
            std::atomic<std::uint32_t> formID{ 0 };
            std::atomic<std::uint64_t> lastHitMs{ 0 };
        };

        inline RE::TESForm* LookupForm(RE::FormID id)
        {
            return id ? RE::TESForm::LookupByID(id) : nullptr;
        }

        inline bool IsCloakSpell(const RE::SpellItem* spell)
        {
            if (!spell) {
                return false;
            }

            const auto& effects = spell->effects;
            for (const auto& e : effects) {
                if (!e) {
                    continue;
                }
                auto* base = e->baseEffect;
                if (!base) {
                    continue;
                }
                if (base->data.archetype == RE::EffectArchetype::kCloak) {
                    return true;
                }
            }

            return false;
        }


        static constexpr std::size_t kHitTableSize = 4096;  
        alignas(64) static HitStamp g_hitTable[kHitTableSize];

        inline std::size_t HitIndex(std::uint32_t id)
        {
            return (id * 2654435761u) & (kHitTableSize - 1);
        }
        
        inline void NoteHit(std::uint32_t id, std::uint64_t now)
        {
            if (!id) {
                return;
            }

            std::size_t idx = HitIndex(id);

            for (std::size_t probe = 0; probe < 8; ++probe) {
                auto& slot = g_hitTable[(idx + probe) & (kHitTableSize - 1)];
                const std::uint32_t cur = slot.formID.load(std::memory_order_relaxed);

                if (cur == id) {
                    const std::uint64_t last = slot.lastHitMs.load(std::memory_order_relaxed);

                    if ((now - last) >= 50) {
                        slot.lastHitMs.store(now, std::memory_order_relaxed);
                    }
                    return;
                }

                if (cur == 0) {
                    std::uint32_t expected = 0;
                    if (slot.formID.compare_exchange_strong(expected, id, std::memory_order_relaxed)) {
                        slot.lastHitMs.store(now, std::memory_order_relaxed);
                        return;
                    }
                }
            }

            auto& slot = g_hitTable[idx];
            slot.formID.store(id, std::memory_order_relaxed);
            slot.lastHitMs.store(now, std::memory_order_relaxed);
        }


        inline bool WasHitRecently(std::uint32_t id, float seconds)
        {
            if (!id || seconds <= 0.0f) {
                return false;
            }

            const std::uint64_t now = ::GetTickCount64();
            const std::uint64_t windowMs = static_cast<std::uint64_t>(seconds * 1000.0f);

            std::size_t idx = HitIndex(id);

            for (std::size_t probe = 0; probe < 8; ++probe) {
                auto& slot = g_hitTable[(idx + probe) & (kHitTableSize - 1)];
                const std::uint32_t cur = slot.formID.load(std::memory_order_relaxed);

                if (cur == id) {
                    const std::uint64_t t = slot.lastHitMs.load(std::memory_order_relaxed);
                    return (now - t) <= windowMs;
                }

                if (cur == 0) {
                    return false;
                }
            }

            return false;
        }

        inline bool WouldUpdateHit(std::uint32_t id, std::uint64_t now, std::uint32_t throttleMs = 50)
        {
            if (!id) {
                return false;
            }

            std::size_t idx = HitIndex(id);

            for (std::size_t probe = 0; probe < 8; ++probe) {
                auto& slot = g_hitTable[(idx + probe) & (kHitTableSize - 1)];
                const std::uint32_t cur = slot.formID.load(std::memory_order_relaxed);

                if (cur == id) {
                    const std::uint64_t last = slot.lastHitMs.load(std::memory_order_relaxed);
                    return (now - last) >= throttleMs;
                }

                if (cur == 0) {
                    return true;
                }
            }

            return true;
        }

        struct SourceStamp
        {
            std::atomic<std::uint32_t> formID{ 0 };
            std::atomic<std::uint8_t> kind{ 0 };  
        };

        // kind bits
        static constexpr std::uint8_t kSrc_Hazard = 1u << 0;  // 1
        static constexpr std::uint8_t kSrc_Cloak = 1u << 1;  // 2
        static constexpr std::uint8_t kSrc_Melee = 1u << 2;  // 4
        static constexpr std::uint8_t kSrc_Ranged = 1u << 3;  // 8
        static constexpr std::uint8_t kSrc_Spell = 1u << 4;  // 16
        static constexpr std::uint8_t kSrc_Other = 1u << 5;  // 32

        static constexpr std::size_t kSourceTableSize = 2048;
        alignas(64) static SourceStamp g_sourceTable[kSourceTableSize];

        inline std::size_t SourceIndex(std::uint32_t id)
        {
            return (id * 2654435761u) & (kSourceTableSize - 1);
        }

        inline std::uint8_t ClassifySourceSlow(std::uint32_t srcID)
        {
            RE::TESForm* f = LookupForm(srcID);
            if (!f) {
                return 0;
            }

            if (f->As<RE::Hazard>()) {
                return kSrc_Hazard;
            }

            if (auto* weap = f->As<RE::TESObjectWEAP>()) {
                if (weap->IsMelee()) {
                    return kSrc_Melee;
                }
                return kSrc_Ranged;
            }

            if (auto* spell = f->As<RE::SpellItem>()) {
                if (IsCloakSpell(spell)) {
                    return kSrc_Cloak;
                }
                return kSrc_Spell;
            }

            return kSrc_Other;
        }


        inline std::uint8_t GetSourceKindCached(std::uint32_t srcID)
        {
            if (!srcID) {
                return 0;
            }

            std::size_t idx = SourceIndex(srcID);

            for (std::size_t probe = 0; probe < 8; ++probe) {
                auto& slot = g_sourceTable[(idx + probe) & (kSourceTableSize - 1)];
                const std::uint32_t cur = slot.formID.load(std::memory_order_relaxed);

                if (cur == srcID) {
                    HITPERF_ONLY(g_hitPerf.sourceCacheHit.fetch_add(1, std::memory_order_relaxed));
                    return slot.kind.load(std::memory_order_relaxed);
                }

                if (cur == 0) {
                    HITPERF_ONLY(g_hitPerf.sourceCacheMiss.fetch_add(1, std::memory_order_relaxed));
                    const std::uint8_t k = ClassifySourceSlow(srcID);

                    std::uint32_t expected = 0;
                    if (slot.formID.compare_exchange_strong(expected, srcID, std::memory_order_relaxed)) {
                        slot.kind.store(k, std::memory_order_relaxed);
                        return k;
                    }

                }
            }

            HITPERF_ONLY(g_hitPerf.sourceCacheMiss.fetch_add(1, std::memory_order_relaxed));
            return ClassifySourceSlow(srcID);
        }


        class HitEventSink final : public RE::BSTEventSink<RE::TESHitEvent>
        {
        public:
            RE::BSEventNotifyControl ProcessEvent(
                const RE::TESHitEvent* ev,
                RE::BSTEventSource<RE::TESHitEvent>*)
            {
                HITPERF_ONLY(g_hitPerf.total.fetch_add(1, std::memory_order_relaxed));

                if (!Settings::EnableHitSuppression()) {
                    HITPERF_ONLY(g_hitPerf.earlyDisabled.fetch_add(1, std::memory_order_relaxed));
                    return RE::BSEventNotifyControl::kContinue;
                }

                if (!ev) {
                    HITPERF_ONLY(g_hitPerf.earlyNull.fetch_add(1, std::memory_order_relaxed));
                    return RE::BSEventNotifyControl::kContinue;
                }

                auto* targetRef = ev->target.get();
                auto* targetActor = targetRef ? targetRef->As<RE::Actor>() : nullptr;
                if (!targetActor) {
                    HITPERF_ONLY(g_hitPerf.earlyNoActor.fetch_add(1, std::memory_order_relaxed));
                    return RE::BSEventNotifyControl::kContinue;
                }

                const auto type = targetActor->IsPlayerRef()
                    ? Settings::ActorType::Player
                    : Settings::ActorType::NPC;

                if (type == Settings::ActorType::Player) {
                    if (!Settings::HitSuppressionAffectPlayer()) {
                        HITPERF_ONLY(g_hitPerf.earlyGating.fetch_add(1, std::memory_order_relaxed));
                        return RE::BSEventNotifyControl::kContinue;
                    }
                }
                else {
                    if (!Settings::HitSuppressionAffectNPCs()) {
                        HITPERF_ONLY(g_hitPerf.earlyGating.fetch_add(1, std::memory_order_relaxed));
                        return RE::BSEventNotifyControl::kContinue;
                    }
                }

                if (!Settings::HitSuppressionAffectHealth(type) &&
                    !Settings::HitSuppressionAffectMagicka(type) &&
                    !Settings::HitSuppressionAffectStamina(type)) {
                    HITPERF_ONLY(g_hitPerf.earlyGating.fetch_add(1, std::memory_order_relaxed));
                    return RE::BSEventNotifyControl::kContinue;
                }

                if (ev->flags.any(RE::TESHitEvent::Flag::kHitBlocked)) {
                    HITPERF_ONLY(g_hitPerf.earlyBlocked.fetch_add(1, std::memory_order_relaxed));
                    return RE::BSEventNotifyControl::kContinue;
                }

                auto* aggressorRef = ev->cause.get();
                auto* aggressor = aggressorRef ? aggressorRef->As<RE::Actor>() : nullptr;

                if (aggressor && aggressor == targetActor) {
                    HITPERF_ONLY(g_hitPerf.earlySelf.fetch_add(1, std::memory_order_relaxed));
                    return RE::BSEventNotifyControl::kContinue;
                }

                const std::uint32_t id = targetActor->GetFormID();
                if (!id) {
                    HITPERF_ONLY(g_hitPerf.earlyNoActor.fetch_add(1, std::memory_order_relaxed));
                    return RE::BSEventNotifyControl::kContinue;
                }

                const std::uint64_t now = ::GetTickCount64();

                if (!WouldUpdateHit(id, now, 50)) {
                    HITPERF_ONLY(g_hitPerf.earlyThrottle.fetch_add(1, std::memory_order_relaxed));
                    HITPERF_ONLY(MaybeLogHitPerf(now));
                    return RE::BSEventNotifyControl::kContinue;
                }

                const std::uint8_t kind = GetSourceKindCached(ev->source);

                if ((kind & kSrc_Hazard) || (kind & kSrc_Cloak)) {
                    HITPERF_ONLY(g_hitPerf.earlyCloakHazard.fetch_add(1, std::memory_order_relaxed));
                    HITPERF_ONLY(MaybeLogHitPerf(now));
                    return RE::BSEventNotifyControl::kContinue;
                }

                const bool meleeOnly = Settings::HitSuppressionMeleeOnly(type); 
                if (meleeOnly) {
                    const bool isUnarmed = (ev->source == 0);
                    const bool isMelee = ((kind & kSrc_Melee) != 0) || isUnarmed;

                    if (!isMelee) {
                        return RE::BSEventNotifyControl::kContinue;
                    }
                }


                NoteHit(id, now);

                HITPERF_ONLY(g_hitPerf.committed.fetch_add(1, std::memory_order_relaxed));
                HITPERF_ONLY(MaybeLogHitPerf(now));

                return RE::BSEventNotifyControl::kContinue;
            }
        };







        static HitEventSink g_hitSink;
        static std::atomic<bool> g_hitSinkInstalled{ false };

        inline void EnsureHitSinkInstalled()
        {
            if (!Settings::EnableHitSuppression()) {
                return;
            }

            if (g_hitSinkInstalled.load(std::memory_order_relaxed)) {
                return;
            }

            auto* src = RE::ScriptEventSourceHolder::GetSingleton();
            if (!src) {
                return;
            }

            bool expected = false;
            if (!g_hitSinkInstalled.compare_exchange_strong(expected, true, std::memory_order_relaxed)) {
                return;
            }

            src->AddEventSink<RE::TESHitEvent>(&g_hitSink);

            if (Settings::EnableDebugLogging()) {
                SKSE::log::info("RegenOverhaul: Hit suppression sink installed");
            }
        }


        inline float ApplyHitSuppression(const RE::Actor* actor, Settings::ActorType type, std::uint32_t av, float rate, bool inCombat)
        {
            if (!actor) {
                return rate;
            }

            if (!Settings::EnableHitSuppression()) {
                return rate;
            }

            if (av == 24) {
                if (!Settings::HitSuppressionAffectHealth(type)) {
                    return rate;
                }
            }
            else if (av == 25) {
                if (!Settings::HitSuppressionAffectMagicka(type)) {
                    return rate;
                }
            }
            else if (av == 26) {
                if (!Settings::HitSuppressionAffectStamina(type)) {
                    return rate;
                }
            }
            else {
                return rate;
            }

            if (type == Settings::ActorType::Player) {
                if (!Settings::HitSuppressionAffectPlayer()) {
                    return rate;
                }
            }
            else {
                if (!Settings::HitSuppressionAffectNPCs()) {
                    return rate;
                }
            }

            if (Settings::HitSuppressionOnlyInCombat(type) && !inCombat) {
                return rate;
            }

            const float dur = Settings::HitSuppressionDurationSeconds(type, av);
            const float mult = (std::max)(0.0f, Settings::HitSuppressionMultiplier(type));


            if (WasHitRecently(actor->GetFormID(), dur)) {
                return rate * mult;
            }

            return rate;
        }


        // -------------------------------------------------
        // Cache GameSettings
        // -------------------------------------------------

        void CacheGameSettings_Internal()
        {
            auto* gsc = RE::GameSettingCollection::GetSingleton();
            if (!gsc) {
                return;
            }

            g_combatHealth.store(gsc->GetSetting("fCombatHealthRegenRateMult"), std::memory_order_relaxed);
            g_combatMagicka.store(gsc->GetSetting("fCombatMagickaRegenRateMult"), std::memory_order_relaxed);
            g_combatStamina.store(gsc->GetSetting("fCombatStaminaRegenRateMult"), std::memory_order_relaxed);

        }

        inline float GetCombatMult(std::uint32_t av)
        {
            if (av == 24) {
                auto* s = g_combatHealth.load(std::memory_order_relaxed);
                return s ? s->GetFloat() : 1.0f;
            }
            if (av == 25) {
                auto* s = g_combatMagicka.load(std::memory_order_relaxed);
                return s ? s->GetFloat() : 1.0f;
            }
            if (av == 26) {
                auto* s = g_combatStamina.load(std::memory_order_relaxed);
                return s ? s->GetFloat() : 1.0f;
            }
            return 1.0f;
        }

        inline float GetCombatMultForActor(Settings::ActorType type, std::uint32_t av)
        {
            if (type == Settings::ActorType::Player) {
                return GetCombatMult(av);
            }

            if (Settings::EnableCustomCombatRegenMultipliers()) {
                if (av == 25) {
                    return Settings::CustomCombatMagickaRegenRateMult();
                }
                if (av == 26) {
                    return Settings::CustomCombatStaminaRegenRateMult();
                }
                if (av == 24) {
                    return Settings::CustomCombatHealthRegenRateMult();
                }
            }

            return GetCombatMult(av);
        }

        inline Settings::ActorType GetActorType(const RE::Actor* actor)
        {
            return (actor && actor->IsPlayerRef()) ? Settings::ActorType::Player : Settings::ActorType::NPC;
        }

        inline bool IsFixedEnabled(Settings::ActorType type, std::uint32_t av)
        {
            if (av == 24) return Settings::EnableFixedHealthRegen(type);
            if (av == 25) return Settings::EnableFixedMagickaRegen(type);
            if (av == 26) return Settings::EnableFixedStaminaRegen(type);
            return false;
        }

        inline bool AllowRateMult(std::uint32_t av)
        {
            if (av == 24) return Settings::AllowHealthRateMult();
            if (av == 25) return Settings::AllowMagickaRateMult();
            if (av == 26) return Settings::AllowStaminaRateMult();
            return false;
        }

        inline RE::ActorValue GetRateMultAV(std::uint32_t av)
        {
            if (av == 24) return RE::ActorValue::kHealRateMult;
            if (av == 25) return RE::ActorValue::kMagickaRateMult;
            if (av == 26) return RE::ActorValue::kStaminaRateMult;
            return RE::ActorValue::kNone;
        }

        inline float GetBaseRateFromAVO(RE::ActorValueOwner* avo, std::uint32_t av)
        {
            if (!avo) {
                return 0.0f;
            }
            if (av == 24) return avo->GetActorValue(RE::ActorValue::kHealRate);
            if (av == 25) return avo->GetActorValue(RE::ActorValue::kMagickaRate);
            if (av == 26) return avo->GetActorValue(RE::ActorValue::kStaminaRate);
            return 0.0f;
        }

        inline float GetRateOffset(Settings::ActorType type, std::uint32_t av)
        {
            if (av == 24) return Settings::HealthRateOffset(type);
            if (av == 25) return Settings::MagickaRateOffset(type);
            if (av == 26) return Settings::StaminaRateOffset(type);
            return 0.0f;
        }

        inline float GetRateMultOffset(Settings::ActorType type, std::uint32_t av)
        {
            if (av == 24) return Settings::HealthRateMultOffset(type);
            if (av == 25) return Settings::MagickaRateMultOffset(type);
            if (av == 26) return Settings::StaminaRateMultOffset(type);
            return 0.0f;
        }

        inline bool NPCPenaltyEnabledForAV(std::uint32_t av)
        {
            if (av == 25) {
                return Settings::ApplyCombatMagickaRegenMult_Global() &&
                    Settings::EnableCombatMagickaPenalty(Settings::ActorType::NPC);
            }
            if (av == 26) {
                return Settings::ApplyCombatStaminaRegenMult_Global() &&
                    Settings::EnableCombatStaminaPenalty(Settings::ActorType::NPC);
            }
            if (av == 24) {
                const bool gs =
                    Settings::ApplyCombatHealthRegenMult_Global() &&
                    Settings::EnableCombatHealthPenalty_GameSetting(Settings::ActorType::NPC);

                const bool avm =
                    Settings::ApplyCombatHealthRegenMultiplyAV_Global() &&
                    Settings::EnableCombatHealthPenalty_MultiplyAV(Settings::ActorType::NPC);

                return gs || avm;
            }
            return false;
        }

        inline float ApplyPenaltiesFixed(Settings::ActorType type, RE::ActorValueOwner* avo, std::uint32_t av, float rate, bool inCombat)
        {
            if (!inCombat) {
                return rate;
            }

            if (av == 25 &&
                Settings::ApplyCombatMagickaRegenMult_Global() &&
                Settings::EnableCombatMagickaPenalty(type)) {
                rate *= GetCombatMultForActor(type, 25);
            }

            if (av == 26 &&
                Settings::ApplyCombatStaminaRegenMult_Global() &&
                Settings::EnableCombatStaminaPenalty(type)) {
                rate *= GetCombatMultForActor(type, 26);
            }

            if (av == 24 &&
                Settings::ApplyCombatHealthRegenMult_Global() &&
                Settings::EnableCombatHealthPenalty_GameSetting(type)) {
                rate *= GetCombatMultForActor(type, 24);
            }

            if (av == 24 &&
                Settings::ApplyCombatHealthRegenMultiplyAV_Global() &&
                Settings::EnableCombatHealthPenalty_MultiplyAV(type)) {
                const float mult = avo ? avo->GetActorValue(RE::ActorValue::kCombatHealthRegenMultiply) : 1.0f;
                rate *= mult;
            }

            return rate;
        }

        inline float ApplyPenaltiesNPCOnEngineResult(RE::ActorValueOwner* avo, std::uint32_t av, float rate, bool inCombat)
        {
            if (!inCombat) {
                return rate;
            }

            const auto type = Settings::ActorType::NPC;

            if (av == 25 &&
                Settings::ApplyCombatMagickaRegenMult_Global() &&
                Settings::EnableCombatMagickaPenalty(type)) {
                rate *= GetCombatMultForActor(type, 25);
            }

            if (av == 26 &&
                Settings::ApplyCombatStaminaRegenMult_Global() &&
                Settings::EnableCombatStaminaPenalty(type)) {
                rate *= GetCombatMultForActor(type, 26);
            }

            if (av == 24 &&
                Settings::ApplyCombatHealthRegenMult_Global() &&
                Settings::EnableCombatHealthPenalty_GameSetting(type)) {
                rate *= GetCombatMultForActor(type, 24);
            }

            if (av == 24 &&
                Settings::ApplyCombatHealthRegenMultiplyAV_Global() &&
                Settings::EnableCombatHealthPenalty_MultiplyAV(type)) {
                const float mult = avo ? avo->GetActorValue(RE::ActorValue::kCombatHealthRegenMultiply) : 1.0f;
                rate *= mult;
            }

            return rate;
        }

        inline float Lerp(float a, float b, float t)
        {
            t = (std::clamp)(t, 0.0f, 1.0f);
            return a + (b - a) * t;
        }

        inline float ApplyCarryWeightScaling(RE::ActorValueOwner* avo, Settings::ActorType type, std::uint32_t av, float rate, bool inCombat)
        {
            if (!avo) {
                return rate;
            }

            if (!Settings::EnableCarryWeightPenalty()) {
                return rate;
            }

            if (!Settings::CarryWeightAffectActor(type)) {
                return rate;
            }

            if (av == 24) {
                if (!Settings::CarryWeightAffectHealth()) return rate;
            }
            else if (av == 25) {
                if (!Settings::CarryWeightAffectMagicka()) return rate;
            }
            else if (av == 26) {
                if (!Settings::CarryWeightAffectStamina()) return rate;
            }
            else {
                return rate;
            }

            const float cur = avo->GetActorValue(RE::ActorValue::kInventoryWeight);
            const float max = avo->GetActorValue(RE::ActorValue::kCarryWeight);

            if (max <= 0.0f) {
                return rate;
            }

            const float ratio = cur / max;

            const float start = Settings::CarryWeightStartRatio();
            const float full = Settings::CarryWeightFullRatio();

            float mult = 1.0f;

            // Overencumbered
            if (ratio >= 1.0f) {
                mult = Settings::CarryWeightOverencumberedMult();
            }
            else if (ratio > start && full > start) {
                const float t = (ratio - start) / (full - start);
                mult = Lerp(1.0f, Settings::CarryWeightMultAtFull(), t);
            }
            else {
                mult = 1.0f;
            }

            if (inCombat) {
                mult *= Settings::CarryWeightCombatMult();
            }

            mult = (std::clamp)(mult, 0.0f, 1.0f);

            return rate * mult;
        }


        struct Pattern
        {
            const std::uint8_t* bytes;
            const char* mask;
            std::size_t len;
        };

        std::size_t GetImageSize(std::uintptr_t moduleBase)
        {
            auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(moduleBase);
            if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE) {
                return 0;
            }

            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(moduleBase + dos->e_lfanew);
            if (!nt || nt->Signature != IMAGE_NT_SIGNATURE) {
                return 0;
            }

            return static_cast<std::size_t>(nt->OptionalHeader.SizeOfImage);
        }

        std::uintptr_t FindPatternImage(std::uintptr_t base, std::size_t size, const Pattern& p)
        {
            if (!base || !size || !p.bytes || !p.mask || p.len == 0 || size < p.len) {
                return 0;
            }

            const auto* start = reinterpret_cast<const std::uint8_t*>(base);
            const auto* end = start + size;

            for (const auto* cur = start; cur + p.len <= end; ++cur) {
                bool ok = true;
                for (std::size_t i = 0; i < p.len; ++i) {
                    if (p.mask[i] == 'x' && cur[i] != p.bytes[i]) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    return reinterpret_cast<std::uintptr_t>(cur);
                }
            }

            return 0;
        }



        // -------------------------------------------------
        // Hook
        // -------------------------------------------------

        static __m128 AVRegen_CallsiteHook(RE::Actor* actor, std::uint32_t av)
        {

            if (!actor || (av != 24 && av != 25 && av != 26)) {
                return g_engineAVRegen ? g_engineAVRegen(actor, av) : _mm_setzero_ps();
            }

            const auto type = GetActorType(actor);
            const bool isPlayer = (type == Settings::ActorType::Player);
            const bool inCombat = actor->IsInCombat();
            const bool debug = Settings::EnableDebugLogging();

            auto* avo = actor->AsActorValueOwner();
            if (!avo) {
                return g_engineAVRegen ? g_engineAVRegen(actor, av) : _mm_setzero_ps();
            }

            const bool fixedEnabled = IsFixedEnabled(type, av);


            if (!fixedEnabled && isPlayer) {
                const __m128 out = g_engineAVRegen ? g_engineAVRegen(actor, av) : _mm_setzero_ps();
                float rate = _mm_cvtss_f32(out);

                rate = ApplyCarryWeightScaling(avo, type, av, rate, inCombat);
                rate = ApplyHitSuppression(actor, type, av, rate, inCombat);

                return _mm_setr_ps(rate, 0.0f, 0.0f, 0.0f);
            }

            if (!fixedEnabled && !isPlayer) {

                const __m128 out = g_engineAVRegen ? g_engineAVRegen(actor, av) : _mm_setzero_ps();
                float rate = _mm_cvtss_f32(out);

                if (NPCPenaltyEnabledForAV(av)) {
                    rate = ApplyPenaltiesNPCOnEngineResult(avo, av, rate, inCombat);
                }
                // CarryWeight scaling (vanilla path)
                rate = ApplyCarryWeightScaling(avo, type, av, rate, inCombat);

                // Always apply hit suppression (even when penalties are disabled)
                rate = ApplyHitSuppression(actor, type, av, rate, inCombat);

                if (debug) {
                    static std::uint32_t npcDbgCounter = 0;
                    if ((++npcDbgCounter % 600) == 0) {
                        const char* avName = (av == 24) ? "Health" : (av == 25) ? "Magicka" : "Stamina";
                        SKSE::log::debug("NPC {} Vanilla rate={} combat={} penaltyEnabled={}", avName, rate, inCombat ? 1 : 0, NPCPenaltyEnabledForAV(av) ? 1 : 0);
                    }
                }

                return _mm_setr_ps(rate, 0.0f, 0.0f, 0.0f);
            }


            // Fixed path
            float rate = GetBaseRateFromAVO(avo, av);

            const float rateOffset = GetRateOffset(type, av);
            rate += rateOffset;

            float pct = 0.0f;
            float multOffset = 0.0f;

            if (AllowRateMult(av)) {
                pct = avo->GetActorValue(GetRateMultAV(av));
                multOffset = GetRateMultOffset(type, av);
                pct += multOffset;
                rate *= (pct * 0.01f);
            }

            // In fixed mode, player penalties would otherwise be lost, so we apply them here
            rate = ApplyPenaltiesFixed(type, avo, av, rate, inCombat);
            rate = ApplyCarryWeightScaling(avo, type, av, rate, inCombat);
            // Hit suppression in fixed mode
            rate = ApplyHitSuppression(actor, type, av, rate, inCombat);

            if (debug && isPlayer) {
                static std::uint32_t dbgCounter = 0;
                if ((++dbgCounter % 240) == 0) {
                    const char* avName = (av == 24) ? "Health" : (av == 25) ? "Magicka" : "Stamina";

                    if (av == 24) {
                        SKSE::log::debug(
                            "Player {} Fixed rate={} combat={} allowRateMult={} rateOffset={} rateMult={} multOffset={} hpGS={} hpAV={}",
                            avName,
                            rate,
                            inCombat ? 1 : 0,
                            AllowRateMult(av) ? 1 : 0,
                            rateOffset,
                            pct,
                            multOffset,
                            Settings::EnableCombatHealthPenalty_GameSetting(Settings::ActorType::Player) ? 1 : 0,
                            Settings::EnableCombatHealthPenalty_MultiplyAV(Settings::ActorType::Player) ? 1 : 0
                        );
                    }
                    else {
                        SKSE::log::debug(
                            "Player {} Fixed rate={} combat={} allowRateMult={} rateOffset={} rateMult={} multOffset={}",
                            avName,
                            rate,
                            inCombat ? 1 : 0,
                            AllowRateMult(av) ? 1 : 0,
                            rateOffset,
                            pct,
                            multOffset
                        );
                    }
                }
            }

            return _mm_setr_ps(rate, 0.0f, 0.0f, 0.0f);
        }
    }

    void Install()
    {
        CacheGameSettings_Internal();

        EnsureHitSinkInstalled();

        // Pattern pysigmaker:
        // \x44\x0F\x28\xC2\xE8\x00\x00\x00\x00\x0F\x28\xF0  mask: xxxxx????xxx
        static constexpr std::uint8_t kBytes[] = {
            0x44, 0x0F, 0x28, 0xC2, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x28, 0xF0
        };
        static constexpr char kMask[] = "xxxxx????xxx";

        const Pattern pat{ kBytes, kMask, sizeof(kBytes) };

        const std::uintptr_t base = REL::Module::get().base();
        const std::size_t imageSize = GetImageSize(base);

        if (!imageSize) {
            SKSE::log::critical("RegenOverhaul: could not determine image size");
            return;
        }

        const std::uintptr_t sigStart = FindPatternImage(base, imageSize, pat);
        if (!sigStart) {
            SKSE::log::critical("RegenOverhaul: AVRegen callsite pattern not found");
            return;
        }

        const std::uintptr_t callInstr = sigStart + 4;  // E8 (call rel32)

        if (*reinterpret_cast<const std::uint8_t*>(callInstr) != 0xE8) {
            SKSE::log::critical(
                "RegenOverhaul: pattern mismatch, expected CALL (E8) but got {:02X} at {:016X}",
                *reinterpret_cast<const std::uint8_t*>(callInstr),
                callInstr
            );
            return;
        }

        const std::int32_t rel = *reinterpret_cast<const std::int32_t*>(callInstr + 1);
        const std::uintptr_t target = callInstr + 5 + rel;
        g_engineAVRegen = reinterpret_cast<AVRegen_t>(target);

        SKSE::AllocTrampoline(64);
        SKSE::GetTrampoline().write_call<5>(
            callInstr,
            reinterpret_cast<std::uintptr_t>(AVRegen_CallsiteHook)
        );

        SKSE::log::debug(
            "RegenOverhaul: AVRegen callsite hook installed (sigStart={:016X} callInstr={:016X} engine={:016X})",
            sigStart,
            callInstr,
            reinterpret_cast<std::uintptr_t>(g_engineAVRegen)
        );
    }

    void RefreshGameSettings()
    {
        CacheGameSettings_Internal();
    }
}
