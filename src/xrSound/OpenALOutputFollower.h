#pragma once

#if defined(XR_OPENAL_OUTPUT_FOLLOWER)

#include <condition_variable>
#include <mutex>
#include <thread>

#include <al.h>
#include <alc.h>
#include <alext.h>

// macOS: moves the opened OpenAL device to another output while the game runs. An OpenAL Soft device stays on the
// CoreAudio device it was opened on, so without this the game kept playing to the speakers after the headphones were
// connected (and to nowhere after they were disconnected) until a restart.
// The sources, the buffers and the context survive the move (ALC_SOFT_reopen_device). It is done on an own thread:
// opening a Bluetooth device may take long, and the output must follow in the menu, on a pause and on a level load too.
class OpenALOutputFollower
{
public:
    // Subscribes to the changes of the system output. They are remembered from here, and handled after Start()
    OpenALOutputFollower();
    ~OpenALOutputFollower();

    void Start(ALCdevice* device);

    // The device the player picked, nullptr = the system output. A picked device which is not connected is replaced
    // with the system output until it is back
    void SetPinned(pcstr name);

    // Reads the list of the connected devices anew
    static bool IsConnected(pcstr name);

private:
    static void ALC_APIENTRY OnSystemEvent(ALCenum event, ALCenum device_type, ALCdevice* device, ALCsizei length,
        const ALCchar* message, void* self) ALC_API_NOEXCEPT17;

    void Request();
    void ThreadProc();
    bool Move(pcstr name);

    LPALCREOPENDEVICESOFT m_reopen{};
    LPALCEVENTCONTROLSOFT m_event_control{};
    LPALCEVENTCALLBACKSOFT m_event_callback{};

    ALCdevice* m_device{};
    string256 m_current{}; // the output in use; the thread's own after Start()

    std::mutex m_lock; // everything below
    std::condition_variable m_wake;
    string256 m_pinned{};
    bool m_requested{};
    bool m_stop{};

    std::thread m_thread;
};

#endif // XR_OPENAL_OUTPUT_FOLLOWER
