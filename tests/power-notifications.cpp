// Read the guest's actual power status and the initial notifications delivered
// by the system. No power plans or device settings are changed.
#define WIN32_LEAN_AND_MEAN
#define INITGUID
#include <windows.h>
#include <powrprof.h>
#include <powersetting.h>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace {
static_assert(offsetof(SYSTEM_POWER_CAPABILITIES, SystemBatteriesPresent) == 30);
static_assert(sizeof(SYSTEM_POWER_CAPABILITIES) == 76);

// The MinGW headers used by the probes declare the callback API but not
// DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS or GUID_POWER_SAVING_STATUS.
constexpr DWORD notifyCallback = 2;
struct Subscription {
    ULONG (CALLBACK *callback)(void*, ULONG, void*);
    void* context;
};
constexpr GUID saver = {0xe00958c0, 0xc213, 0x4ace, {0xac, 0x77, 0xfe, 0xcc, 0xed, 0x2e, 0xee, 0xa5}};
struct Watch {
    const GUID* guid;
    const char* name;
    DWORD maximum;
    volatile LONG calls = 0, value = -1, invalid = 0;
    Subscription subscription{};
    HPOWERNOTIFY handle{};
};

HANDLE changed;

ULONG CALLBACK change(void* context, ULONG event, void* data)
{
    auto& w = *static_cast<Watch*>(context);
    const auto* s = static_cast<POWERBROADCAST_SETTING*>(data);
    DWORD v = 0;
    if (event != PBT_POWERSETTINGCHANGE || !s || s->DataLength != sizeof(v) ||
        std::memcmp(&s->PowerSetting, w.guid, sizeof(GUID))) {
        InterlockedIncrement(&w.invalid);
        return ERROR_INVALID_DATA;
    }
    std::memcpy(&v, s->Data, sizeof(v));
    if (v > w.maximum) InterlockedIncrement(&w.invalid);
    const LONG last = InterlockedExchange(&w.value, static_cast<LONG>(v));
    InterlockedIncrement(&w.calls);
    if (last >= 0 && last != static_cast<LONG>(v)) SetEvent(changed);
    return ERROR_SUCCESS;
}

Watch settings[] = {
    {&GUID_ACDC_POWER_SOURCE, "source", 2},
    {&GUID_BATTERY_PERCENTAGE_REMAINING, "percent", 100},
    {&GUID_CONSOLE_DISPLAY_STATE, "display", 2},
    {&GUID_SESSION_DISPLAY_STATUS, "session", 2},
    {&GUID_MONITOR_POWER_ON, "monitor", 1},
    {&saver, "saver", 1},
    {&GUID_ACDC_POWER_SOURCE, "source2", 2}
};

LONG read(volatile LONG& v)
{
    return InterlockedCompareExchange(&v, 0, 0);
}

bool consistent()
{
    // An update may arrive between the three queries. Allow the remaining
    // callbacks to report it before comparing the final snapshot.
    SYSTEM_POWER_STATUS status{};
    SYSTEM_BATTERY_STATE battery{};
    SYSTEM_POWER_CAPABILITIES caps{};
    bool match = false;
    for (unsigned step = 0; step < 100; ++step) {
        bool ready = true;
        for (auto& w : settings) ready &= read(w.calls) > 0;
        if (ready && GetPwrCapabilities(&caps) && GetSystemPowerStatus(&status) &&
            !CallNtPowerInformation(SystemBatteryState, nullptr, 0, &battery, sizeof(battery))) {
            match = caps.SystemBatteriesPresent == battery.BatteryPresent &&
                    status.ACLineStatus == battery.AcOnLine &&
                    read(settings[0].value) == (battery.AcOnLine ? 0 : 1) &&
                    read(settings[0].value) == read(settings[6].value);
            if (battery.BatteryPresent) {
                match &= battery.MaxCapacity && battery.RemainingCapacity <= battery.MaxCapacity &&
                         status.BatteryLifePercent <= 100 && read(settings[1].value) == status.BatteryLifePercent;
            } else {
                match &= battery.AcOnLine && (status.BatteryFlag & BATTERY_FLAG_NO_BATTERY);
            }
            if (match) break;
        }
        Sleep(25);
    }
    std::printf("present=%u capabilities=%u ac=%u line=%u percent=%u charging=%u discharging=%u\n",
                battery.BatteryPresent, caps.SystemBatteriesPresent, battery.AcOnLine, status.ACLineStatus,
                status.BatteryLifePercent, battery.Charging, battery.Discharging);
    return match;
}
}

int main(int argc, char** argv)
{
    const bool watch = argc == 2 && !std::strcmp(argv[1], "--watch");
    if (argc != 1 && !watch) return 2;
    changed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!changed) return 3;
    bool ok = true;
    for (auto& w : settings) {
        w.subscription = {change, &w};
        const DWORD err = PowerSettingRegisterNotification(w.guid, notifyCallback, &w.subscription, &w.handle);
        if (err || !w.handle) {
            std::printf("register %s failed %lu\n", w.name, err);
            ok = false;
        }
    }
    ok &= consistent();
    if (watch && ok) {
        std::puts("Waiting up to ten minutes for a change in power or display state");
        std::fflush(stdout);
        if (WaitForSingleObject(changed, 600000) != WAIT_OBJECT_0) {
            std::puts("No change observed");
            ok = false;
        } else {
            ok = consistent();
        }
    }
    for (auto& w : settings) {
        const DWORD err = w.handle ? PowerSettingUnregisterNotification(w.handle) : ERROR_INVALID_HANDLE;
        std::printf("%s calls=%ld value=%ld invalid=%ld unregister=%lu\n",
                    w.name, read(w.calls), read(w.value), read(w.invalid), err);
        ok &= !err && read(w.calls) > 0 && !read(w.invalid);
    }
    CloseHandle(changed);
    if (ok) std::puts("POWER_NOTIFICATIONS_OK");
    return ok ? 0 : 1;
}
