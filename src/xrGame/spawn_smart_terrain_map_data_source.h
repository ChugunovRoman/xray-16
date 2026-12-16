#pragma once

#include "ui/UIMapDataSource.h"

class CSpawnSmartTerrainMapDataSource final : public IMapDataSource
{
public:
    explicit CSpawnSmartTerrainMapDataSource(pcstr spawn_name = "all");

    static void StartSharedLoading(pcstr spawn_name = "all");
    // plans/optimization_mt/50z3-startup-slow-disk-io.md: the start-up. On a slow disk the loading (the whole all.spawn,
    // ~100 MB) waits for the main menu to settle (UpdateSharedLoading) or for a map that wants it (RequestData,
    // get_spawn_smart_level_name); elsewhere it starts at once, as StartSharedLoading
    static void StartSharedLoadingWhenIdle(pcstr spawn_name = "all");
    static void UpdateSharedLoading(); // main, every frame: the deferred loading starts once the menu has settled
    static void PublishSharedDataIfReady();
    static void ShutdownSharedLoading();
    // plans/addons_api_support/10-location-packs.md: the loading stops and the loaded data goes (another location
    // pack); StartSharedLoadingWhenIdle loads it again
    static void ForgetSharedLoading();
    static pcstr GetSharedSmartLevelName(pcstr smart_name, pcstr spawn_name = "all");
    // The revision of the loaded data (Lua get_spawn_smart_map_revision): 0 - not loaded yet (the start, right after a
    // switch of the location pack: ForgetSharedLoading), another number - the data of the smart terrains is there; it
    // changes when the data is loaded again. Takes the loaded data if the loading has just ended
    static u32 GetSharedRevision(pcstr spawn_name = "all");

    void SetSpawnName(pcstr spawn_name);
    pcstr GetSpawnName() const { return m_spawn_name.c_str(); }

    // plans/addons_api_support/10-location-packs.md, P6: the map of the faction editor is built on the files of the
    // location pack chosen in it - its all.spawn and its simulation configs, whatever pack is active now. "" (the
    // default) - the game data of the run: the shared loading below, untouched by the editor
    void SetGamedataRoot(pcstr gamedata_root);
    pcstr GetGamedataRoot() const { return m_gamedata_root.c_str(); }

    void Reload() override;
    void EnumeratePoints(xr_vector<SMapPointDesc>& out) const override;
    u32 GetDataRevision() const override;
    bool GetFocusLevel(shared_str& outLevel) const override;
    bool UpdatePointVisual(u32 logical_id, pcstr owner_faction, pcstr icon_texture) override;
    void RequestData() override; // 50z3: a shown map - a deferred loading starts now
    bool SetSmartType(u32 logical_id, pcstr type);
    bool SetPointHintText(u32 logical_id, pcstr hint_text);
    void ClearExternalSmarts();
    u32 AddExternalSmart(pcstr name, pcstr level, const Fvector& position, pcstr type, pcstr owner, pcstr title);
    const SMapPointDesc* ExternalSmart(u32 logical_id) const;

private:
    // Per-window additions never enter the shared all.spawn cache of another location pack or menu.
    // Spawn vertex ids are 16-bit. Keep the high range separate, including during async map loading.
    static constexpr u32 externalBase = 0x40000000u;
    xr_vector<SMapPointDesc> m_external;
    xr_map<shared_str, std::pair<shared_str, u32>> m_emptyIcons;
    void ApplyExternalIcon(SMapPointDesc& point);
    u32 m_externalRevision = 0;
    shared_str m_spawn_name;
    shared_str m_gamedata_root; // "" - the game data of the run; a root - the pack of the faction editor (P6)
};
