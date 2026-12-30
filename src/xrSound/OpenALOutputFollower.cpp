#include "stdafx.h"

#include "OpenALOutputFollower.h"

#if defined(XR_OPENAL_OUTPUT_FOLLOWER)

#include "xrCore/Threading/ThreadUtil.h"

#include <chrono>

namespace
{
// A connected device brings several changes in a row, and is not always ready at the first one
constexpr auto SETTLE_TIME = std::chrono::milliseconds(300);
constexpr auto RETRY_TIME = std::chrono::milliseconds(700);
constexpr int MAX_ATTEMPTS = 6;
} // namespace

OpenALOutputFollower::OpenALOutputFollower()
{
    if (!alcIsExtensionPresent(nullptr, "ALC_SOFT_system_events") ||
        !alcIsExtensionPresent(nullptr, "ALC_SOFT_reopen_device"))
    {
        Log("! SOUND: OpenAL: this library can't move the sound to another device; it will need a restart of the game.");
        return;
    }

    m_reopen = reinterpret_cast<LPALCREOPENDEVICESOFT>(alcGetProcAddress(nullptr, "alcReopenDeviceSOFT"));
    m_event_control = reinterpret_cast<LPALCEVENTCONTROLSOFT>(alcGetProcAddress(nullptr, "alcEventControlSOFT"));
    m_event_callback = reinterpret_cast<LPALCEVENTCALLBACKSOFT>(alcGetProcAddress(nullptr, "alcEventCallbackSOFT"));
    if (!m_reopen || !m_event_control || !m_event_callback)
    {
        m_reopen = nullptr;
        return;
    }

    constexpr ALCenum event = ALC_EVENT_TYPE_DEFAULT_DEVICE_CHANGED_SOFT;
    m_event_callback(&OpenALOutputFollower::OnSystemEvent, this);
    m_event_control(1, &event, ALC_TRUE);
}

OpenALOutputFollower::~OpenALOutputFollower()
{
    if (m_reopen)
    {
        // OpenAL Soft calls back under its own lock: after this no call is running, and none will come
        constexpr ALCenum event = ALC_EVENT_TYPE_DEFAULT_DEVICE_CHANGED_SOFT;
        m_event_control(1, &event, ALC_FALSE);
        m_event_callback(nullptr, nullptr);
    }
    {
        std::lock_guard lock(m_lock);
        m_stop = true;
    }
    m_wake.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

void OpenALOutputFollower::Start(ALCdevice* device)
{
    if (!m_reopen || m_thread.joinable())
        return;
    m_device = device;
    if (pcstr name = alcGetString(device, ALC_ALL_DEVICES_SPECIFIER))
        xr_strcpy(m_current, xr_strlen(name) < sizeof(m_current) ? name : "");
    m_thread = Threading::RunThread("Sound output", &OpenALOutputFollower::ThreadProc, this);
}

void OpenALOutputFollower::SetPinned(pcstr name)
{
    {
        std::lock_guard lock(m_lock);
        xr_strcpy(m_pinned, name ? name : "");
    }
    Request();
}

bool OpenALOutputFollower::IsConnected(pcstr name)
{
    // the list: each name ends with a zero, the list - with an empty name
    pcstr devices = alcGetString(nullptr, ALC_ALL_DEVICES_SPECIFIER);
    for (; devices && *devices; devices += xr_strlen(devices) + 1)
    {
        if (xr_strcmp(devices, name) == 0)
            return true;
    }
    return false;
}

void ALC_APIENTRY OpenALOutputFollower::OnSystemEvent(ALCenum event, ALCenum device_type, ALCdevice* /*device*/,
    ALCsizei /*length*/, const ALCchar* /*message*/, void* self) ALC_API_NOEXCEPT17
{
    // A thread of CoreAudio. No OpenAL calls here
    if (event == ALC_EVENT_TYPE_DEFAULT_DEVICE_CHANGED_SOFT && device_type == ALC_PLAYBACK_DEVICE_SOFT)
        static_cast<OpenALOutputFollower*>(self)->Request();
}

void OpenALOutputFollower::Request()
{
    {
        std::lock_guard lock(m_lock);
        m_requested = true;
    }
    m_wake.notify_all();
}

void OpenALOutputFollower::ThreadProc()
{
    const auto woken = [this] { return m_requested || m_stop; };

    std::unique_lock lock(m_lock);
    int attempts = 0; // failed ones in a row; 0 = nothing to repeat
    while (!m_stop)
    {
        if (attempts == 0)
            m_wake.wait(lock, woken);
        else if (m_wake.wait_for(lock, RETRY_TIME, woken))
            attempts = 0; // another change: count anew

        while (m_requested && !m_stop)
        {
            m_requested = false;
            m_wake.wait_for(lock, SETTLE_TIME, woken);
        }
        if (m_stop)
            break;

        string256 pinned;
        xr_strcpy(pinned, m_pinned);
        lock.unlock();

        const bool use_pinned = pinned[0] && IsConnected(pinned);
        // A picked device which is in use and still there: the system output does not matter
        const bool done = (use_pinned && attempts == 0 && xr_strcmp(pinned, m_current) == 0) ||
            Move(use_pinned ? pinned : nullptr);

        lock.lock();
        if (done)
            attempts = 0;
        else if (++attempts >= MAX_ATTEMPTS)
        {
            Log("! SOUND: OpenAL: Failed to move the sound to another device.");
            attempts = 0;
        }
    }
}

bool OpenALOutputFollower::Move(pcstr name)
{
    if (!m_reopen(m_device, name, nullptr))
        return false; // still on the previous device

    ALCint connected = ALC_FALSE;
    alcGetIntegerv(m_device, ALC_CONNECTED, 1, &connected);
    if (!connected) // opened, but did not start
        return false;

    pcstr current = alcGetString(m_device, ALC_ALL_DEVICES_SPECIFIER);
    xr_strcpy(m_current, current && xr_strlen(current) < sizeof(m_current) ? current : "");
    Msg("SOUND: Output moved to %s", m_current);
    return true;
}

#endif // XR_OPENAL_OUTPUT_FOLLOWER
