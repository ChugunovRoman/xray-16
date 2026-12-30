#include "stdafx.h"
#pragma hdrstop

#include "SoundRender_CoreA.h"
#include "SoundRender_TargetA.h"
#include "OpenALDeviceList.h"
#include "OpenALOutputFollower.h"
#include "SoundRender_EffectsA_EAX.h"

CSoundRender_CoreA::CSoundRender_CoreA(CSoundManager& p)
    : CSoundRender_Core(p)
{
    pDevice = nullptr;
    pDeviceList = nullptr;
    pContext = nullptr;
}

void CSoundRender_CoreA::_restart() { inherited::_restart(); }

void CSoundRender_CoreA::_initialize_devices_list()
{
    pDeviceList = xr_new<ALDeviceList>();

    if (0 == pDeviceList->GetNumDevices())
    {
        Log("! SOUND: OpenAL: No sound devices found.");
        bPresent = false;
        xr_delete(pDeviceList);
    }
    bPresent = true;
}

#if defined(XR_OPENAL_OUTPUT_FOLLOWER)
void CSoundRender_CoreA::open_output()
{
    m_follower = xr_new<OpenALOutputFollower>(); // before the device: no change of the output is missed

    cpcstr pinned = Parent.GetPinnedDevice();
    snd_device_id = u32(-1);
    if (pinned[0])
    {
        auto& tokens = Parent.GetDevicesList(); // the last one is the end of the list
        const auto it = std::find_if(tokens.begin(), tokens.end(),
            [pinned](const xr_token& token) { return token.name && xr_strcmp(token.name, pinned) == 0; });
        if (it != tokens.end())
            snd_device_id = it->id;
        else
        {
            // Not connected now. It stays the player's choice: in the options, in user.ltx, and when it is back
            snd_device_id = u32(tokens.size());
            tokens.emplace(tokens.end() - 1, xr_strdup(pinned), int(snd_device_id));
        }
        m_follower->SetPinned(pinned);

        if (OpenALOutputFollower::IsConnected(pinned))
            pDevice = alcOpenDevice(pinned);
    }
    if (!pDevice)
        pDevice = alcOpenDevice(nullptr);
    if (pDevice)
        Msg("SOUND: Selected device is %s%s", alcGetString(pDevice, ALC_ALL_DEVICES_SPECIFIER),
            pinned[0] ? "" : " (system default)");
}

void CSoundRender_CoreA::select_output(pcstr pinned_device)
{
    if (m_follower)
        m_follower->SetPinned(pinned_device);
}
#endif

void CSoundRender_CoreA::_initialize()
{
    ZoneScoped;

    if (!pDeviceList)
    {
        VERIFY2(pDeviceList, "Probably incorrect initialization order. Make sure to call _initialize_devices_list() first.");
        bPresent = false;
        return;
    }

#if defined(XR_OPENAL_OUTPUT_FOLLOWER)
    open_output();
#else
    pDeviceList->SelectBestDevice();
    R_ASSERT(snd_device_id >= 0 && snd_device_id < pDeviceList->GetNumDevices());
    const ALDeviceDesc& deviceDesc = pDeviceList->GetDeviceDesc(snd_device_id);

    // OpenAL device
    pDevice = alcOpenDevice(deviceDesc.name);
#endif
    if (!pDevice)
    {
        Log("! SOUND: OpenAL: Failed to create device.");
        bPresent = false;
        return;
    }

    // Get the device specifier.
    //const ALCchar* deviceSpecifier = alcGetString(pDevice, ALC_DEVICE_SPECIFIER);

    // Create context
    pContext = alcCreateContext(pDevice, nullptr);
    if (!pContext)
    {
        Log("! SOUND: OpenAL: Failed to create context.");
        bPresent = FALSE;
        alcCloseDevice(pDevice);
        pDevice = nullptr;
        return;
    }

    // clear errors
    alGetError();
    alcGetError(pDevice);

    // Set active context
    AC_CHK(alcMakeContextCurrent(pContext));

    // initialize listener
    A_CHK(alListener3f(AL_POSITION, 0.f, 0.f, 0.f));
    A_CHK(alListener3f(AL_VELOCITY, 0.f, 0.f, 0.f));
    Fvector orient[2] = {{0.f, 0.f, 1.f}, {0.f, 1.f, 0.f}};
    A_CHK(alListenerfv(AL_ORIENTATION, (const ALfloat*)&orient[0].x));
    A_CHK(alListenerf(AL_GAIN, 1.f));

    supports_float_pcm = alIsExtensionPresent("AL_EXT_FLOAT32")  // first is OpenAL Soft,
                      || alIsExtensionPresent("AL_EXT_float32"); // second is macOS

    supports_float_pcm &= psSoundFlags.test(ss_UseFloat32);

#if defined(XR_HAS_EAX)
    // Check for EAX extension
    if (deviceDesc.props.eax && !m_effects)
    {
        m_effects = xr_new<CSoundRender_EffectsA_EAX>();
        if (!m_effects->initialized())
        {
            Log("SOUND: OpenAL: Failed to initialize EAX.");
            xr_delete(m_effects);
        }
    }
#endif
    inherited::_initialize();

#if defined(XR_OPENAL_OUTPUT_FOLLOWER)
    m_follower->Start(pDevice);
#endif

    // Pre-create targets
    CSoundRender_Target* T = nullptr;
    for (u32 tit = 0; tit < u32(psSoundTargets); tit++)
    {
        T = xr_new<CSoundRender_TargetA>();
        if (T->_initialize())
        {
            s_targets.emplace_back(T);
        }
        else
        {
            Log("! SOUND: OpenAL: Max targets - ", tit);
            T->_destroy();
            xr_delete(T);
            break;
        }
    }
}

void CSoundRender_CoreA::set_master_volume(float f)
{
    if (bPresent)
        A_CHK(alListenerf(AL_GAIN, f));
}

void CSoundRender_CoreA::_clear()
{
#if defined(XR_OPENAL_OUTPUT_FOLLOWER)
    xr_delete(m_follower); // its thread uses pDevice
#endif
    inherited::_clear();
    xr_delete(m_effects);
    // remove targets
    for (auto& T : s_targets)
    {
        T->_destroy();
        xr_delete(T);
    }
    s_targets.clear();
    // Reset the current context to NULL.
    alcMakeContextCurrent(nullptr);
    // Release the context and the device.
    alcDestroyContext(pContext);
    pContext = nullptr;
    alcCloseDevice(pDevice);
    pDevice = nullptr;
    xr_delete(pDeviceList);
}

void CSoundRender_CoreA::update_listener(const Fvector& P, const Fvector& D, const Fvector& N, const Fvector& R, float dt)
{
    inherited::update_listener(P, D, N, R, dt);

    const auto listener = Listener.ToRHS();

    A_CHK(alListener3f(AL_POSITION, listener.position.x, listener.position.y, listener.position.z));
    A_CHK(alListener3f(AL_VELOCITY, 0.f, 0.f, 0.f));
    A_CHK(alListenerfv(AL_ORIENTATION, &listener.orientation[0].x));
}
