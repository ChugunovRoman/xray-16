#include "pch_script.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "UIGameCustom.h"
#include "Level.h"
#include "ui/UIXmlInit.h"
#include "xrUICore/Static/UIStatic.h"
#include "xrUICore/XML/UITextureMaster.h"
#include "xrEngine/Render.h"
#include "Common/object_broker.h"

#include "InventoryOwner.h"
#include "ui/UIActorMenu.h"
#include "ui/UIPdaWnd.h"
#include "ui/UIMainIngameWnd.h"
#include "ui/UIMessagesWindow.h"
#include "ui/UIHudStatesWnd.h"
#include "Actor.h"
#include "bodycam_motion.h"
#include "addon_slots.h"
#include "xrUICore/FontManager/FontManager.h"
#include "xrUICore/ui_base.h"
#include "xrScriptEngine/script_engine.hpp"
#include "Inventory.h"
#include "MutantEvolution.h"
#include "CommandMode.h"
#include "game_cl_base.h"

#include "ui/UICellItem.h" //Alundaio
//#include "script_game_object.h" //Alundaio

EGameIDs ParseStringToGameType(const char* str);

struct predicate_find_stat
{
    const char* id;
    predicate_find_stat(const char* id) { this->id = id; }
    bool operator()(StaticDrawableWrapper* s) { return s->m_name == id; }
};

CUIGameCustom::CUIGameCustom()
{
    MsgConfig = nullptr;
    ActorMenu = nullptr;
    PdaMenu = nullptr;
    Window = nullptr;
    UIMainIngameWnd = nullptr;
    m_pMessagesWnd = nullptr;
    ShowGameIndicators(true);
    ShowCrosshair(true);

    InventoryUtilities::CreateShaders();
}

bool g_b_ClearGameCaptions = false;

CUIGameCustom::~CUIGameCustom()
{
    // The Lua wrapper cache: the wrapper leaves the Lua registry (on the next cached pass, under Lua); a script that still
    // holds it keeps a dangling wrapper, as with the uncached ones
    xray::script_wrapper_cache::Release(m_lua_wrapper);

    InventoryUtilities::DestroyShaders();

    xr_delete(m_pHudOverlay);
    delete_data(CustomStatics);
    g_b_ClearGameCaptions = false;
}

void CUIGameCustom::OnUIReset()
{
    InventoryUtilities::DestroyShaders();
    InventoryUtilities::CreateShaders();
}

void CUIGameCustom::OnFrame()
{
    // P19b (14-spike-instrumentation.md): the game UI update, once a frame from Device.seqFrame (CHUDManager::
    // OnConnected), hud/ui and its parts hud/ui/* (dialogs: ui/dialog/game)
    PERF_STAGE("hud/ui", hud_ui);
    GW_FRAME_PHASE(Ui); // 50z5-extra-diagnostics.md: the "ui" phase of the frame report (out of "fm")
    CDialogHolder::OnFrame();
    {
        ZoneScopedN("hud/ui/statics");
        PERF_SCOPE(hud_ui_statics);
        for (auto item : CustomStatics)
            item->Update();
        auto comparer = [](
            const StaticDrawableWrapper* s1, const StaticDrawableWrapper* s2) { return s1->IsActual() > s2->IsActual(); };
        std::sort(CustomStatics.begin(), CustomStatics.end(), comparer);
        while (!CustomStatics.empty() && !CustomStatics.back()->IsActual())
        {
            delete_data(CustomStatics.back());
            CustomStatics.pop_back();
        }
        if (g_b_ClearGameCaptions)
        {
            delete_data(CustomStatics);
            g_b_ClearGameCaptions = false;
        }
    }
    {
        ZoneScopedN("hud/ui/window");
        PERF_SCOPE(hud_ui_window);
        Window->Update();
    }
    // Actor binder callbacks are scheduled, not per render frame. Drive the ECG from the UI clock.
    if(gw_bodycam_motion::hud_active())
    {
        luabind::functor<void> update;
        if(GEnv.ScriptEngine->functor("gw_bodycam_hud.frame_update",update))update();
    }
    // HUD animations use the render-frame clock, independently of scheduled actor updates.
    if (aurelius_hud_active() && g_pGameLevel && g_pGameLevel->bReady
        && !load_screen_renderer.IsActive() && g_loading_events.empty())
    {
        luabind::functor<void> update;
        if (GEnv.ScriptEngine->functor("gw_aurelius_hud.frame_update", update)) update();
    }
    // update windows
    if (GameIndicatorsShown() && psHUD_Flags.is(HUD_DRAW | HUD_DRAW_RT))
    {
        ZoneScopedN("hud/ui/main_wnd");
        PERF_SCOPE(hud_ui_main_wnd);
        UIMainIngameWnd->Update();
    }
    else if (command_mode::active())
        UIMainIngameWnd->UpdateZoneMap();
    {
        ZoneScopedN("hud/ui/messages");
        PERF_SCOPE(hud_ui_messages);
        m_pMessagesWnd->Update();
    }
}

void CUIGameCustom::Render()
{
    // The challenge owns its HUD from the moment it starts loading a level.
    // Its HUD and the level-change confirmation both render as dialogs.
    if (mutant_evolution::prepared())
    {
        // A possessed human uses the ordinary live HUD in addition to the
        // evolution control timer. The mutant eye and mutant GPS remain dialog-
        // owned; neither this branch nor native indicators draw during transit.
        auto* actor=g_pGameLevel && g_pGameLevel->bReady?smart_cast<CActor*>(Level().CurrentViewEntity()):nullptr;
        const bool human=actor && mutant_evolution::weapon_body(*actor) &&
            !mutant_evolution::controller_transition();
        if (human && !Device.Paused() && !TopInputReceiver())
        {
            // Evolution's early return must still draw the real borrowed weapon's
            // normal optical HUD, without drawing a second GL-native overlay.
            if (actor->HUDview() && psHUD_Flags.is(HUD_WEAPON | HUD_WEAPON_RT | HUD_WEAPON_RT2))
            {
                const float overlayAlpha = GEnv.Render->GetHudOverlayAlpha();
                if (!GEnv.Render->CompositeHudOverlayNative() &&
                    GEnv.Render->IsHudOverlayActive() && overlayAlpha > 0.01f)
                {
                    if (!m_pHudOverlay)
                    {
                        m_pHudOverlay = xr_new<CUIStatic>("HUD overlay scope");
                        m_pHudOverlay->SetWndRect(Frect().set(0.f, 0.f, UI_BASE_WIDTH, UI_BASE_HEIGHT));
                        m_pHudOverlay->SetStretchTexture(true);
                        m_pHudOverlay->InitTexture("$user$hud_overlay", false);
                    }
                    const u32 alphaByte = (u32)(overlayAlpha * 255.f);
                    m_pHudOverlay->SetTextureColor((alphaByte << 24) | 0x00FFFFFF);
                    m_pHudOverlay->Draw();
                }
                auto* item = actor->inventory().ActiveItem();
                if (item && item->render_item_ui_query())
                    item->render_item_ui();
            }
            if (GameIndicatorsShown() && psHUD_Flags.is(HUD_DRAW | HUD_DRAW_RT))
                UIMainIngameWnd->Draw();
        }
        DoRenderDialogs();
        return;
    }

    CActor* bodycamActor=smart_cast<CActor*>(Level().CurrentViewEntity());
    const bool bodycam=gw_bodycam_motion::hud_active();
    const bool bodycamDead=bodycam && bodycamActor && !bodycamActor->g_Alive();
    const bool bodycamHide=bodycam && (!bodycamActor || bodycamDead || TopInputReceiver() || Device.Paused());
    for (StaticDrawableWrapper* item : CustomStatics)
    {
        const char* name=item->m_name.c_str();
        const bool smartCapture = 0 == strncmp(name, "cs_smart_capture_", sizeof("cs_smart_capture_") - 1);
        const bool own=0==xr_strcmp(name,"gw_bodycam_vitals") || smartCapture;
        if(!bodycamDead && !(bodycamHide && own))item->Draw();
    }
    Window->Draw();

    // HUD overlay scope (g_3d_scopes 3): live HUD snapshot composited over the world, below
    // indicators/dialogs.
    // GL blends the overlay over the backbuffer natively (CRender::CompositeHudOverlay, called from
    // Level::OnRender before RenderUI) with explicit stencil/blend/depth state, avoiding the UI quad's
    // inherited stencil-gate and the D3D-vs-FBO Y-orientation mismatch (the "hud\default" shader =
    // stub_notransform_t.vs inverts NDC-Y for DDS uploads, which flips the FBO overlay an extra time).
    // When the backend composites natively, drawing the UI quad here too would stack a SECOND, upside-
    // down HUD over the native one (the "two HUDs / see-through where they cross" bug), so it is drawn
    // only on backends that still rely on the UI-layer composite (DX11 today).
    // USE_OGL is a render-layer private macro (not defined in xrGame), so the check is runtime, not
    // preprocessor.
    const float overlayAlpha = GEnv.Render->GetHudOverlayAlpha();
    if (!bodycamHide && !GEnv.Render->CompositeHudOverlayNative() &&
        GEnv.Render->IsHudOverlayActive() && overlayAlpha > 0.01f)
    {
        if (!m_pHudOverlay)
        {
            m_pHudOverlay = xr_new<CUIStatic>("HUD overlay scope");
            m_pHudOverlay->SetWndRect(Frect().set(0.f, 0.f, UI_BASE_WIDTH, UI_BASE_HEIGHT));
            m_pHudOverlay->SetStretchTexture(true);
            m_pHudOverlay->InitTexture("$user$hud_overlay", false);
        }
        // ABGR format: alpha in high byte, white RGB.
        const u32 alphaByte = (u32)(overlayAlpha * 255.f);
        m_pHudOverlay->SetTextureColor((alphaByte << 24) | 0x00FFFFFF);
        m_pHudOverlay->Draw();
    }

    CEntity* pEntity = smart_cast<CEntity*>(Level().CurrentEntity());
    if (pEntity)
    {
        CActor* pActor = smart_cast<CActor*>(pEntity);
        if (!bodycamHide && pActor && pActor->HUDview() && pActor->g_Alive() &&
            psHUD_Flags.is(HUD_WEAPON | HUD_WEAPON_RT | HUD_WEAPON_RT2))
        {
            CInventory& inventory = pActor->inventory();
            u16 lastSlot = inventory.LastSlot();
            for (u16 slot = inventory.FirstSlot(); slot <= lastSlot; slot++)
            {
                CInventoryItem* item = inventory.ItemFromSlot(slot);
                if (item && item->render_item_ui_query())
                    item->render_item_ui();
            }
        }
        if (!bodycamHide && GameIndicatorsShown() && psHUD_Flags.is(HUD_DRAW | HUD_DRAW_RT))
            UIMainIngameWnd->Draw();
        else if (command_mode::active())
            UIMainIngameWnd->DrawZoneMap();
    }
    m_pMessagesWnd->Draw();
    DoRenderDialogs();
}

StaticDrawableWrapper* CUIGameCustom::AddCustomStatic(const char* id, bool singleInstance, float ttlDefault /*= -1.0f*/)
{
    GW_OVERLAP_HAZARD("CUIGameCustom::AddCustomStatic");
    if (singleInstance)
    {
        const auto it = std::find_if(CustomStatics.begin(), CustomStatics.end(), predicate_find_stat(id));
        if (it != CustomStatics.end())
            return *it;
    }

    CustomStatics.push_back(xr_new<StaticDrawableWrapper>());
    StaticDrawableWrapper* sss = CustomStatics.back();
    sss->m_static = xr_new<CUIStatic>(id);
    sss->m_name = id;
    CUIXmlInit::InitStatic(*MsgConfig, id, 0, sss->m_static);
    float ttl = MsgConfig->ReadAttribFlt(id, 0, "ttl", ttlDefault);
    if (ttl > 0.0f)
        sss->m_endTime = Device.fTimeGlobal + ttl;
    return sss;
}

StaticDrawableWrapper* CUIGameCustom::GetCustomStatic(const char* id)
{
    auto it = std::find_if(CustomStatics.begin(), CustomStatics.end(), predicate_find_stat(id));
    if (it != CustomStatics.end())
        return *it;
    return nullptr;
}

void CUIGameCustom::RemoveCustomStatic(const char* id)
{
    GW_OVERLAP_HAZARD("CUIGameCustom::RemoveCustomStatic");
    auto it = std::find_if(CustomStatics.begin(), CustomStatics.end(), predicate_find_stat(id));
    if (it != CustomStatics.end())
    {
        delete_data(*it);
        CustomStatics.erase(it);
    }
}

void CUIGameCustom::OnInventoryAction(PIItem item, u16 actionType)
{
    if (ActorMenu->IsShown())
        ActorMenu->OnInventoryAction(item, actionType);
}

#include "ui/UIGameTutorial.h"
// XXX nitrocaster: move to appropriate header
extern CUISequencer* g_tutorial;
extern CUISequencer* g_tutorial2;

bool CUIGameCustom::ShowActorMenu()
{
    if (command_mode::active())
        return false;
    if (ActorMenu->IsShown())
    {
        ActorMenu->HideDialog();
    }
    else
    {
        HidePdaMenu();
        auto actor = smart_cast<CInventoryOwner*>(Level().CurrentViewEntity());
        VERIFY(actor);
        ActorMenu->SetActor(actor);
        ActorMenu->SetMenuMode(mmInventory);
        ActorMenu->ShowDialog(true);
    }
    return true;
}

void CUIGameCustom::HideActorMenu()
{
    if (ActorMenu->IsShown())
        ActorMenu->HideDialog();
}

//Alundaio:
void CUIGameCustom::UpdateActorMenu()
{
    if (ActorMenu->IsShown())
    {
        ActorMenu->UpdateActor();
        ActorMenu->RefreshCurrentItemCell();
    }
}

CScriptGameObject* CUIGameCustom::CurrentItemAtCell()
{
    CUICellItem* itm = ActorMenu->CurrentItem();
    if (!itm->m_pData)
        return nullptr;

    PIItem IItm = static_cast<PIItem>(itm->m_pData);
    if (!IItm)
        return nullptr;

    CGameObject* GO = smart_cast<CGameObject*>(IItm);

    if (GO)
        return GO->lua_game_object();

    return nullptr;
}
//-Alundaio

void CUIGameCustom::HideMessagesWindow()
{
    if (m_pMessagesWnd->IsShown())
        m_pMessagesWnd->Show(false);
}

void CUIGameCustom::ShowMessagesWindow()
{
    if (!m_pMessagesWnd->IsShown())
        m_pMessagesWnd->Show(true);
}

bool CUIGameCustom::ShowPdaMenu()
{
    if (PdaMenu->IsShown())
    {
        PdaMenu->HideDialog();
        return false;
    }
    HideActorMenu();
    PdaMenu->ShowDialog(true);
    return true;
}

void CUIGameCustom::HidePdaMenu()
{
    if (PdaMenu->IsShown())
        PdaMenu->HideDialog();
}

void CUIGameCustom::SetClGame(game_cl_GameState* gameState) { gameState->SetGameUI(this); }
void CUIGameCustom::UnLoad()
{
    xr_delete(MsgConfig);
    xr_delete(ActorMenu);
    xr_delete(PdaMenu);
    xr_delete(Window);
    xr_delete(UIMainIngameWnd);
    xr_delete(m_pMessagesWnd);
}

// The Lua HUD is mounted after the loading screen closes. Resolve its fonts and textures
// during level loading, before the first visible frame. The slot is available
// earlier than the console flag set by the actor binder.
static void PreloadAureliusResources()
{
    const auto* hud = gw::slots::FindSlot("ui.hud");
    if (!hud || hud->active >= hud->providers.size() || hud->active_provider().id != "aurelius")
        return;

    CUIXml xml;
    if (!xml.Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "gw_aurelius_hud.xml", false) || !xml.GetRoot())
        return;

    // Use the effective XML (including overrides) and the widgets' usual resource caches.
    constexpr char prefix[] = "ui\\gw_aurelius\\";
    CUIStaticItem item;
    for (auto* node = xml.GetRoot()->FirstChildElement(); node; node = node->NextSiblingElement())
    {
        const auto* text = node->FirstChildElement("text");
        const auto* name = text ? xml.ReadAttrib(text, "font", nullptr) : nullptr;
        if (name && !strncmp(name, "aurelius_", 9) && pSettings->section_exist(name))
            UI().Font().GetCustomFont(name);

        // Only warm direct DDS files with the default shader. Leave custom shaders,
        // movies, atlas entries and missing resources to normal widget creation.
        const auto* texture = node->FirstChildElement("texture");
        const auto* file = texture ? xml.Read(texture, nullptr) : nullptr;
        if (!file || strncmp(file, prefix, sizeof(prefix) - 1) || xml.ReadAttrib(texture, "shader", nullptr) ||
            CUITextureMaster::ItemExist(file))
            continue;

        string_path path;
        if (FS.exist(path, "$game_textures$", file, ".dds") && !FS.exist(path, "$game_textures$", file, ".ogm"))
            CUITextureMaster::InitTexture(file, &item);
    }
}

void CUIGameCustom::Load()
{
    if (!g_pGameLevel)
        return;

    ZoneScoped;

    R_ASSERT(!MsgConfig);
    MsgConfig = xr_new<CUIXml>();
    MsgConfig->Load(CONFIG_PATH, UI_PATH, UI_PATH_DEFAULT, "ui_custom_msgs.xml");
    R_ASSERT(!ActorMenu);
    ActorMenu = xr_new<CUIActorMenu>();
    R_ASSERT(!PdaMenu);
    PdaMenu = xr_new<CUIPdaWnd>();
    R_ASSERT(!Window);
    Window = xr_new<CUIWindow>("Window");
    R_ASSERT(!UIMainIngameWnd);
    UIMainIngameWnd = xr_new<CUIMainIngameWnd>();
    UIMainIngameWnd->Init();
    R_ASSERT(!m_pMessagesWnd);
    m_pMessagesWnd = xr_new<CUIMessagesWindow>();
    PreloadAureliusResources();
    Init(0);
    Init(1);
    Init(2);
}

void CUIGameCustom::OnConnected()
{
    if (!g_pGameLevel)
        return;
    if (!UIMainIngameWnd)
        Load();
    UIMainIngameWnd->OnConnected();
}

void CUIGameCustom::CommonMessageOut(LPCSTR text) { m_pMessagesWnd->AddLogMessage(text); }
void CUIGameCustom::UpdatePda() { GetPdaMenu().UpdatePda(); }
void CUIGameCustom::update_fake_indicators(u8 type, float power)
{
    UIMainIngameWnd->get_hud_states()->FakeUpdateIndicatorType(type, power);
}

void CUIGameCustom::enable_fake_indicators(bool enable)
{
    UIMainIngameWnd->get_hud_states()->EnableFakeIndicators(enable);
}

bool CUIGameCustom::FillDebugTree(const CUIDebugState& debugState)
{
    if (UiDebuggerEnabled)
    {
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_OpenOnArrow;
        if (debugState.selected == this)
            flags |= ImGuiTreeNodeFlags_Selected;

        const bool open = ImGui::TreeNodeEx(this, flags, "Game UI (%s)", CUIGameCustom::GetDebugType());
        if (ImGui::IsItemClicked())
            debugState.select(this);

        if (open)
        {
            CDialogHolder::FillDebugTree(debugState);
            Window->FillDebugTree(debugState);
            ActorMenu->FillDebugTree(debugState);
            PdaMenu->FillDebugTree(debugState);
            UIMainIngameWnd->FillDebugTree(debugState);
            m_pMessagesWnd->FillDebugTree(debugState);
            for (const auto& custom_static : CustomStatics)
            {
                if (custom_static)
                    custom_static->wnd()->FillDebugTree(debugState);
            }
            ImGui::TreePop();
        }

        return open;
    }
    else
    {
        UNUSED(debugState);
        return false;
    }
}

void CUIGameCustom::FillDebugInfo()
{
    if (!UiDebuggerEnabled)
        return;

    CDialogHolder::FillDebugInfo();

    if (ImGui::CollapsingHeader(CUIGameCustom::GetDebugType()))
    {
        ImGui::Checkbox("Show game indicators", &showGameIndicators);
    }
}

StaticDrawableWrapper::StaticDrawableWrapper()
{
    m_static = nullptr;
    m_endTime = -1.0f;
}

void StaticDrawableWrapper::destroy() { delete_data(m_static); }
bool StaticDrawableWrapper::IsActual() const
{
    if (m_endTime < 0)
        return true;
    return Device.fTimeGlobal < m_endTime;
}

void StaticDrawableWrapper::SetText(const char* text)
{
    if (!m_static)
        return;
    m_static->Show(text != nullptr);
    if (text)
    {
        m_static->TextItemControl()->SetTextST(text);
        m_static->ResetColorAnimation();
    }
}

void StaticDrawableWrapper::Draw()
{
    if (!m_static)
        return;
    if (m_static->IsShown())
        m_static->Draw();
}

void StaticDrawableWrapper::Update()
{
    if (!m_static)
        return;
    if (IsActual() && m_static->IsShown())
        m_static->Update();
}

CMapListHelper gMapListHelper;

void CMapListHelper::LoadMapInfo(const char* cfgName, const xr_string& levelName, const char* levelVer /*= "1.0"*/)
{
    CInifile levelCfg(cfgName);
    if (levelCfg.section_exist("map_usage"))
    {
        shared_str shLevelName = levelName.substr(0, levelName.find(_DELIMITER)).c_str();
        shared_str shLevelVer = levelVer;
        if (levelCfg.line_exist("map_usage", "ver") && !levelVer)
            shLevelVer = levelCfg.r_string("map_usage", "ver");
        for (CInifile::Item& kv : levelCfg.r_section("map_usage").Data)
        {
            const shared_str& gameType = kv.first;
            if (gameType == "ver")
                continue;
            SGameTypeMaps* suitableLevels = GetMapListInt(gameType);
            if (!suitableLevels)
            {
                Msg("--unknown game type-%s", gameType.c_str());
                suitableLevels = &m_storage.emplace_back(SGameTypeMaps{ gameType, ParseStringToGameType(gameType.c_str()) });
            }
            MPLevelDesc levelDesc;
            levelDesc.map_name = shLevelName;
            levelDesc.map_ver = shLevelVer;
            auto& levelNames = suitableLevels->m_map_names;
            if (std::find(levelNames.begin(), levelNames.end(), levelDesc) != levelNames.end())
            {
                Msg("! duplicate map found [%s] [%s]", shLevelName.c_str(), shLevelVer.c_str());
            }
            else
            {
#ifndef MASTER_GOLD
                Msg("added map [%s] [%s]", shLevelName.c_str(), shLevelVer.c_str());
#endif
                levelNames.push_back(levelDesc);
            }
        }
    }
}

void CMapListHelper::Load()
{
    string_path cfgFileName;

    // scan for additional maps
    FS_FileSet levelCfgs;
    FS.file_list(levelCfgs, "$game_levels$", FS_ListFiles, "*level.ltx");
    for (const FS_File& cfg : levelCfgs)
    {
        FS.update_path(cfgFileName, "$game_levels$", cfg.name.c_str());
        LoadMapInfo(cfgFileName, cfg.name);
    }
    // scan all not loaded archieves
    LPCSTR tempRoot = "temporary_gamedata" DELIMITER;
    FS_Path* levelsPath = FS.get_path("$game_levels$");
    xr_string prevRoot = levelsPath->m_Root;
    levelsPath->_set_root(tempRoot);
    for (CLocatorAPI::archive& arch : FS.m_archives)
    {
        if (arch.hSrcFile)
            continue; // skip if loaded
        const char* levelName = arch.header->r_string("header", "level_name");
        const char* levelVersion = arch.header->r_string("header", "level_ver");
        FS.LoadArchive(arch, tempRoot);
        FS.update_path(cfgFileName, "$game_levels$", levelName);
        xr_strcat(cfgFileName, "" DELIMITER "level.ltx");
        LoadMapInfo(cfgFileName, levelName, levelVersion);
        FS.unload_archive(arch);
    }
    levelsPath->_set_root(prevRoot.c_str());
    if (m_storage.empty())
        Log("! Unable to fill MP map list (no maps discovered).");

    FS.update_path(cfgFileName, "$game_config$", "mp" DELIMITER "map_list.ltx");
    if (!FS.exist(cfgFileName))
    {
        Log("~ Can't open MP map list:", cfgFileName);
        return;
    }

    CInifile maplistCfg(cfgFileName);
    if (!maplistCfg.section_exist("weather"))
    {
        Log("~ MP map list has no [weather] section:", cfgFileName);
        return;
    }
    // read weathers set
    const CInifile::Sect& weatherCfg = maplistCfg.r_section("weather");
    m_weathers.reserve(weatherCfg.Data.size());
    for (const auto& weatherDesc : weatherCfg.Data)
    {
        m_weathers.emplace_back(MPWeatherDesc{ weatherDesc.first, weatherDesc.second });
    }

    if (m_weathers.empty())
        Log("! Unable to fill MP weather list (no weather presets discovered).");
}

SGameTypeMaps* CMapListHelper::GetMapListInt(const shared_str& gameType)
{
    for (SGameTypeMaps& maps : m_storage)
    {
        if (maps.m_game_type_name == gameType)
            return &maps;
    }
    return nullptr;
}

const SGameTypeMaps& CMapListHelper::GetMapListFor(const EGameIDs gameId)
{
    if (m_storage.empty())
    {
        Load();
    }
    if (m_storage.empty())
    {
        static SGameTypeMaps empty{};
        if (!empty.m_game_type_name.size())
        {
            empty.m_game_type_name = "unknown";
            empty.m_game_type_id = eGameIDNoGame;
        }
        return empty;
    }
    for (SGameTypeMaps& maps : m_storage)
    {
        if (maps.m_game_type_id == gameId)
            return maps;
    }
    return m_storage[0];
}

const xr_vector<MPWeatherDesc>& CMapListHelper::GetGameWeathers()
{
    if (m_weathers.empty())
        Load();
    return m_weathers;
}
