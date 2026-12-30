#include "stdafx.h"

#include "SoundRender_CoreA.h"

XRSOUND_API u32 snd_device_id = u32(-1);

ISoundScene* DefaultSoundScene{};

void CSoundManager::CreateDevicesList()
{
    ZoneScoped;

    static bool noSound = strstr(Core.Params, "-nosound");

    SoundRender = xr_new<CSoundRender_CoreA>(*this);

    if (!noSound)
        SoundRender->_initialize_devices_list();

    if (!SoundRender->bPresent)
        soundDevices.emplace_back(nullptr, -1);

    GEnv.Sound = SoundRender;
}

void CSoundManager::Create()
{
    ZoneScoped;

    if (SoundRender->bPresent)
    {
        env_load();
        SoundRender->_initialize();
    }
}

#if defined(XR_OPENAL_OUTPUT_FOLLOWER)
bool CSoundManager::SelectDevice(pcstr name)
{
    const size_t prefix = xr_strlen(SND_DEVICE_PINNED);
    const bool saved_choice = strncmp(name, SND_DEVICE_PINNED, prefix) == 0;
    if (saved_choice)
        name += prefix;
    if (xr_strlen(name) >= sizeof(pinnedDevice))
        return false;

    if (!SoundRender || !SoundRender->bReady)
    {
        // user.ltx: the list of the devices is still being made on another thread. Create() looks the name up
        xr_strcpy(pinnedDevice, saved_choice ? name : "");
        return true;
    }

    xr_token selected{nullptr, -1};
    if (xr_stricmp(name, SND_DEVICE_SYSTEM) != 0)
    {
        const auto it = std::find_if(soundDevices.begin(), soundDevices.end(),
            [name](const xr_token& token) { return token.name && xr_stricmp(token.name, name) == 0; });
        if (it == soundDevices.end())
            return false;
        selected = *it;
    }
    if (snd_device_id == u32(selected.id))
        return true; // the options save it on every "Accept"

    snd_device_id = u32(selected.id);
    xr_strcpy(pinnedDevice, selected.name ? selected.name : "");
    SoundRender->select_output(pinnedDevice);
    return true;
}
#endif

void CSoundManager::Destroy()
{
    ZoneScoped;

    GEnv.Sound = nullptr;

    SoundRender->_clear();
    xr_delete(SoundRender);

    env_unload();

    for (auto& token : soundDevices)
    {
        pstr tokenName = const_cast<pstr>(token.name);
        xr_free(tokenName);
    }
    soundDevices.clear();
}

bool CSoundManager::IsSoundEnabled() const
{
    return SoundRender && SoundRender->bPresent;
}

void CSoundManager::env_load()
{
    string_path fn;
    if (FS.exist(fn, "$game_data$", SNDENV_FILENAME))
    {
        soundEnvironment = xr_new<SoundEnvironment_LIB>();
        soundEnvironment->Load(fn);
    }
}

void CSoundManager::env_unload()
{
    if (soundEnvironment)
        soundEnvironment->Unload();
    xr_delete(soundEnvironment);
}

SoundEnvironment_LIB* CSoundManager::get_env_library() const
{
    return soundEnvironment;
}

void CSoundManager::refresh_env_library()
{
    env_unload();
    env_load();
    SoundRender->env_apply();
}
