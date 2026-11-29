#include "pch_script.h"

#include "Torch.h"
#include "PDA.h"
#include "SimpleDetector.h"
#include "EliteDetector.h"
#include "AdvancedDetector.h"
#include "Flashlight.h"
#include "GameObject.h"
#include "xrEngine/LightAnimLibrary.h"

// gaps_lua.md (gwd_glowsticks): a dynamic light / a glow owned by Lua - script_light() / script_glow(), as in
// xray-monolith. The render object lives while the Lua object does; its release on the Game logic thread inside the
// overlap window goes through the light / glow graveyard (resptrcode_light, Render.h). A color animator (lanim) is
// applied by update(), which the script calls when it wants the color to follow it (e.g. from actor_on_update).
// Both are enabled on creation (the Lua contract), but enter the scene only on the first set_position(): until then
// they would show up for a frame at the default position. `enabled` reports what the script asked for
class ScriptLight
{
    ref_light m_light;
    CLAItem* m_lanim{};
    float m_lanim_brightness{1.f};
    float m_range{};
    Fcolor m_color{};
    shared_str m_texture;
    int m_type{IRender_Light::POINT};
    bool m_shadow{};
    bool m_volumetric{};
    bool m_enabled{true}; // requested by the script, on by default
    bool m_placed{}; // set_position() was called at least once

    void ApplyActive() { m_light->set_active(m_enabled && m_placed); }

public:
    ScriptLight() : m_light(GEnv.Render->light_create())
    {
        SetType(IRender_Light::POINT);
        SetShadow(false);
        SetRange(10.f);
        SetColor(Fcolor().set(1.f, 1.f, 1.f, 1.f));
        m_light->set_hud_mode(false);
        // Not activated here: see m_placed
    }
    ~ScriptLight() { m_light.destroy(); }

    void SetPosition(Fvector pos)
    {
        m_light->set_position(pos);
        if (!m_placed)
        {
            m_placed = true;
            ApplyActive();
        }
    }
    void SetPositionXYZ(float x, float y, float z) { SetPosition(Fvector().set(x, y, z)); }
    void SetDirection(Fvector dir) { m_light->set_rotation(dir, Fvector().set(1.f, 0.f, 0.f)); }
    void SetDirectionRight(Fvector dir, Fvector right) { m_light->set_rotation(dir, right); }
    void SetCone(float angle)
    {
        // Radians, as IRender_Light::set_cone; 120 degrees is the hard limit of the render (light::set_cone)
        if (!_valid(angle))
        {
            Msg("! script_light: invalid cone angle, ignored");
            return;
        }
        m_light->set_cone(clampr(angle, deg2rad(1.f), deg2rad(120.f)));
    }
    void Enable(bool state)
    {
        m_enabled = state;
        ApplyActive();
    }
    bool IsEnabled() const { return m_enabled; }
    void SetHudMode(bool state) { m_light->set_hud_mode(state); }
    bool GetHudMode() const { return const_cast<ScriptLight*>(this)->m_light->get_hud_mode(); }
    void SetShadow(bool state)
    {
        m_light->set_shadow(state);
        m_shadow = state;
    }
    bool GetShadow() const { return m_shadow; }
    void SetRange(float range)
    {
        if (fsimilar(m_range, range, EPS))
            return;
        // the light ignores a range change smaller than ten percent: step past that band first
        m_light->set_range(range * 2.f + 1.f);
        m_light->set_range(range);
        m_range = range;
    }
    float GetRange() const { return m_range; }
    void SetType(int type)
    {
        // Only a point light and a spot light make sense for a script light
        if (type != IRender_Light::POINT && type != IRender_Light::SPOT)
        {
            Msg("! script_light: unsupported light type [%d], point (%d) is used", type, int(IRender_Light::POINT));
            type = IRender_Light::POINT;
        }
        m_light->set_type(IRender_Light::LT(type));
        m_type = type;
    }
    int GetType() const { return m_type; }
    void SetTexture(pcstr name)
    {
        if (!name)
            return;
        m_texture = name;
        // light::set_texture re-creates the shaders the render reads. On a game/render overlap frame (Lua on the Game
        // logic thread beside DoRender) it is applied after the join on the main thread, like the other deferred
        // render mutations; the command holds its own reference, so a Lua object collected meanwhile is no problem
        if (CGameObject::ShouldDeferToPostJoin())
        {
            Device.PostJoin([light = m_light, texture = xr_string(name)]() mutable { light->set_texture(texture.c_str()); });
            return;
        }
        m_light->set_texture(name);
    }
    pcstr GetTexture() const { return m_texture.c_str(); }
    void SetVolumetric(bool state)
    {
        m_light->set_volumetric(state);
        m_volumetric = state;
        if (state)
            SetShadow(true);
    }
    bool GetVolumetric() const { return m_volumetric; }
    void SetColor(Fcolor color)
    {
        m_lanim = nullptr;
        m_light->set_color(color);
        m_color = color;
    }
    Fcolor GetColor() const { return m_color; }
    void SetLanim(pcstr name) { m_lanim = name && name[0] ? LALib.FindItem(name) : nullptr; }
    pcstr GetLanim() const { return m_lanim ? m_lanim->cName.c_str() : nullptr; }
    void SetLanimBrightness(float value) { m_lanim_brightness = value; }
    float GetLanimBrightness() const { return m_lanim_brightness; }
    void Update()
    {
        if (!m_lanim)
            return;
        int frame;
        const u32 clr = m_lanim->CalculateBGR(Device.fTimeGlobal, frame); // BGR
        Fcolor fclr;
        fclr.set(float(color_get_B(clr)), float(color_get_G(clr)), float(color_get_R(clr)), 1.f);
        fclr.mul_rgb(m_lanim_brightness / 255.f);
        m_light->set_color(fclr);
    }

    DECLARE_SCRIPT_REGISTER_FUNCTION();
};

class ScriptGlow
{
    ref_glow m_glow;
    float m_range{};
    Fcolor m_color{};
    shared_str m_texture;
    bool m_enabled{true}; // requested by the script, on by default
    bool m_placed{}; // set_position() was called at least once (see ScriptLight)

    void ApplyActive() { m_glow->set_active(m_enabled && m_placed); }

public:
    ScriptGlow() : m_glow(GEnv.Render->glow_create())
    {
        SetRange(1.f);
        SetColor(Fcolor().set(1.f, 1.f, 1.f, 1.f));
        // Not activated here: see m_placed
    }
    ~ScriptGlow() { m_glow.destroy(); }

    void SetPosition(Fvector pos)
    {
        m_glow->set_position(pos);
        if (!m_placed)
        {
            m_placed = true;
            ApplyActive();
        }
    }
    void SetPositionXYZ(float x, float y, float z) { SetPosition(Fvector().set(x, y, z)); }
    void SetDirection(Fvector dir) { m_glow->set_direction(dir); }
    void Enable(bool state)
    {
        m_enabled = state;
        ApplyActive();
    }
    bool IsEnabled() const { return m_enabled; }
    void SetRange(float range)
    {
        m_glow->set_radius(range);
        m_range = range;
    }
    float GetRange() const { return m_range; }
    void SetTexture(pcstr name)
    {
        if (!name)
            return;
        m_texture = name;
        // CGlow::set_texture is safe on an overlap frame by itself: it publishes the new shaders under the lock of
        // the glow manager (B2.6, r2.cpp)
        m_glow->set_texture(name);
    }
    pcstr GetTexture() const { return m_texture.c_str(); }
    void SetColor(Fcolor color)
    {
        m_glow->set_color(color);
        m_color = color;
    }
    Fcolor GetColor() const { return m_color; }

    DECLARE_SCRIPT_REGISTER_FUNCTION();
};

void ScriptLight::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        class_<ScriptLight>("script_light")
            .def(constructor<>())
            .def("set_position", &ScriptLight::SetPosition)
            .def("set_position", &ScriptLight::SetPositionXYZ)
            .def("set_direction", &ScriptLight::SetDirection)
            .def("set_direction", &ScriptLight::SetDirectionRight)
            .def("set_cone", &ScriptLight::SetCone)
            .def("update", &ScriptLight::Update)
            .property("color", &ScriptLight::GetColor, &ScriptLight::SetColor)
            .property("texture", &ScriptLight::GetTexture, &ScriptLight::SetTexture)
            .property("enabled", &ScriptLight::IsEnabled, &ScriptLight::Enable)
            .property("type", &ScriptLight::GetType, &ScriptLight::SetType)
            .property("range", &ScriptLight::GetRange, &ScriptLight::SetRange)
            .property("shadow", &ScriptLight::GetShadow, &ScriptLight::SetShadow)
            .property("hud_mode", &ScriptLight::GetHudMode, &ScriptLight::SetHudMode)
            .property("volumetric", &ScriptLight::GetVolumetric, &ScriptLight::SetVolumetric)
            .property("lanim", &ScriptLight::GetLanim, &ScriptLight::SetLanim)
            .property("lanim_brightness", &ScriptLight::GetLanimBrightness, &ScriptLight::SetLanimBrightness)
    ];
}

void ScriptGlow::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        class_<ScriptGlow>("script_glow")
            .def(constructor<>())
            .def("set_position", &ScriptGlow::SetPosition)
            .def("set_position", &ScriptGlow::SetPositionXYZ)
            .def("set_direction", &ScriptGlow::SetDirection)
            .property("enabled", &ScriptGlow::IsEnabled, &ScriptGlow::Enable)
            .property("texture", &ScriptGlow::GetTexture, &ScriptGlow::SetTexture)
            .property("range", &ScriptGlow::GetRange, &ScriptGlow::SetRange)
            .property("color", &ScriptGlow::GetColor, &ScriptGlow::SetColor)
    ];
}

void CTorch::script_register(lua_State* luaState)
{
    using namespace luabind;

    module(luaState)
    [
        class_<CTorch, CGameObject>("CTorch")
            .def(constructor<>()),
        class_<CPda, CGameObject>("CPda")
            .def(constructor<>()),
        class_<CScientificDetector, CGameObject>("CScientificDetector")
            .def(constructor<>()),
        class_<CEliteDetector, CGameObject>("CEliteDetector")
            .def(constructor<>()),
        class_<CAdvancedDetector, CGameObject>("CAdvancedDetector")
            .def(constructor<>()),
        class_<CSimpleDetector, CGameObject>("CSimpleDetector")
            .def(constructor<>()),
        // D_FLALIT hand-held light device (glowsticks); script class for cs_register / addons.register_class
        class_<CFlashlight, CGameObject>("CFlashlight")
            .def(constructor<>())
    ];
}
