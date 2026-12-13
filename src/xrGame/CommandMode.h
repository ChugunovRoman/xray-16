#pragma once
class CActor;
class CLevel;
class CUIWindow;
class CGameObject;
struct lua_State;
namespace command_mode
{
bool prepare();
bool begin(const char *faction);
void end();
bool active();
bool anchor(const CActor &actor);
bool camera(CActor &actor, float fov);
void frame(CLevel &level);
void disconnect(CLevel &level);
bool expanded();
bool input_blocked();
bool transition_edge(u16 id, bool inside);
void set_expanded(bool value);
Fvector camera_position();
Fvector camera_direction();
void set_camera(const Fvector &position, const Fvector &direction);
luabind::object poll(lua_State *state);
luabind::object cursor(lua_State *state);
luabind::object pick(lua_State *state, float x, float y);
luabind::object minimap_pick(lua_State *state, float x, float y);
luabind::object project(lua_State *state, const Fvector &point);
void select_visuals(const luabind::object &ids);
void pulse(const Fvector &position);
bool wake(u16 id);
luabind::object npc_marker(lua_State *state, u16 id);
luabind::object npc_selection(lua_State *state, u16 id);
luabind::object npc_portrait(lua_State *state, u16 id, const char *profile_icon);
bool anchor_npc(CUIWindow *window, u16 id, float dx, float dy);
bool anchor_remove(CUIWindow *window);
// Render graph hook: world is the exact matrix submitted for this main-view model.
void capture_render_head(CGameObject &object, const Fmatrix &world);
void render();
} // namespace command_mode
