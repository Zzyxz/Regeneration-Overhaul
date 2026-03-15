// Main.cpp
#include <SKSE/SKSE.h>
#include "Hooks.h"
#include "Settings.h"

namespace
{
    class ReloadIniEventSink final : public RE::BSTEventSink<SKSE::ModCallbackEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(
            const SKSE::ModCallbackEvent* ev,
            RE::BSTEventSource<SKSE::ModCallbackEvent>*)
        {
            if (!ev) {
                return RE::BSEventNotifyControl::kContinue;
            }

            if (ev->eventName == "RegenOverhaul_ReloadIni") {
                Settings::Load();

                // LogLevel kann sich durch EnableDebugLogging ändern
                if (Settings::EnableDebugLogging()) {
                    spdlog::set_level(spdlog::level::debug);
                    spdlog::flush_on(spdlog::level::debug);
                    logs::info("RegenOverhaul: logging level: DEBUG");
                }
                else {
                    spdlog::set_level(spdlog::level::info);
                    spdlog::flush_on(spdlog::level::info);
                    logs::info("RegenOverhaul: logging level: INFO");
                }

                Hooks::RefreshGameSettings();

                Settings::LogOverrideSummary();

                logs::info("RegenOverhaul: INI reloaded via SendModEvent");
            }

            return RE::BSEventNotifyControl::kContinue;
        }
    };

    static ReloadIniEventSink g_reloadSink;
    static std::atomic<bool> g_reloadSinkInstalled{ false };

    inline void EnsureReloadSinkInstalled()
    {
        if (g_reloadSinkInstalled.load(std::memory_order_relaxed)) {
            return;
        }

        auto* src = SKSE::GetModCallbackEventSource();
        if (!src) {
            return;
        }

        bool expected = false;
        if (!g_reloadSinkInstalled.compare_exchange_strong(expected, true, std::memory_order_relaxed)) {
            return;
        }

        src->AddEventSink(&g_reloadSink);
        logs::info("RegenOverhaul: ReloadIni ModEvent sink installed");
    }

    void OnMessage(SKSE::MessagingInterface::Message* msg)
    {
        if (!msg) {
            return;
        }

        if (msg->type == SKSE::MessagingInterface::kDataLoaded) {
            Hooks::Install();
            EnsureReloadSinkInstalled();
            logs::info("RegenOverhaul: init done (DataLoaded)");
        }
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
    SKSE::Init(a_skse);

    Settings::Load();

    auto* messaging = SKSE::GetMessagingInterface();
    if (messaging) {
        messaging->RegisterListener(OnMessage);
        logs::info("RegenOverhaul: registered DataLoaded listener");
    }
    else {
        logs::warn("RegenOverhaul: no messaging interface");
    }

    Settings::LogOverrideSummary();
    return true;
}
