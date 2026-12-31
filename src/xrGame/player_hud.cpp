#include "StdAfx.h"
#include "xrCore/Profiling/PerfMetrics.hpp"
#include "player_hud.h"
#include "HudItem.h"
#include "xrUICore/ui_base.h"
#include "Actor.h"
#include "physic_item.h"
#include "static_cast_checked.hpp"
#include "ActorEffector.h"
#include "WeaponMagazinedWGrenade.h" // XXX: move somewhere
#include "CustomDetector.h"
#include "GamePersistent.h"
#include "HUDManager.h"
#include "debug_renderer.h"
#include "Weapon.h"
#include "poses_blending.h"

namespace
{
// Поза покоя: смешиваем статические позы "от бедра" и "в прицеле" тем же фактором,
// которым интерполируется смещение худа при прицеливании, чтобы точка ЛЦУ оставалась
// в центре экрана и в переходе между ними.
void blend_rest_pose(Fmatrix& dst, const Fmatrix& hip, const Fmatrix& aim, float factor)
{
    if (factor <= EPS)
    {
        dst.set(hip);
        return;
    }
    if (factor >= 1.f - EPS)
    {
        dst.set(aim);
        return;
    }
    poses_interpolation(hip, aim).pose(dst, factor);
}
} // namespace

player_hud* g_player_hud[2]{}; // 0 - right hand | 1 - left hand

BOOL debug_show_second_wpn_model = 0;
BOOL debug_show_thrid_wpn_model = 0;
BOOL debug_show_attachments_slots = 0;
BOOL debug_ui_item_cell = 0;

extern ENGINE_API shared_str current_player_hud_sect;

extern int g_3d_scope_type;
// Ослабление пинка выстрела в прицеливании (console_commands.cpp), см. player_hud::apply_shot_aim_kick.
extern int g_hud_shot_aim_mode;
extern float g_hud_shot_aim_factor;
extern float g_hud_shot_aim_kick_time;
extern float g_hud_shot_aim_kick_fade;

// --#SM+# Begin--
#define PITCH_OFFSET_R         0.0f     // Насколько сильно ствол смещается вбок (влево) при вертикальных поворотах камеры	--#SM+#--
#define PITCH_OFFSET_N         0.0f     // Насколько сильно ствол поднимается\опускается при вертикальных поворотах камеры	--#SM+#--
#define PITCH_OFFSET_D         0.005f   // Насколько сильно ствол приближается\отдаляется при вертикальных поворотах камеры --#SM+#--
#define PITCH_LOW_LIMIT        -PI      // Минимальное значение pitch при использовании совместно с PITCH_OFFSET_N			--#SM+#--
#define TENDTO_SPEED           1.0f     // Модификатор силы инерции (больше - чувствительней)
#define TENDTO_SPEED_AIM       1.0f     // (Для прицеливания)
#define TENDTO_SPEED_RET       5.0f     // Модификатор силы отката инерции (больше - быстрее)
#define TENDTO_SPEED_RET_AIM   5.0f     // (Для прицеливания)
#define INERT_MIN_ANGLE        0.0f     // Минимальная сила наклона, необходимая для старта инерции
#define INERT_MIN_ANGLE_AIM    3.5f     // (Для прицеливания)

// Пределы смещения при инерции (лево / право / верх / низ)
#define ORIGIN_OFFSET          0.04f,  0.04f,  0.04f, 0.02f
#define ORIGIN_OFFSET_AIM      0.015f, 0.015f, 0.01f, 0.005f

// Outdated - old inertion
#define TENDTO_SPEED_OLD       5.f      // Скорость нормализации положения ствола
#define TENDTO_SPEED_AIM_OLD   8.f      // (Для прицеливания)
#define ORIGIN_OFFSET_OLD     -0.05f    // Фактор влияния инерции на положение ствола (чем меньше, тем маштабней инерция)
#define ORIGIN_OFFSET_AIM_OLD -0.03f    // (Для прицеливания)
// --#SM+# End--

float CalcMotionSpeed(const shared_str& anim_name, const float anim_speed)
{
    // Apply custom animation speeds / configuration only for singleplayer games.
    // Fast reloading / showing / hiding animation does not seem fair.
    if (IsGameTypeSingle())
        return anim_speed;
    else
        return (anim_name == "anm_show" || anim_name == "anm_hide") ? 2.0f : 1.0f;
}

// gwd_skills (plans/addons_gwd_wave/spec.md A17): the reload / draw speed multipliers of the actor
// (game_object:set_actor_factor) for a motion alias of its HUD: anm_reload*, the reload stages of shotguns
// (anm_open*, anm_add_cartridge*, anm_close*) - reload_speed; anm_show* / anm_hide* - draw_speed. 1 for the rest,
// without the actor and in multiplayer. Only for the actor's own items: the HUD (attachable_hud_item::anim_play) is the
// actor's only, an item simulated without the HUD passes the factor to player_hud::motion_length() itself (CHudItem)
float GwActorMotionFactor(pcstr alias)
{
    if (!alias || !g_actor || !IsGameTypeSingle())
        return 1.f;
    const auto starts = [alias](pcstr prefix) { return 0 == strncmp(alias, prefix, xr_strlen(prefix)); };
    if (starts("anm_reload") || starts("anm_open") || starts("anm_add_cartridge") || starts("anm_close"))
        return g_actor->GwFactor(CActor::gwafReloadSpeed);
    if (starts("anm_show") || starts("anm_hide"))
        return g_actor->GwFactor(CActor::gwafDrawSpeed);
    return 1.f;
}

const player_hud_motion* player_hud_motion_container::find_motion(const shared_str& name) const
{
    const auto it = m_anims.find(name);
    return it != m_anims.end() ? &it->second : nullptr;
}

void player_hud_motion_container::load(IKinematicsAnimated* model, const shared_str& sect)
{
    const CInifile::Sect& _sect = pSettings->r_section(sect);

    for (const auto& [name, anm] : _sect.Data)
    {
        if (0 == strncmp(name.c_str(), "anm_",  sizeof("anm_")  - 1) ||
            0 == strncmp(name.c_str(), "anim_", sizeof("anim_") - 1))
        {
            player_hud_motion pm;
            const int count = _GetItemCount(anm.c_str());

            if (count == 1)
            {
                pm.m_base_name = anm;
                pm.m_additional_name = anm;
                pm.m_anim_speed = 1.f;
            }
            else if (count == 2)
            {
                R_ASSERT2(_GetItemCount(anm.c_str()) <= 3, anm.c_str());
                string512 str_item;
                _GetItem(anm.c_str(), 0, str_item);
                pm.m_base_name = str_item;

                _GetItem(anm.c_str(), 1, str_item);
                pm.m_additional_name = xr_strlen(str_item) > 0 ? str_item : pm.m_base_name;

                _GetItem(anm.c_str(), 2, str_item);
                pm.m_anim_speed = xr_strlen(str_item) > 0 ? atof(str_item) : 1.f;
            }
            else if (count == 3)
            {
                string512 str_item;
                _GetItem(anm.c_str(), 0, str_item);
                pm.m_base_name = str_item;

                _GetItem(anm.c_str(), 1, str_item);
                pm.m_additional_name = str_item;

                _GetItem(anm.c_str(), 2, str_item);
                pm.m_anim_speed = strtof(str_item, NULL);
            }

            // and load all motions for it
            for (u32 i = 0; i <= 8; ++i)
            {
                string512 buff;
                string512 buff2;
                if (i == 0)
                {
                    xr_strcpy(buff, pm.m_base_name.c_str());
                    xr_strcpy(buff2, pm.m_additional_name.c_str());
                }
                else
                {
                    xr_sprintf(buff, "%s%d", pm.m_base_name.c_str(), i);
                    xr_sprintf(buff2, "%s%d", pm.m_additional_name.c_str(), i);
                }

                MotionID motion_ID = model->ID_Cycle_Safe(buff);
                if (motion_ID.valid())
                {
                    pm.m_animations.emplace_back(motion_descr{ std::move(motion_ID), buff });
                }
                else if (count > 1)
                {
                    motion_ID = model->ID_Cycle_Safe(buff2);
                    if (motion_ID.valid())
                    {
                        pm.m_animations.emplace_back(motion_descr{ std::move(motion_ID), buff2 });
                    }
                }
            }
            R_ASSERT2(!pm.m_animations.empty(), make_string("motion not found [%s][%s]", pm.m_base_name.c_str(), pm.m_additional_name.c_str()).c_str());

            m_anims.emplace(name, std::move(pm));
        }
    }
}

Fvector& attachable_hud_item::hands_attach_pos() { return m_measures.m_hands_attach[0]; }
Fvector& attachable_hud_item::hands_attach_rot() { return m_measures.m_hands_attach[1]; }

Fvector& attachable_hud_item::hands_offset_pos()
{
    const u8 idx = m_parent_hud_item->GetCurrentHudOffsetIdx();
    return m_measures.m_hands_offset[0][idx];
}

Fvector& attachable_hud_item::hands_offset_rot()
{
    u8 idx = m_parent_hud_item->GetCurrentHudOffsetIdx();
    return m_measures.m_hands_offset[1][idx];
}

void attachable_hud_item::set_bone_visible(const shared_str& bone_name, BOOL bVisibility, BOOL bSilent)
{
    const u16 bone_id = m_model->LL_BoneID(bone_name);
    if (bone_id == BI_NONE)
    {
        if (bSilent)
            return;
        R_ASSERT2(false, make_string("model [%s] has no bone [%s]", m_visual_name.c_str(), bone_name.c_str()).c_str());
    }
    const BOOL bVisibleNow = m_model->LL_GetBoneVisible(bone_id);
    if (bVisibleNow != bVisibility)
        m_model->LL_SetBoneVisible(bone_id, bVisibility, TRUE);
}

void attachable_hud_item::update(bool bForce)
{
    if (!bForce && m_upd_firedeps_frame == Device.dwFrame)
        return;

    const bool is_16x9 = UICore::is_widescreen();

    if (m_measures.m_prop_flags.test(hud_item_measures::e_16x9_mode_now) != is_16x9)
        reload_measures();

    if (GamePersistent().GetHudTuner().is_active())
        m_measures.update(m_attach_offset);

    m_parent->calc_transform(m_attach_place_idx, m_attach_offset, m_item_transform, hud_transform, m_item_rest_transform);
    m_upd_firedeps_frame = Device.dwFrame;

    calc_addon_aim_offset();

    auto update_kinematics_bones = [](IKinematics* kin)
    {
        if (!kin)
            return;
        if (IKinematicsAnimated* ka = kin->dcast_PKinematicsAnimated())
        {
            ka->UpdateTracks();
            ka->dcast_PKinematics()->CalculateBones_Invalidate();
            ka->dcast_PKinematics()->CalculateBones(TRUE);
        }
        else
        {
            // Rigid HUD weapon skeleton: without this, LL_GetTransform for addon_* bones stays wrong and
            // attachments collapse to the item root (e.g. wpn_body) when slot offsets are zero.
            kin->CalculateBones_Invalidate();
            kin->CalculateBones(TRUE);
        }
    };

    update_kinematics_bones(m_model);
    update_kinematics_bones(m_model_2);
    update_kinematics_bones(m_model_3);
}

void attachable_hud_item::update_hud_additional(Fmatrix& trans) const
{
    if (m_parent_hud_item)
        m_parent_hud_item->UpdateHudAdditional(trans);
}

void attachable_hud_item::setup_firedeps(firedeps& fd)
{
    update(false);
    // fire point&direction
    if (m_measures.m_prop_flags.test(hud_item_measures::e_fire_point) && m_measures.m_fire_bone != (u16)-1)
    {
        Fmatrix& fire_mat = m_model->LL_GetTransform(m_measures.m_fire_bone);
        fire_mat.transform_tiny(fd.vLastFP, m_measures.m_fire_point_offset);
        m_item_transform.transform_tiny(fd.vLastFP);

        fd.vLastFD.set(0.f, 0.f, 1.f);
        m_item_transform.transform_dir(fd.vLastFD);
        VERIFY(_valid(fd.vLastFD));
        VERIFY(_valid(fd.vLastFD));

        fd.m_FireParticlesXForm.identity();
        fd.m_FireParticlesXForm.k.set(fd.vLastFD);
        Fvector::generate_orthonormal_basis_normalized(
            fd.m_FireParticlesXForm.k, fd.m_FireParticlesXForm.j, fd.m_FireParticlesXForm.i);
        VERIFY(_valid(fd.m_FireParticlesXForm));
    }

    if (m_measures.m_prop_flags.test(hud_item_measures::e_fire_point2) && m_measures.m_fire_bone2 != (u16)-1)
    {
        Fmatrix& fire_mat = m_model->LL_GetTransform(m_measures.m_fire_bone2);
        fire_mat.transform_tiny(fd.vLastFP2, m_measures.m_fire_point2_offset);
        m_item_transform.transform_tiny(fd.vLastFP2);
        VERIFY(_valid(fd.vLastFP2));
        VERIFY(_valid(fd.vLastFP2));
    }

    if (m_measures.m_prop_flags.test(hud_item_measures::e_shell_point) && m_measures.m_shell_bone != (u16)-1)
    {
        Fmatrix& fire_mat = m_model->LL_GetTransform(m_measures.m_shell_bone);
        fire_mat.transform_tiny(fd.vLastSP, m_measures.m_shell_point_offset);
        m_item_transform.transform_tiny(fd.vLastSP);
        VERIFY(_valid(fd.vLastSP));
        VERIFY(_valid(fd.vLastSP));
    }
}

bool attachable_hud_item::need_renderable() const { return m_parent_hud_item->need_renderable(); }

void attachable_hud_item::render(u32 context_id, IRenderable* root)
{
    GEnv.Render->add_Visual(context_id, root, m_model->dcast_RenderVisual(), m_item_transform);
    if (debug_show_second_wpn_model){
        GEnv.Render->add_Visual(context_id, root, m_model_2->dcast_RenderVisual(), hud_transform);

        // Fmatrix root_bone = m_model_2->LL_GetTransform(0);
        // Fvector b_rot;
        // root_bone.getHPB(b_rot.x, b_rot.y, b_rot.z);

        // Msg("model_2 root_bone: [%f,%f,%f | %f,%f,%f]", root_bone.c.x, root_bone.c.y, root_bone.c.z, b_rot.x, b_rot.y, b_rot.z);
    }
    if (debug_show_thrid_wpn_model)
        GEnv.Render->add_Visual(context_id, root, m_model_3->dcast_RenderVisual(), m_item_rest_transform);

    CWeapon* wpn = smart_cast<CWeapon*>(m_parent_hud_item);
    if (wpn && wpn->bUseAttachmentSystem)
    {
        if (debug_show_attachments_slots)
        {
            CDebugRenderer& render = Level().debug_renderer();

            for (auto slot: wpn->m_addon_slots)
            {
                if (slot.second)
                {
                    Fmatrix pos;
                    pos.set(m_item_transform);
                    if (slot.second->bone_name.c_str() != nullptr && xr_strcmp(slot.second->bone_name.c_str(), "") != 0)
                    {
                        const u16 bone_id = m_model->LL_BoneID(slot.second->bone_name.c_str());
                        if (bone_id != BI_NONE)
                            pos.mulB_43(m_model->LL_GetTransform(bone_id));
                    }
                    pos.mulB_43(slot.second->transform);
                    render.draw_aabb(pos.c, 0.003f, 0.003f, 0.003f, color_xrgb(0, 255, 0));
                    Fvector text_p = pos.c;
                    text_p.y -= 0.001f;
                    render.draw_debug_string(slot.second->bone_name.c_str(), text_p, 0.002f, color_xrgb(0, 255, 0));
                }
            }

            if (debug_show_second_wpn_model)
            {
                for (auto slot: wpn->m_addon_slots)
                {
                    if (slot.second)
                    {
                        Fmatrix pos;
                        pos.set(hud_transform);
                        if (slot.second->bone_name.c_str() != nullptr && xr_strcmp(slot.second->bone_name.c_str(), "") != 0)
                        {
                            const u16 bone_id = m_model->LL_BoneID(slot.second->bone_name.c_str());
                            if (bone_id != BI_NONE)
                                pos.mulB_43(m_model->LL_GetTransform(bone_id));
                        }
                        pos.mulB_43(slot.second->transform);
                        render.draw_aabb(pos.c, 0.003f, 0.003f, 0.003f, color_xrgb(0, 255, 255));
                        Fvector text_p = pos.c;
                        text_p.y -= 0.001f;
                        render.draw_debug_string(slot.second->bone_name.c_str(), text_p, 0.002f, color_xrgb(0, 255, 255));
                    }
                }
            }
        }

        for (auto [addon_id, item]: wpn->m_addon_items)
        {
            item->addon_item_transform.set(m_item_transform);
            Fmatrix addon_item_transform_2;
            // Fmatrix debug_addon_item_t;
            addon_item_transform_2.set(m_item_transform);
            // debug_addon_item_t.set(hud_transform);

            if (!fis_zero(item->scale))
            {
                Fmatrix m;
                m.scale(Fvector3().set(item->scale, item->scale, item->scale));
                item->addon_item_transform.mulB_43(m);
                // debug_addon_item_t.mulB_43(m);
                addon_item_transform_2.mulB_43(m);
            }

            if (item->bone_name.c_str() != nullptr)
            {
                const u16 bone_id = m_model->LL_BoneID(item->bone_name.c_str());
                if (bone_id != BI_NONE)
                {
                    item->addon_item_transform.mulB_43(m_model->LL_GetTransform(bone_id));
                    // debug_addon_item_t.mulB_43(m_model->LL_GetTransform(bone_id));
                }
            }
            if (item->has_bone_2)
            {
                const u16 bone_id = m_model->LL_BoneID(item->bone_2_name.c_str());
                if (bone_id != BI_NONE)
                    addon_item_transform_2.mulB_43(m_model->LL_GetTransform(bone_id));

                if (!fis_zero(wpn->m_addon_slots[item->slot]->transform_2.c.magnitude()))
                    addon_item_transform_2.mulB_43(wpn->m_addon_slots[item->slot]->transform_2);
            }
            item->addon_item_transform.mulB_43(item->addon_item_pos);
            // debug_addon_item_t.mulB_43(item->addon_item_pos);
            addon_item_transform_2.mulB_43(item->addon_item_pos);

            if (debug_show_attachments_slots)
            {
                CDebugRenderer& render = Level().debug_renderer();

                render.draw_aabb(item->addon_item_transform.c, 0.003f, 0.003f, 0.003f, color_xrgb(255, 255, 0));
                Fvector text_p = item->addon_item_transform.c;
                text_p.y += 0.0f;
                render.draw_debug_string(item->addon_item_name.c_str(), text_p, 0.002f, color_xrgb(255, 255, 0));

                u16 bone_id = item->addon_item_model->LL_BoneID("wpn_scope_2");
                if (bone_id != BI_NONE)
                {
                    Fmatrix m_parent_bone = item->addon_item_model->LL_GetTransform(bone_id);
                    Fmatrix wpn_scope_2_t;
                    wpn_scope_2_t.mul_43(item->addon_item_transform, m_parent_bone);

                    render.draw_aabb(wpn_scope_2_t.c, 0.003f, 0.003f, 0.003f, color_xrgb(255, 255, 0));
                    Fvector text_p = wpn_scope_2_t.c;
                    text_p.y += 0.002f;
                    render.draw_debug_string("wpn_scope_2", text_p, 0.002f, color_xrgb(255, 255, 0));
                }

                for (auto slot: item->addon_slots)
                {
                    Fmatrix pos;
                    pos.mul(item->addon_item_transform, slot.second.transform);
                    render.draw_aabb(pos.c, 0.003f, 0.003f, 0.003f, color_xrgb(0, 255, 0));
                    Fvector text_p = pos.c;
                    text_p.y += 0.002f;
                    render.draw_debug_string(slot.first.c_str(), text_p, 0.002f, color_xrgb(0, 255, 0));
                }

                // if (debug_show_second_wpn_model)
                // {
                //     render.draw_aabb(debug_addon_item_t.c, 0.003f, 0.003f, 0.003f, color_xrgb(0, 255, 255));
                //     Fvector text_p = debug_addon_item_t.c;
                //     text_p.y += 0.0f;
                //     render.draw_debug_string(item->addon_item_name.c_str(), text_p, 0.002f, color_xrgb(0, 255, 255));

                //     u16 bone_id = item->addon_item_model->LL_BoneID("wpn_scope_2");
                //     if (bone_id != BI_NONE)
                //     {
                //         Fmatrix m_parent_bone = item->addon_item_model->LL_GetTransform(bone_id);
                //         Fmatrix wpn_scope_2_t;
                //         wpn_scope_2_t.mul_43(debug_addon_item_t, m_parent_bone);

                //         render.draw_aabb(wpn_scope_2_t.c, 0.003f, 0.003f, 0.003f, color_xrgb(0, 255, 255));
                //         Fvector text_p = wpn_scope_2_t.c;
                //         text_p.y += 0.002f;
                //         render.draw_debug_string("wpn_scope_2", text_p, 0.002f, color_xrgb(0, 255, 255));
                //     }
                // }
            }

            GEnv.Render->add_Visual(context_id, root, item->addon_item_model->dcast_RenderVisual(), item->addon_item_transform);

            if (item->has_bone_2 && item->addon_item_model_2 != nullptr)
                GEnv.Render->add_Visual(context_id, root, item->addon_item_model_2->dcast_RenderVisual(), addon_item_transform_2);
        }
    }

    m_parent_hud_item->render_hud_mode();
}

bool attachable_hud_item::render_item_ui_query() const { return m_parent_hud_item->render_item_3d_ui_query(); }
void attachable_hud_item::render_item_ui() const { m_parent_hud_item->render_item_3d_ui(); }

Fmatrix hud_item_measures::load(const shared_str& sect_name, IKinematics* K)
{
    const bool is_16x9 = UICore::is_widescreen();
    string64 _prefix;
    xr_sprintf(_prefix, "%s", is_16x9 ? "_16x9" : "");
    string128 val_name;

    strconcat(val_name, "hands_position", _prefix);
    m_hands_attach[0] = pSettings->read_if_exists<Fvector3>(sect_name, val_name, pSettings->r_fvector3(sect_name, "hands_position_16x9"));
    strconcat(val_name, "hands_orientation", _prefix);
    m_hands_attach[1] = pSettings->read_if_exists<Fvector3>(sect_name, val_name, pSettings->r_fvector3(sect_name, "hands_orientation_16x9"));

    m_item_attach[0] = pSettings->r_fvector3(sect_name, "item_position");
    m_item_attach[1] = pSettings->r_fvector3(sect_name, "item_orientation");

    Fmatrix attach_offset;
    update(attach_offset);

    shared_str bone_name;
    m_prop_flags.set(e_fire_point, pSettings->line_exist(sect_name, "fire_bone"));
    if (m_prop_flags.test(e_fire_point))
    {
        bone_name = pSettings->r_string(sect_name, "fire_bone");
        m_fire_bone = K->LL_BoneID(bone_name);
        m_fire_point_offset = pSettings->r_fvector3(sect_name, "fire_point");
    }
    else
        m_fire_point_offset = {};

    m_prop_flags.set(e_fire_point2, pSettings->line_exist(sect_name, "fire_bone2"));
    if (m_prop_flags.test(e_fire_point2))
    {
        bone_name = pSettings->r_string(sect_name, "fire_bone2");
        m_fire_bone2 = K->LL_BoneID(bone_name);
        m_fire_point2_offset = pSettings->r_fvector3(sect_name, "fire_point2");
    }
    else
        m_fire_point2_offset = {};

    m_prop_flags.set(e_shell_point, pSettings->line_exist(sect_name, "shell_bone"));
    if (m_prop_flags.test(e_shell_point))
    {
        bone_name = pSettings->r_string(sect_name, "shell_bone");
        m_shell_bone = K->LL_BoneID(bone_name);
        m_shell_point_offset = pSettings->r_fvector3(sect_name, "shell_point");
    }
    else
        m_shell_point_offset = {};

    m_hands_offset[0][0] = {};
    m_hands_offset[1][0] = {};

    strconcat(val_name, "aim_hud_offset_pos", _prefix);
    m_hands_offset[0][1] = pSettings->read_if_exists<Fvector3>(sect_name, val_name, pSettings->read_if_exists<Fvector3>("aim_hud_offset_pos_16x9", val_name,  Fvector3().set(0.f,0.f,0.f)));
    strconcat(val_name, "aim_hud_offset_rot", _prefix);
    m_hands_offset[1][1] = pSettings->read_if_exists<Fvector3>(sect_name, val_name, pSettings->read_if_exists<Fvector3>("aim_hud_offset_rot_16x9", val_name,  Fvector3().set(0.f,0.f,0.f)));

    strconcat(val_name, "gl_hud_offset_pos", _prefix);
    m_hands_offset[0][2] = pSettings->r_fvector3(sect_name, val_name);
    strconcat(val_name, "gl_hud_offset_rot", _prefix);
    m_hands_offset[1][2] = pSettings->r_fvector3(sect_name, val_name);

    strconcat(val_name, "aim_hud_correct_offset_pos", _prefix);
    m_hands_offset[0][3] = pSettings->read_if_exists<Fvector3>(sect_name, val_name, pSettings->read_if_exists<Fvector3>("aim_hud_correct_offset_pos_16x9", val_name,  Fvector3().set(0.f,0.f,0.f)));
    strconcat(val_name, "aim_hud_correct_offset_rot", _prefix);
    m_hands_offset[1][3] = pSettings->read_if_exists<Fvector3>(sect_name, val_name, pSettings->read_if_exists<Fvector3>("aim_hud_correct_offset_rot_16x9", val_name,  Fvector3().set(0.f,0.f,0.f)));

    strconcat(val_name, "aim_hud_correct_alt_offset_pos", _prefix);
    m_hands_offset[0][4] = pSettings->read_if_exists<Fvector3>(sect_name, val_name, pSettings->read_if_exists<Fvector3>("aim_hud_correct_alt_offset_pos_16x9", val_name,  Fvector3().set(0.f,0.f,0.f)));
    strconcat(val_name, "aim_hud_correct_alt_offset_rot", _prefix);
    m_hands_offset[1][4] = pSettings->read_if_exists<Fvector3>(sect_name, val_name, pSettings->read_if_exists<Fvector3>("aim_hud_correct_alt_offset_rot_16x9", val_name,  Fvector3().set(0.f,0.f,0.f)));

    R_ASSERT2(pSettings->line_exist(sect_name, "fire_point") == pSettings->line_exist(sect_name, "fire_bone"),
        sect_name.c_str());
    R_ASSERT2(pSettings->line_exist(sect_name, "fire_point2") == pSettings->line_exist(sect_name, "fire_bone2"),
        sect_name.c_str());
    R_ASSERT2(pSettings->line_exist(sect_name, "shell_point") == pSettings->line_exist(sect_name, "shell_bone"),
        sect_name.c_str());

    load_inertion_params(sect_name);
    m_prop_flags.set(e_16x9_mode_now, is_16x9);

    return attach_offset;
}

Fmatrix hud_item_measures::load_monolithic(const shared_str& sect_name, IKinematics* K, CHudItem* owner)
{
    m_item_attach[0] = pSettings->r_fvector3(sect_name, "position");
    m_item_attach[1] = pSettings->r_fvector3(sect_name, "orientation");

    Fmatrix attach_offset;
    update(attach_offset);

    // fire bone
    if (auto* wpn = smart_cast<CWeapon*>(owner))
    {
        cpcstr fire_bone = pSettings->r_string(sect_name, "fire_bone");
        m_fire_bone = K->LL_BoneID(fire_bone);
        if (m_fire_bone >= K->LL_BoneCount())
            xrDebug::Fatal(DEBUG_INFO, "There is no '%s' bone for weapon '%s'.", fire_bone, sect_name.c_str());
        m_fire_bone2 = m_fire_bone;
        m_shell_bone = m_fire_bone;

        m_fire_point_offset = pSettings->r_fvector3(sect_name, "fire_point");
        m_fire_point2_offset = pSettings->read_if_exists<Fvector3>(sect_name, "fire_point2", m_fire_point_offset);

        if (pSettings->line_exist(owner->object().cNameSect(), "shell_particles"))
            m_shell_point_offset = pSettings->r_fvector3(sect_name, "shell_point");
        else
            m_shell_point_offset.set(0, 0, 0);

        m_hands_offset[0][0] = {};
        m_hands_offset[1][0] = {};

        if (wpn->IsZoomEnabled())
        {
            const auto load_zoom_offsets = [&](pcstr prefix, Fvector3& position, Fvector3& rotation)
            {
                string256 full_name;
                position = pSettings->r_fvector3(sect_name, strconcat(full_name, prefix, "zoom_offset"));
                rotation.x = pSettings->r_float(sect_name, strconcat(full_name, prefix, "zoom_rotate_x"));
                rotation.y = pSettings->r_float(sect_name, strconcat(full_name, prefix, "zoom_rotate_y"));
                rotation.z = pSettings->read_if_exists<float>(sect_name, strconcat(full_name, prefix, "zoom_rotate_z"), 0.f);
            };
            load_zoom_offsets("", m_hands_offset[0][1], m_hands_offset[1][1]);
            if (smart_cast<CWeaponMagazinedWGrenade*>(wpn))
            {
                load_zoom_offsets("grenade_", m_hands_offset[0][2], m_hands_offset[1][2]);
                if (wpn->GrenadeLauncherAttachable())
                    load_zoom_offsets("grenade_normal_", m_hands_offset[0][1], m_hands_offset[1][1]);
            }
        }
    }
    else
    {
        m_fire_bone  = BI_NONE;
        m_fire_bone2 = BI_NONE;
        m_shell_bone = BI_NONE;

        m_fire_point_offset  = {};
        m_fire_point2_offset = {};
        m_shell_point_offset = {};
    }

    load_inertion_params(sect_name);
    m_prop_flags.set(e_16x9_mode_now, UICore::is_widescreen());

    return attach_offset;
}

void hud_item_measures::load_inertion_params(const shared_str& sect_name)
{
    //Загрузка параметров инерции --#SM+# Begin--
    m_inertion_params.m_pitch_offset_r = READ_IF_EXISTS(pSettings, r_float, sect_name, "pitch_offset_right", PITCH_OFFSET_R);
    m_inertion_params.m_pitch_offset_n = READ_IF_EXISTS(pSettings, r_float, sect_name, "pitch_offset_up", PITCH_OFFSET_N);
    m_inertion_params.m_pitch_offset_d = READ_IF_EXISTS(pSettings, r_float, sect_name, "pitch_offset_forward", PITCH_OFFSET_D);
    m_inertion_params.m_pitch_low_limit = READ_IF_EXISTS(pSettings, r_float, sect_name, "pitch_offset_up_low_limit", PITCH_LOW_LIMIT);

    m_inertion_params.m_origin_offset = READ_IF_EXISTS(pSettings, r_float, sect_name, "inertion_origin_offset", ORIGIN_OFFSET_OLD);
    m_inertion_params.m_origin_offset_aim = READ_IF_EXISTS(pSettings, r_float, sect_name, "inertion_origin_aim_offset", ORIGIN_OFFSET_AIM_OLD);

    m_inertion_params.m_tendto_speed = READ_IF_EXISTS(pSettings, r_float, sect_name, "inertion_tendto_speed", TENDTO_SPEED);
    m_inertion_params.m_tendto_speed_aim = READ_IF_EXISTS(pSettings, r_float, sect_name, "inertion_tendto_aim_speed", TENDTO_SPEED_AIM);
    m_inertion_params.m_tendto_ret_speed = READ_IF_EXISTS(pSettings, r_float, sect_name, "inertion_tendto_ret_speed", TENDTO_SPEED_RET);
    m_inertion_params.m_tendto_ret_speed_aim = READ_IF_EXISTS(pSettings, r_float, sect_name, "inertion_tendto_ret_aim_speed", TENDTO_SPEED_RET_AIM);

    m_inertion_params.m_min_angle = READ_IF_EXISTS(pSettings, r_float, sect_name, "inertion_min_angle", INERT_MIN_ANGLE);
    m_inertion_params.m_min_angle_aim = READ_IF_EXISTS(pSettings, r_float, sect_name, "inertion_min_angle_aim", INERT_MIN_ANGLE_AIM);

    m_inertion_params.m_offset_LRUD = READ_IF_EXISTS(pSettings, r_fvector4, sect_name, "inertion_offset_LRUD", Fvector4().set(ORIGIN_OFFSET));
    m_inertion_params.m_offset_LRUD_aim = READ_IF_EXISTS(pSettings, r_fvector4, sect_name, "inertion_offset_LRUD_aim", Fvector4().set(ORIGIN_OFFSET_AIM));
    //--#SM+# End--
}

void hud_item_measures::update(Fmatrix& attach_offset)
{
    Fvector ypr = m_item_attach[1];
    ypr.mul(PI / 180.f);
    attach_offset.setHPB(ypr.x, ypr.y, ypr.z);
    attach_offset.translate_over(m_item_attach[0]);
}

void attachable_hud_item::destroy_render_models(bool bDiscard)
{
    if (m_model)
    {
        IRenderVisual* v = m_model->dcast_RenderVisual();
        m_model = nullptr;
        GEnv.Render->model_Delete(v, bDiscard);
    }
    if (m_model_2)
    {
        IRenderVisual* v2 = m_model_2->dcast_RenderVisual();
        m_model_2 = nullptr;
        GEnv.Render->model_Delete(v2, bDiscard);
    }
    if (m_model_3)
    {
        IRenderVisual* v3 = m_model_3->dcast_RenderVisual();
        m_model_3 = nullptr;
        GEnv.Render->model_Delete(v3, bDiscard);
    }
}

attachable_hud_item::~attachable_hud_item()
{
    destroy_render_models(false);
}

attachable_hud_item::attachable_hud_item(player_hud* parent, const shared_str& sect_name, IKinematicsAnimated* hands_model)
    : m_parent(parent), m_sect_name(sect_name)
{
    // Visual
    if (pSettings->line_exist(m_sect_name, "item_visual"))
    {
        m_monolithic = false;
        m_visual_name = pSettings->r_string(m_sect_name, "item_visual");
    }
    else if (pSettings->line_exist(m_sect_name, "visual"))
    {
        m_monolithic = true;
        m_visual_name = pSettings->r_string(m_sect_name, "visual");
    }
    R_ASSERT3(!m_visual_name.empty(), "Missing 'item_visual' from weapon hud section.", m_sect_name.c_str());

    shared_str model_suffix = pSettings->read_if_exists<pcstr>(m_sect_name.c_str(), "model_cache_suffix", "");
    // Sparse indices: only listed hud_material_N lines are applied (no need for 1..N-1 placeholders).
    constexpr u16 kMaxWeaponSkinMaterialSlots = 64;
    auto load_hud_materials = [&](const char* format) {
        shared_str line_name;
        shared_str material_value;
        shared_str material_key;

        for (u16 index = 1; index <= kMaxWeaponSkinMaterialSlots; ++index)
        {
            line_name = make_string(format, index).c_str();
            if (!pSettings->line_exist(m_sect_name.c_str(), line_name.c_str()))
                continue;

            string256 dds_path = "", shader_name = "";
            material_value = pSettings->r_string(m_sect_name.c_str(), line_name.c_str());
            _GetItem(material_value.c_str(), 0, dds_path);
            _GetItem(material_value.c_str(), 1, shader_name);
            string256 low_name;
            xr_strcpy(low_name, m_visual_name.c_str());
            if (strext(low_name))
                *strext(low_name) = 0;
            material_key = make_string("%s:%d%s", low_name, index, model_suffix.c_str()).c_str();

            GEnv.Render->emplace_texture_replacements(material_key, dds_path);
        }
    };

    load_hud_materials("hud_material_%d");

    m_model = smart_cast<IKinematics*>(GEnv.Render->model_Create(m_visual_name.c_str(), model_suffix.c_str()));
    m_model_2 = smart_cast<IKinematics*>(GEnv.Render->model_Create(m_visual_name.c_str()));
    m_model_3 = smart_cast<IKinematics*>(GEnv.Render->model_Create(m_visual_name.c_str()));

    m_attach_place_idx = pSettings->read_if_exists<u16>(m_sect_name, "attach_place_idx", 0);

    // Переопределения ослабления пинка выстрела в прицеливании; отрицательное - берётся cvar.
    m_shot_aim_factor = pSettings->read_if_exists<float>(m_sect_name, "shot_aim_hud_factor", -1.f);
    m_shot_aim_kick_time = pSettings->read_if_exists<float>(m_sect_name, "shot_aim_hud_kick_time", -1.f);
    m_shot_aim_kick_fade = pSettings->read_if_exists<float>(m_sect_name, "shot_aim_hud_kick_fade", -1.f);

    auto visual = hands_model->dcast_PKinematics();

    IKinematicsAnimated* animatedHudItem;
    if (!m_monolithic && hands_model)
        animatedHudItem = hands_model;
    else
        animatedHudItem = smart_cast<IKinematicsAnimated*>(m_model);

    m_hand_motions.load(animatedHudItem, m_sect_name);

    set_rest_poses();
    reload_measures();
    calc_addon_aim_offset();
}

void attachable_hud_item::set_rest_poses()
{
    set_idle_anm_for_second_model();
    set_idle_anm_for_third_model();
}

void attachable_hud_item::set_idle_anm_for_second_model()
{
    // Опорная поза прицеливания.
    set_static_idle_pose(m_model_2, m_parent ? m_parent->m_model_2 : nullptr, "anm_idle_aim");
}

void attachable_hud_item::set_idle_anm_for_third_model()
{
    // Опорная поза от бедра. Отличается от прицельной, поэтому нужна отдельная копия
    // моделей: иначе точка ЛЦУ уезжала бы из центра в одном из двух положений худа.
    set_static_idle_pose(m_model_3, m_parent ? m_parent->m_model_3 : nullptr, "anm_idle");
}

void attachable_hud_item::set_static_idle_pose(
    IKinematics* itemModel, IKinematicsAnimated* handsModel, pcstr preferred_anim)
{
    if (!m_parent || !m_parent_hud_item || !itemModel || !handsModel)
        return;

    CWeapon* wpn = smart_cast<CWeapon*>(m_parent_hud_item);
    if (!wpn)
        return;

    // Помимо системы аттачей поза прицеливания нужна ослаблению пинка выстрела
    // (player_hud::apply_shot_aim_kick) у любого немонолитного худа.
    if (!wpn->bUseAttachmentSystem && m_monolithic)
        return;

    // Обе опорные позы обязаны найти хоть какую-то анимацию, иначе одна модель осталась бы
    // в bind-позе, и точка ЛЦУ уезжала бы из центра в соответствующем положении худа.
    const pcstr fallbacks[] = { preferred_anim, "anm_idle", "anm_idle_aim", "anm_idle_0" };

    shared_str anm_name;
    const player_hud_motion* anm = nullptr;
    for (const pcstr candidate : fallbacks)
    {
        anm_name = candidate;
        anm = m_hand_motions.find_motion(anm_name);
        if (anm)
            break;
    }

    if (!anm)
        return;

    u8 rnd_idx = u8(-1);
    const CMotionDef* md = nullptr;
    anim_play(anm_name, false, md, rnd_idx, itemModel, handsModel, true);
}

void attachable_hud_item::rest_bone_transform(u16 bone_id, float zoom_factor, Fmatrix& dst) const
{
    if (bone_id == BI_NONE)
    {
        dst.identity();
        return;
    }

    IKinematics* aim_model = m_model_2 ? m_model_2 : m_model;
    IKinematics* hip_model = m_model_3 ? m_model_3 : aim_model;
    if (!aim_model)
    {
        dst.identity();
        return;
    }

    blend_rest_pose(dst, hip_model->LL_GetTransform(bone_id), aim_model->LL_GetTransform(bone_id), zoom_factor);
}

float attachable_hud_item::shot_aim_kick_weight()
{
    CWeapon* wpn = smart_cast<CWeapon*>(m_parent_hud_item);
    if (!wpn || m_monolithic || g_hud_shot_aim_mode <= 0)
    {
        m_shot_aim_phase = 0.f;
        return 0.f;
    }

    const float kick_time = m_shot_aim_kick_time >= 0.f ? m_shot_aim_kick_time : g_hud_shot_aim_kick_time;
    const float kick_fade = m_shot_aim_kick_fade >= 0.f ? m_shot_aim_kick_fade : g_hud_shot_aim_kick_fade;

    // Окно пинка: от старта анимации выстрела фаза 1 до kick_time, затем линейно до 0 за kick_fade.
    // Дальше (передёргивание затвора, возврат) анимация идёт как есть.
    const shared_str& motion = wpn->CurrentHudMotion();
    const u32 start = wpn->CurrentHudMotionStartTime();
    const bool shot_motion = start != 0 && motion.size() &&
        0 == strncmp(motion.c_str(), "anm_shot", sizeof("anm_shot") - 1);

    if (shot_motion)
    {
        if (start != m_shot_aim_motion_start)
        {
            // Окно задано во времени анимации, а таймер идёт в реальном: учитываем скорость
            // проигрывания так же, как player_hud::motion_length().
            m_shot_aim_motion_start = start;
            float speed = 1.f;
            if (const CMotionDef* md = wpn->CurrentHudMotionDef())
                speed *= md->Speed();
            if (const player_hud_motion* pm = m_hand_motions.find_motion(motion))
                speed *= CalcMotionSpeed(pm->m_base_name, pm->m_anim_speed);
            m_shot_aim_motion_speed = speed > EPS ? speed : 1.f;
        }

        const float t = float(Device.dwTimeGlobal - start) * m_shot_aim_motion_speed;
        if (t <= kick_time)
            m_shot_aim_phase = 1.f;
        else if (kick_fade > EPS)
            m_shot_aim_phase = clampr(1.f - (t - kick_time) / kick_fade, 0.f, 1.f);
        else
            m_shot_aim_phase = 0.f;
    }
    else if (m_shot_aim_phase > 0.f)
    {
        // Анимацию выстрела сменила другая раньше конца окна: доводим затухание по реальному
        // времени, иначе поза за один кадр вернулась бы к полной амплитуде.
        m_shot_aim_phase = kick_fade > EPS ? std::max(0.f, m_shot_aim_phase - Device.fTimeDelta * 1000.f / kick_fade) : 0.f;
    }

    if (m_shot_aim_phase <= 0.f)
        return 0.f;

    // Режим подствольника: прицел и опорная поза другие, не трогаем.
    if (const auto* gl = smart_cast<const CWeaponMagazinedWGrenade*>(wpn); gl && gl->m_bGrenadeMode)
        return 0.f;

    // Режим 1 - только 3D-прицелы (у них окуляр в нескольких см от камеры), 2 - любое прицеливание.
    if (g_hud_shot_aim_mode == 1 && (g_3d_scope_type == 0 || !wpn->IsScopeAttached()))
        return 0.f;

    const float w_ads = clampr(wpn->GetZRotatingFactor(), 0.f, 1.f);
    if (w_ads <= EPS)
        return 0.f;

    // Доля пинка, которая остаётся: секция прицела-аддона, иначе hud-секция, иначе cvar.
    float factor = m_shot_aim_factor >= 0.f ? m_shot_aim_factor : g_hud_shot_aim_factor;

    shared_str scope_sect;
    if (wpn->bUseAttachmentSystem)
    {
        const auto addon = wpn->GetAddonMainScope();
        if (addon.second)
            scope_sect = addon.second->addon_item_name;
    }
    else if (wpn->IsScopeAttached())
        scope_sect = wpn->GetScopeName();

    if (scope_sect != m_shot_aim_scope_sect)
    {
        m_shot_aim_scope_sect = scope_sect;
        m_shot_aim_scope_factor = scope_sect.size() && pSettings->section_exist(scope_sect) ?
            pSettings->read_if_exists<float>(scope_sect, "shot_aim_hud_factor", -1.f) :
            -1.f;
    }
    if (m_shot_aim_scope_factor >= 0.f)
        factor = m_shot_aim_scope_factor;

    factor = clampr(factor, 0.f, 1.f);

    // smoothstep: на стыке окна и затухания коэффициент меняется без излома.
    const float w_shot = m_shot_aim_phase * m_shot_aim_phase * (3.f - 2.f * m_shot_aim_phase);
    return w_ads * w_shot * (1.f - factor);
}

void attachable_hud_item::calc_addon_aim_offset()
{
    CWeapon* wpn = smart_cast<CWeapon*>(m_parent_hud_item);
    if (!wpn)
        return;
    if (!wpn->bUseAttachmentSystem)
        return;

    auto addon = wpn->GetAddonMainScope();
    if (addon.second)
    {
        if (addon.second->has_second_aim_offset && !addon.second->has_scope_texture && !(xr_strcmp(addon.second->addon_type, "colim_scope") && addon.second->on_first_line))
        {
            m_measures.m_hands_offset[0][1].set(addon.second->calc_second_aim_offset);
            m_measures.m_hands_offset[1][1].set(addon.second->calc_second_aim_rot);
        }
        else
        {
            m_measures.m_hands_offset[0][1].set(addon.second->calc_aim_offset);
            m_measures.m_hands_offset[1][1].set(addon.second->calc_aim_rot);
        }
    }
}
void attachable_hud_item::reload_measures()
{
    if (m_monolithic)
        m_attach_offset = m_measures.load_monolithic(m_sect_name, m_model, m_parent_hud_item);
    else
        m_attach_offset = m_measures.load(m_sect_name, m_model);
}

u32 attachable_hud_item::anim_play(const shared_str& anm_name_b, BOOL bMixIn, const CMotionDef*& md, u8& rnd_idx)
{
    return anim_play(anm_name_b, bMixIn, md, rnd_idx, m_model, m_parent->m_model, false);
}
u32 attachable_hud_item::anim_play(const shared_str& anm_name_b, BOOL bMixIn, const CMotionDef*& md, u8& rnd_idx,
    IKinematics* itemModel, IKinematicsAnimated* handsModel, bool bStaticPose)
{
    string256 anim_name_r;
    bool is_16x9 = UICore::is_widescreen();
    if (strstr(anm_name_b.c_str(), "_16x9"))
        is_16x9 = false;

    xr_sprintf(anim_name_r, "%s%s", anm_name_b.c_str(), m_attach_place_idx == 1 && is_16x9 ? "_16x9" : "");

    const player_hud_motion* anm = m_hand_motions.find_motion(anim_name_r);

    R_ASSERT2(anm, make_string("model [%s] has no motion alias defined [%s]", m_sect_name.c_str(), anim_name_r).c_str());
    R_ASSERT2(anm->m_animations.size(), make_string("model [%s] has no motion defined in motion_alias [%s]",
                                            m_visual_name.c_str(), anim_name_r)
                                            .c_str());

    // gwd_skills (spec.md A17): the reload / draw speed of the actor; the length below uses the same speed
    const float speed = CalcMotionSpeed(anm->m_base_name, anm->m_anim_speed) * GwActorMotionFactor(anm_name_b.c_str());

    // Поза покоя должна быть детерминированной: для неё всегда берём первый вариант анимации,
    // иначе опорная точка ЛЦУ прыгала бы между вариантами при каждом перепримировании.
    rnd_idx = bStaticPose ? u8(0) : (u8)Random.randI(anm->m_animations.size());
    const motion_descr& M = anm->m_animations[rnd_idx];

    IKinematicsAnimated* ka = smart_cast<IKinematicsAnimated*>(itemModel);
    const u32 ret = m_parent->anim_play(
        m_attach_place_idx, M.mid, bMixIn, md, speed, m_monolithic ? ka : nullptr, handsModel, bStaticPose);

    if (ka)
    {
        shared_str item_anm_name;
        if (anm->m_base_name != anm->m_additional_name)
            item_anm_name = anm->m_additional_name;
        else
            item_anm_name = M.name;

        MotionID M2 = ka->ID_Cycle_Safe(item_anm_name);
        if (!M2.valid())
            M2 = ka->ID_Cycle_Safe("idle");
        else if (bDebug)
            Msg("playing item animation [%s]", item_anm_name.c_str());

        R_ASSERT3(M2.valid(), "model has no motion [idle] ", m_visual_name.c_str());

        if (!m_monolithic)
        {
            const u16 root_id = itemModel->LL_GetBoneRoot();
            CBoneInstance& root_binst = itemModel->LL_GetBoneInstance(root_id);
            root_binst.set_callback_overwrite(TRUE);
            root_binst.mTransform.identity();
        }

        const u16 pc = ka->partitions().count();
        for (u16 pid = 0; pid < pc; ++pid)
        {
            if (bStaticPose)
            {
                CBlend* B = ka->LL_SetInitialPartPose(pid, M2, false, 1.0f, 1.0f, 1.0f, false, nullptr, nullptr);
                if (!B)
                    continue;
            }
            else
            {
                CBlend* B = ka->PlayCycle(pid, M2, bMixIn);
                if (!B)
                    continue;
                B->speed *= speed;
            }
        }

        itemModel->CalculateBones_Invalidate();
    }

    R_ASSERT2(m_parent_hud_item, "parent hud item is NULL");
    CPhysicItem& parent_object = m_parent_hud_item->object();
    // R_ASSERT2		(parent_object, "object has no parent actor");
    // IGameObject*		parent_object = static_cast_checked<IGameObject*>(&m_parent_hud_item->object());

    // Статическая поза - служебная выборка кадра, а не проигрывание анимации: камерный
    // эффектор для неё запускать нельзя, иначе он сбросит эффектор текущей анимации.
    if (!bStaticPose && IsGameTypeSingle() && parent_object.H_Parent() == Level().CurrentControlEntity())
    {
        CActor* current_actor = static_cast_checked<CActor*>(Level().CurrentControlEntity());
        VERIFY(current_actor);

        string_path ce_path;
        string_path anm_name;
        strconcat(anm_name, "camera_effects" DELIMITER "weapon" DELIMITER, M.name.c_str(), ".anm");
        if (FS.exist(ce_path, "$game_anims$", anm_name))
        {
            CEffectorCam* ec = current_actor->Cameras().GetCamEffector(eCEWeaponAction);
            if (ec)
                current_actor->Cameras().RemoveCamEffector(eCEWeaponAction);

            CAnimatorCamEffector* e = xr_new<CAnimatorCamEffector>();
            e->SetType(eCEWeaponAction);
            e->SetHudAffect(false);
            e->SetCyclic(false);
            e->Start(anm_name);
            current_actor->Cameras().AddCamEffector(e);
        }
    }
    return ret;
}

player_hud::~player_hud()
{
    if (m_model)
    {
        IRenderVisual* v = m_model->dcast_RenderVisual();
        GEnv.Render->model_Delete(v);
    }
    if (m_model_2)
    {
        IRenderVisual* v = m_model_2->dcast_RenderVisual();
        GEnv.Render->model_Delete(v);
    }
    if (m_model_3)
    {
        IRenderVisual* v = m_model_3->dcast_RenderVisual();
        GEnv.Render->model_Delete(v);
    }

    for (auto& [name, item] : m_pool)
    {
        xr_delete(item);
    }
    m_pool.clear();
}

void player_hud::load(const shared_str& player_hud_sect)
{
    GW_OVERLAP_HAZARD("player_hud::load");
    if (player_hud_sect == m_sect_name)
        return;

    m_sect_name = player_hud_sect;

    const bool b_reload = m_model != nullptr;
    if (m_model)
    {
        IRenderVisual* v = m_model->dcast_RenderVisual();
        GEnv.Render->model_Delete(v);
        m_model=nullptr;
    }
    if (m_model_2)
    {
        IRenderVisual* v=m_model_2->dcast_RenderVisual();
        GEnv.Render->model_Delete(v);
        m_model_2=nullptr;
    }
    if (m_model_3)
    {
        IRenderVisual* v=m_model_3->dcast_RenderVisual();
        GEnv.Render->model_Delete(v);
        m_model_3=nullptr;
    }

    if (!pSettings->section_exist(m_sect_name))
    {
        if (b_reload)
        {
            if (m_attached_item)
                m_attached_item->m_parent_hud_item->on_a_hud_attach();
        }

        return;
    }

    m_visual_name = pSettings->r_string(m_sect_name, "visual");
    m_model = smart_cast<IKinematicsAnimated*>(GEnv.Render->model_Create(m_visual_name.c_str()));
    m_model_2 = smart_cast<IKinematicsAnimated*>(GEnv.Render->model_Create(m_visual_name.c_str()));
    m_model_3 = smart_cast<IKinematicsAnimated*>(GEnv.Render->model_Create(m_visual_name.c_str()));

    if (!m_model || !m_model_2 || !m_model_3)
    {
        if (m_model)
        {
            IRenderVisual* v = m_model->dcast_RenderVisual();
            GEnv.Render->model_Delete(v);
            m_model = nullptr;
        }
        if (m_model_2)
        {
            IRenderVisual* v2 = m_model_2->dcast_RenderVisual();
            GEnv.Render->model_Delete(v2);
            m_model_2 = nullptr;
        }
        if (m_model_3)
        {
            IRenderVisual* v3 = m_model_3->dcast_RenderVisual();
            GEnv.Render->model_Delete(v3);
            m_model_3 = nullptr;
        }
#ifndef MASTER_GOLD
        Msg("! player_hud::load: model_Create failed for [%s]", m_visual_name.c_str());
#endif
        return;
    }

    load_ancors();
    if (this == g_player_hud[0])
        gw_fists::reset_model();

    if (!b_reload)
    {
        m_model->PlayCycle("hand_idle_doun");
    }
    else
    {
        // Save reference to the currently attached CHudItem before clearing the pool.
        // MotionIDs cached in attachable_hud_item::m_hand_motions are resolved against a
        // specific IKinematicsAnimated model at creation time.  When the hands model changes
        // (e.g. equipping/removing an outfit with a custom player_hud_section), those cached
        // MotionIDs become stale (wrong slot/idx for the new model), causing "motion sample OOR"
        // errors and broken hand geometry.  Clearing the pool forces re-creation of
        // attachable_hud_item with fresh MotionIDs resolved against the new model.
        CHudItem* saved_item = m_attached_item ? m_attached_item->m_parent_hud_item : nullptr;
        m_attached_item = nullptr;
        for (auto& [name, item] : m_pool)
            xr_delete(item);
        m_pool.clear();

        if (saved_item)
        {
            attach_item(saved_item);
            // Force aim offset recalculation for weapons with attachment system.
            // After clearing the pool the new attachable_hud_item has fresh bone transforms
            // that may differ from the cached values, so the aim offset must be recomputed.
            if (CWeapon* wpn = smart_cast<CWeapon*>(saved_item))
            {
                if (wpn->bUseAttachmentSystem)
                    wpn->calc_aim_addon_offset();
            }
            hud_aim_offset_update_interval = 0;
        }
    }
    m_model->dcast_PKinematics()->CalculateBones_Invalidate();
    m_model->dcast_PKinematics()->CalculateBones(TRUE);
    m_model_2->dcast_PKinematics()->CalculateBones_Invalidate();
    m_model_2->dcast_PKinematics()->CalculateBones(TRUE);
    m_model_3->dcast_PKinematics()->CalculateBones_Invalidate();
    m_model_3->dcast_PKinematics()->CalculateBones(TRUE);
}

void player_hud::load_ancors()
{
    m_ancors.clear();
    const CInifile::Sect& _sect = pSettings->r_section(m_sect_name);
    for (const auto& [name, bone] : _sect.Data)
    {
        if (0 == strncmp(name.c_str(), "ancor_", sizeof("ancor_") - 1))
        {
            m_ancors.emplace_back(m_model->dcast_PKinematics()->LL_BoneID(bone));
        }
    }
}

void player_hud::set_detector_state(const u32 state)
{
    if(!m_attached_item)
        return;

    CCustomDetector* detector = smart_cast<CCustomDetector*>(m_attached_item->m_parent_hud_item);
    if (!detector)
        return;

    // An aim / bolt throw state of the weapon must not cut the show or the hide of the detector: the cut eShowing never
    // makes the detector active and the cut eHiding leaves it in the hand
    const u32 cur = detector->GetState();
    if (cur == CHUDState::eShowing || cur == CHUDState::eHiding || cur == CHUDState::eHidden)
        return;

    detector->SwitchState(state);
}

void player_hud::set_bone_visible(const shared_str& bone_name, BOOL bVisibility, BOOL bSilent)
{
    if (!m_model)
        return; // no hands model yet (see after_detach_item_idx)
    const u16 bone_id = m_model->dcast_PKinematics()->LL_BoneID(bone_name);

    if (bone_id == BI_NONE)
    {
        if (bSilent)
            return;
        R_ASSERT2(false, make_string("model [%s] has no bone [%s]", m_visual_name.c_str(), bone_name.c_str()).c_str());
    }

    const BOOL bVisibleNow = m_model->dcast_PKinematics()->LL_GetBoneVisible(bone_id);
    if (bVisibleNow != bVisibility)
        m_model->dcast_PKinematics()->LL_SetBoneVisible(bone_id, bVisibility, TRUE);
}

bool player_hud::render_item_ui_query() const
{
    bool res = false;
    if (m_attached_item)
        res |= m_attached_item->render_item_ui_query();

    return res;
}

void player_hud::render_item_ui() const
{
    if (m_attached_item)
        m_attached_item->render_item_ui();
}

u32 player_hud::play_fists(pcstr clip, float speed, bool mix)
{
    if (!m_model)
        return u32(-1);
    const MotionID id = m_model->ID_Cycle_Safe(clip);
    if (!id.valid())
        return u32(-1);
    const CMotionDef* md = nullptr;
    const u32 duration = motion_length(id, md, speed, nullptr);
    if (!mix)
    {
        set_bone_visible("l_clavicle", TRUE, TRUE);
        set_bone_visible("r_clavicle", TRUE, TRUE);
    }
    const float blendRate = gw_fists::stride_clip() && xr_strcmp(clip, gw_fists::stride_clip()) == 0 ? 6.5f : 12.f;
    for (u16 i = 0; i < m_model->partitions().count(); ++i)
        m_model->LL_PlayCycle(i, id, mix, blendRate, blendRate, md->Dequantize(md->speed) * speed,
            duration != 0, nullptr, nullptr);
    m_model->dcast_PKinematics()->CalculateBones_Invalidate();
    return duration;
}

void player_hud::render_hud(u32 context_id, IRenderable* root)
{
    attachable_hud_item* item0 = m_attached_item;

    if (!item0)
    {
        if (this == g_player_hud[0] && m_model && gw_fists::visible())
            GEnv.Render->add_Visual(context_id, root, m_model->dcast_RenderVisual(), m_transform);
        return;
    }

    const bool b_r0 = item0 && item0->need_renderable();

    if (!b_r0)
        return;

    if (m_model)
        GEnv.Render->add_Visual(context_id, root, m_model->dcast_RenderVisual(), m_transform);
    if (m_model_2 && debug_show_second_wpn_model)
        GEnv.Render->add_Visual(context_id, root, m_model_2->dcast_RenderVisual(), m_second_transform);
    if (m_model_3 && debug_show_thrid_wpn_model)
        GEnv.Render->add_Visual(context_id, root, m_model_3->dcast_RenderVisual(), m_rest_transform);

    if (item0)
        item0->render(context_id, root);
}

#include "xrCore/Animation/Motion.hpp"

u32 player_hud::motion_length(const shared_str& anim_name, const shared_str& hud_name, const CMotionDef*& md,
    float speed_factor /*= 1.f*/)
{
    // No GwActorMotionFactor here: the length by name serves the items of NPCs as well (no HUD data), the caller
    // passes the actor's factor in speed_factor for the actor's own item
    const float speed = CalcMotionSpeed(anim_name, 1.0f) * speed_factor;
    attachable_hud_item* pi = create_hud_item(hud_name);
    const player_hud_motion* pm = pi->m_hand_motions.find_motion(anim_name);

    if (!pm)
        return 100; // ms TEMPORARY
    R_ASSERT2(pm,
        make_string("hudItem model [%s] has no motion with alias [%s]", hud_name.c_str(), anim_name.c_str()).c_str());
    IKinematicsAnimated* model = pi->m_monolithic ? smart_cast<IKinematicsAnimated*>(pi->m_model) : nullptr;
    return motion_length(pm->m_animations[0].mid, md, speed, model);
}

u32 player_hud::motion_length(const MotionID& M, const CMotionDef*& md, float speed, IKinematicsAnimated* itemModel) const
{
    IKinematicsAnimated* model = itemModel ? itemModel : m_model;
    md = model->LL_GetMotionDef(M);
    VERIFY(md);
    if (md->flags & esmStopAtEnd)
    {
        if (!model->LL_ValidateBoneMonition(M))
            return 0;

        CMotion* motion = model->LL_GetRootMotion(M);
        return iFloor(0.5f + 1000.f * motion->GetLength() / (md->Dequantize(md->speed) * speed));
    }
    return 0;
}

void player_hud::update(const Fmatrix& cam_trans)
{
    Fmatrix trans = cam_trans;
    if (psHUD_Flags.test(HUD_LEFT_HANDED))
    {
        // faster than multiplication by flip matrix
        trans.m[0][0] = -trans.m[0][0];
        trans.m[0][1] = -trans.m[0][1];
        trans.m[0][2] = -trans.m[0][2];
        trans.m[0][3] = -trans.m[0][3];
    }

    attachable_hud_item* item0 = m_attached_item;

    // Сырая худ-камера: опора для решателя прицельных оффсетов аддонов.
    if (item0)
        item0->hud_transform.set(trans);

    // P19b (14-spike-instrumentation.md): stages of the HUD update, PERF_STAGE actor_hud/* (two calls per frame)
    {
        PERF_STAGE("actor_hud/inertion", actor_hud_inertion);
        update_inertion(trans);
    }

    // База позы покоя для ЛЦУ. update_inertion() даёт компенсацию наклона камеры - она
    // зависит только от текущего питча, а не от движения, поэтому это часть покоя, а не
    // анимация. Смещение прицеливания добавится ниже, когда update_additional() его посчитает.
    Fmatrix rest_cam;
    rest_cam.set(trans);

    // Заполняет CWeapon::m_hud_zoom_offset смещением прицеливания текущего кадра.
    {
        PERF_STAGE("actor_hud/additional", actor_hud_additional);
        update_additional(trans);
    }


    const bool monolithic = item0 && item0->m_monolithic;
    if (!m_model || monolithic)
        m_transform = trans;
    else
    {
        Fvector ypr{};
        if (item0)
            ypr = item0->hands_attach_rot();
        else if (this == g_player_hud[0] && gw_fists::visible())
            ypr.y = 5.143f;

        ypr.mul(PI / 180.f);

        Fvector tmp{};
        if (item0)
            tmp = item0->hands_attach_pos();
        else if (this == g_player_hud[0] && gw_fists::visible())
            gw_fists::pose(trans, tmp);

        m_attach_offset.setHPB(ypr.x, ypr.y, ypr.z);
        m_attach_offset.translate_over(tmp);
        m_transform.mul(trans, m_attach_offset);
        if (item0)
        {
            m_second_transform.mul(item0->hud_transform, m_attach_offset);

            // Всё, что осталось в trans сверх rest_cam (стрейф, инерция оружия, покачивание
            // анимации) - это анимация: точка ЛЦУ должна смещаться вместе с ней, а не
            // компенсировать её. Поэтому в позу покоя входит только смещение прицеливания.
            if (const CWeapon* wpn = smart_cast<const CWeapon*>(item0->m_parent_hud_item))
                rest_cam.mulB_43(wpn->GetHudZoomOffset());

            m_rest_transform.mul(rest_cam, m_attach_offset);
        }

        PERF_STAGE("actor_hud/hands_bones", actor_hud_hands);
        m_model->UpdateTracks();
        if (!item0 && this == g_player_hud[0])
        {
            // Sync only the locomotion clip. Let the outgoing clip finish its own fade.
            if (pcstr clip = gw_fists::stride_clip())
            {
                const MotionID id = m_model->ID_Cycle_Safe(clip);
                const float phase = gw_fists::stride_phase();
                for (u16 part = 0; part < m_model->partitions().count(); ++part)
                    for (u32 b = 0; b < m_model->LL_PartBlendsCount(part); ++b)
                    {
                        CBlend* blend = m_model->LL_PartBlend(part, b);
                        if (blend && blend->motionID == id)
                            blend->timeCurrent = phase * blend->timeTotal;
                    }
            }
        }
        m_model->dcast_PKinematics()->CalculateBones_Invalidate();
        m_model->dcast_PKinematics()->CalculateBones(TRUE);
        m_model_2->UpdateTracks();
        m_model_2->dcast_PKinematics()->CalculateBones_Invalidate();
        m_model_2->dcast_PKinematics()->CalculateBones(TRUE);
        m_model_3->UpdateTracks();
        m_model_3->dcast_PKinematics()->CalculateBones_Invalidate();
        m_model_3->dcast_PKinematics()->CalculateBones(TRUE);

        // После костей рук и до обновления предмета: предмет строится от m_transform.
        if (item0)
            apply_shot_aim_kick(*item0);
    }

    if (item0)
    {
        {
            PERF_STAGE("actor_hud/item_bones", actor_hud_item);
            item0->update(true);
        }

        // Точку ЛЦУ считаем здесь, а не в CWeapon::UpdateCL(): иначе луч строился бы по
        // трансформациям худа прошлого кадра и отставал при поворотах камеры.
        if (CWeapon* wpn = smart_cast<CWeapon*>(item0->m_parent_hud_item))
        {
            PERF_STAGE("actor_hud/laser_dots", actor_hud_laser);
            wpn->UpdateLaserDots();
        }
    }
}

u32 player_hud::anim_play(u16 part, const MotionID& M, BOOL bMixIn, const CMotionDef*& md, float speed, IKinematicsAnimated* itemModel)
{
    return anim_play(part, M, bMixIn, md, speed, itemModel, m_model, false);
}
u32 player_hud::anim_play(u16 part, const MotionID& M, BOOL bMixIn, const CMotionDef*& md, float speed, IKinematicsAnimated* itemModel, IKinematicsAnimated* model, bool bStaticPose)
{
    if (!itemModel && model)
    {
        u16 part_id = u16(-1);
        // if (g_player_hud[0]->attached_item() && g_player_hud[1]->attached_item())
        //     part_id = model->partitions().part_id((part == 0) ? "right_hand" : "left_hand");

        const u16 pc = model->partitions().count();
        for (u16 pid = 0; pid < pc; ++pid)
        {
            if (pid == 0 || pid == part_id || part_id == u16(-1))
            {
                if (bStaticPose)
                {
                    CBlend* B = model->LL_SetInitialPartPose(pid, M, false, 1.0f, 1.0f, 1.0f, false, nullptr, nullptr);
                    if (!B)
                        continue;
                }
                else
                {
                    CBlend* B = model->PlayCycle(pid, M, bMixIn);
                    if (!B)
                        continue;
                    B->speed *= speed;
                }

            }
        }
        model->dcast_PKinematics()->CalculateBones_Invalidate();
    }

    return motion_length(M, md, speed, itemModel);
}

void player_hud::update_additional(Fmatrix& trans) const
{
    if (m_attached_item)
        m_attached_item->update_hud_additional(trans);
}

void player_hud::update_inertion(Fmatrix& trans) const
{
    if (inertion_allowed())
    {
        attachable_hud_item* pMainHud = m_attached_item;

        Fmatrix xform;
        Fvector& origin = trans.c;
        xform = trans;

        static Fvector st_last_dir = {0, 0, 0};

        // load params
        hud_item_measures::inertion_params inertion_data;
        if (pMainHud != NULL)
        { // Загружаем параметры инерции из основного худа
            inertion_data.m_pitch_offset_r       = pMainHud->m_measures.m_inertion_params.m_pitch_offset_r;
            inertion_data.m_pitch_offset_n       = pMainHud->m_measures.m_inertion_params.m_pitch_offset_n;
            inertion_data.m_pitch_offset_d       = pMainHud->m_measures.m_inertion_params.m_pitch_offset_d;
            inertion_data.m_pitch_low_limit      = pMainHud->m_measures.m_inertion_params.m_pitch_low_limit;
            inertion_data.m_origin_offset        = pMainHud->m_measures.m_inertion_params.m_origin_offset;
            inertion_data.m_origin_offset_aim    = pMainHud->m_measures.m_inertion_params.m_origin_offset_aim;
            inertion_data.m_offset_LRUD          = pMainHud->m_measures.m_inertion_params.m_offset_LRUD;
            inertion_data.m_offset_LRUD_aim      = pMainHud->m_measures.m_inertion_params.m_offset_LRUD_aim;
            inertion_data.m_tendto_speed         = pMainHud->m_measures.m_inertion_params.m_tendto_speed;
            inertion_data.m_tendto_speed_aim     = pMainHud->m_measures.m_inertion_params.m_tendto_speed_aim;
            inertion_data.m_tendto_ret_speed     = pMainHud->m_measures.m_inertion_params.m_tendto_ret_speed;
            inertion_data.m_tendto_ret_speed_aim = pMainHud->m_measures.m_inertion_params.m_tendto_ret_speed_aim;
            inertion_data.m_min_angle            = pMainHud->m_measures.m_inertion_params.m_min_angle;
            inertion_data.m_min_angle_aim        = pMainHud->m_measures.m_inertion_params.m_min_angle_aim;
        }
        else
        { // Загружаем дефолтные параметры инерции
            inertion_data.m_pitch_offset_r       = PITCH_OFFSET_R;
            inertion_data.m_pitch_offset_n       = PITCH_OFFSET_N;
            inertion_data.m_pitch_offset_d       = PITCH_OFFSET_D;
            inertion_data.m_pitch_low_limit      = PITCH_LOW_LIMIT;
            inertion_data.m_origin_offset        = ORIGIN_OFFSET_OLD;
            inertion_data.m_origin_offset_aim    = ORIGIN_OFFSET_AIM_OLD;

            inertion_data.m_offset_LRUD.set       (ORIGIN_OFFSET);
            inertion_data.m_offset_LRUD_aim.set   (ORIGIN_OFFSET_AIM);

            inertion_data.m_tendto_speed         = TENDTO_SPEED;
            inertion_data.m_tendto_speed_aim     = TENDTO_SPEED_AIM;
            inertion_data.m_tendto_ret_speed     = TENDTO_SPEED_RET;
            inertion_data.m_tendto_ret_speed_aim = TENDTO_SPEED_RET_AIM;
            inertion_data.m_min_angle            = INERT_MIN_ANGLE;
            inertion_data.m_min_angle_aim        = INERT_MIN_ANGLE_AIM;
        }

        // Replaced by CWeapon::UpdateHudAdditional()
        // Very FPS sensitive and hard to control
        /*
        // calc difference
        Fvector diff_dir;
        diff_dir.sub(xform.k, st_last_dir);

        // clamp by PI_DIV_2
        Fvector last;
        last.normalize_safe(st_last_dir);
        float dot = last.dotproduct(xform.k);
        if (dot < EPS)
        {
            Fvector v0;
            v0.crossproduct(st_last_dir, xform.k);
            st_last_dir.crossproduct(xform.k, v0);
            diff_dir.sub(xform.k, st_last_dir);
        }

        // tend to forward
        float _tendto_speed, _origin_offset;
        if (pMainHud != NULL && pMainHud->m_parent_hud_item->GetCurrentHudOffsetIdx() > 0)
        { // Худ в режиме "Прицеливание"
            float factor = pMainHud->m_parent_hud_item->GetInertionFactor();
            _tendto_speed = inertion_data.m_tendto_speed_aim - (inertion_data.m_tendto_speed_aim - inertion_data.m_tendto_speed) * factor;
            _origin_offset =
                inertion_data.m_origin_offset_aim - (inertion_data.m_origin_offset_aim - inertion_data.m_origin_offset) * factor;
        }
        else
        { // Худ в режиме "От бедра"
            _tendto_speed = inertion_data.m_tendto_speed;
            _origin_offset = inertion_data.m_origin_offset;
        }

        // Фактор силы инерции
        if (pMainHud != NULL)
        {
            float power_factor = pMainHud->m_parent_hud_item->GetInertionPowerFactor();
            _tendto_speed *= power_factor;
            _origin_offset *= power_factor;
        }

        st_last_dir.mad(diff_dir, _tendto_speed * Device.fTimeDelta);
        origin.mad(diff_dir, _origin_offset);
        */
        // pitch compensation
        float pitch = angle_normalize_signed(xform.k.getP());

        if (pMainHud != NULL)
            pitch *= pMainHud->m_parent_hud_item->GetInertionFactor();

        // Отдаление\приближение
        origin.mad(xform.k, -pitch * inertion_data.m_pitch_offset_d);

        // Сдвиг в противоположную часть экрана
        origin.mad(xform.i, -pitch * inertion_data.m_pitch_offset_r);

        // Подьём\опускание
        clamp(pitch, inertion_data.m_pitch_low_limit, PI);
        origin.mad(xform.j, -pitch * inertion_data.m_pitch_offset_n);
    }
}

attachable_hud_item* player_hud::create_hud_item(const shared_str& sect)
{
    current_player_hud_sect = sect;
    auto& item = m_pool[sect];

    if (!item)
        item = xr_new<attachable_hud_item>(this, sect, m_model);

    return item;
}

bool player_hud::allow_activation(CHudItem* item) const
{
    if (m_attached_item)
        return m_attached_item->m_parent_hud_item->CheckCompatibility(item);
    else
        return true;
}

bool player_hud::CheckCompatibility(CHudItem* item)
{
    if (m_attached_item)
        return m_attached_item->m_parent_hud_item->CheckCompatibility(item);

    return true;
}
void player_hud::hot_reload_attached_weapon_hud(CHudItem* item)
{
    if (!item)
        return;

    attachable_hud_item* hi = m_attached_item;
    if (!hi || hi->m_parent_hud_item != item)
        return;

    const shared_str pool_key = hi->m_sect_name;
    item->on_b_hud_detach();
    m_pool.erase(pool_key);
    m_attached_item = nullptr;
    // Discard instances so attachment bones from an updated .ogf are not masked by the model pool base mesh.
    hi->destroy_render_models(true);
    xr_delete(hi);
    attach_item(item);
}

void player_hud::attach_item(CHudItem* item)
{
    GW_OVERLAP_HAZARD("player_hud::attach_item");
    attachable_hud_item* pi = create_hud_item(item->HudSection());
    const int item_idx = pi->m_attach_place_idx;

    if (m_attached_item != pi || pi->m_parent_hud_item != item)
    {
        if (m_attached_item)
            m_attached_item->m_parent_hud_item->on_b_hud_detach();

        m_attached_item = pi;

        pi->m_parent_hud_item = item;
        // Окно пинка выстрела предыдущего владельца элемента пула не должно доигрываться.
        pi->m_shot_aim_phase = 0.f;
        pi->m_shot_aim_motion_start = 0;
        // В конструкторе m_parent_hud_item ещё не задан и позы покоя не примируются; без этого
        // вызова после hot reload худа и до первого eShowing опорные модели стояли бы в bind-позе.
        pi->set_rest_poses();
        pi->reload_measures();
        pi->calc_addon_aim_offset();

        if (item_idx == 0 && g_player_hud[1]->m_attached_item)
            g_player_hud[1]->m_attached_item->m_parent_hud_item->CheckCompatibility(item);

        item->on_a_hud_attach();
    }
    pi->m_parent_hud_item = item;
}

void player_hud::detach_item_idx()
{
    GW_OVERLAP_HAZARD("player_hud::detach_item_idx");
    if (nullptr == attached_item())
        return;

    const u16 idx = m_attached_item->m_attach_place_idx;

    m_attached_item->m_parent_hud_item->on_b_hud_detach();
    m_attached_item->m_parent_hud_item = nullptr;
    m_attached_item = nullptr;

    after_detach_item_idx(idx);
}

void player_hud::after_detach_item_idx(CHudItem* item)
{
    if (!item->HudItemData())
        return;

    const u16 idx = item->HudItemData()->m_attach_place_idx;

    after_detach_item_idx(idx);
}
void player_hud::after_detach_item_idx(u16 idx)
{
    if (idx == 1 && g_player_hud[0]->attached_item())
    {
        if (!m_model)
            return;
        u16 part_idR = m_model->partitions().part_id("right_hand");
        u32 bc = m_model->LL_PartBlendsCount(part_idR);
        for (u32 bidx = 0; bidx < bc; ++bidx)
        {
            CBlend* BR = m_model->LL_PartBlend(part_idR, bidx);
            if (!BR)
                continue;

            MotionID M = BR->motionID;

            u16 pc = m_model->partitions().count();
            for (u16 pid = 0; pid < pc; ++pid)
            {
                if (pid != part_idR)
                {
                    CBlend* B = m_model->PlayCycle(pid, M, TRUE); // this can destroy BR calling UpdateTracks !
                    if (!B)
                        continue;
                    if (BR->blend_state() != CBlend::eFREE_SLOT)
                    {
                        u16 bop = B->bone_or_part;
                        *B = *BR;
                        B->bone_or_part = bop;
                    }
                }
            }
        }
    }
    else if (idx == 0 && g_player_hud[1]->attached_item())
    {
        OnMovementChanged(mcAnyMove);
    }
}

void player_hud::hide_detector()
{
    if (!m_attached_item)
        return;

    CCustomDetector* detector = smart_cast<CCustomDetector*>(m_attached_item->m_parent_hud_item);
    if (!detector)
        return;

    detector->HideDetector(CCustomDetector::EDetectorFastModes::eQuick);
}

void player_hud::detach_item(CHudItem* item)
{
    GW_OVERLAP_HAZARD("player_hud::detach_item");
    attachable_hud_item* itm = item->HudItemData();
    if (!itm)
        return;

    if (m_attached_item == itm)
        detach_item_idx();

    after_detach_item_idx(item);
}

void player_hud::apply_shot_aim_kick(attachable_hud_item& item)
{
    // Монолитные худы сюда не попадают (нет костей-якорей), см. player_hud::update.
    const float weight = item.shot_aim_kick_weight();
    if (weight <= EPS_L)
        return;

    if (item.m_attach_place_idx >= m_ancors.size())
        return;
    const u16 bone_id = m_ancors[item.m_attach_place_idx];
    if (bone_id == BI_NONE)
        return;

    // Якорь в текущей позе анимации и в статической позе прицеливания (первый кадр anm_idle_aim,
    // attachable_hud_item::set_idle_anm_for_second_model). Пространство модели рук одно и то же.
    const Fmatrix& anim_anchor = m_model->dcast_PKinematics()->LL_GetTransform(bone_id);
    const Fmatrix& rest_anchor = m_model_2->dcast_PKinematics()->LL_GetTransform(bone_id);

    // Целевой якорь: на пути rest -> anim остаётся доля 1 - weight. При weight -> 0 он совпадает
    // с анимацией, поэтому на конце окна пинка скачка нет.
    Fmatrix target_anchor;
    poses_interpolation(rest_anchor, anim_anchor).pose(target_anchor, 1.f - weight);

    // correction * anim_anchor = target_anchor. Сдвигаем всю модель рук: оружие висит на якоре
    // и уезжает вместе с ней жёстко, руки от оружия не отрываются.
    Fmatrix anim_inv;
    anim_inv.invert(anim_anchor);
    Fmatrix correction;
    correction.mul_43(target_anchor, anim_inv);
    m_transform.mulB_43(correction);
}

void player_hud::calc_transform(u16 attach_slot_idx, const Fmatrix& offset, Fmatrix& result, Fmatrix& result2, Fmatrix& result3) const
{
    const attachable_hud_item* item = m_attached_item;
    if (item && !item->m_monolithic)
    {
        u16 bone_id = m_ancors[attach_slot_idx];
        IKinematics* k = smart_cast<IKinematics*>(m_model);
        const Fmatrix ancor_m = k->LL_GetTransform(bone_id);
        result.mul(m_transform, ancor_m);
        result.mulB_43(offset);


        // Кость-якорь в статической позе прицеливания.
        Fmatrix bone_transform;
        bone_transform.set(m_model_2->dcast_PKinematics()->LL_GetTransform(bone_id));

        result2.mul(m_second_transform, bone_transform);
        result2.mulB_43(offset);

        // Поза покоя для ЛЦУ: якорь смешан между статическими позами от бедра и в прицеле
        // тем же фактором, которым интерполируется смещение худа при прицеливании.
        Fmatrix hip_bone_transform;
        hip_bone_transform.set(m_model_3->dcast_PKinematics()->LL_GetTransform(bone_id));

        float zoom_factor = 0.f;
        if (const CWeapon* wpn = smart_cast<const CWeapon*>(item->m_parent_hud_item))
            zoom_factor = clampr(wpn->GetZRotatingFactor(), 0.f, 1.f);

        Fmatrix rest_anchor_transform;
        blend_rest_pose(rest_anchor_transform, hip_bone_transform, bone_transform, zoom_factor);

        result3.mul(m_rest_transform, rest_anchor_transform);
        result3.mulB_43(offset);

        hud_aim_offset_update_interval += 1;

        if (!bone_transform.c.similar(tmp.c) || hud_aim_offset_update_interval == 10)
        {
            tmp = bone_transform;
            CWeapon* wpn = smart_cast<CWeapon*>(item->m_parent_hud_item);
            // for (const auto& [bone_name, bone_id] : *m_model_2->dcast_PKinematics()->LL_Bones())
            // {
            //     Fmatrix m_bone_local = m_model_2->dcast_PKinematics()->LL_GetTransform(bone_id);

            //     Fvector b_rot;
            //     m_bone_local.getHPB(b_rot.x, b_rot.y, b_rot.z);

            //     Msg("hand bones with wpn: %s bone %s: [%f,%f,%f | %f,%f,%f]", wpn != nullptr ? wpn->m_section_id.c_str() : "NULL", bone_name.c_str(), m_bone_local.c.x, m_bone_local.c.y, m_bone_local.c.z, b_rot.x, b_rot.y, b_rot.z);
            // }
            // for (const auto& [bone_name, bone_id] : *item->m_model_2->LL_Bones())
            // {
            //     Fmatrix m_bone_local = item->m_model_2->LL_GetTransform(bone_id);

            //     Fvector b_rot;
            //     m_bone_local.getHPB(b_rot.x, b_rot.y, b_rot.z);

            //     Msg("Weapon: %s bones, bone %s: [%f,%f,%f | %f,%f,%f]", wpn != nullptr ? wpn->m_section_id.c_str() : "NULL", bone_name.c_str(), m_bone_local.c.x, m_bone_local.c.y, m_bone_local.c.z, b_rot.x, b_rot.y, b_rot.z);
            // }
            if (wpn && wpn->bUseAttachmentSystem)
                wpn->calc_aim_addon_offset();
        }
    }
    else
    {
        result.mul(m_transform, offset);
        VERIFY(!fis_zero(DET(result)));

        // Монолитный худ: костей-якорей нет, поза покоя совпадает с текущей.
        result2.set(result);
        result3.set(result);
    }
}

bool player_hud::inertion_allowed() const
{
    if (const attachable_hud_item* hi = m_attached_item)
        return hi->m_parent_hud_item->HudInertionEnabled() && hi->m_parent_hud_item->HudInertionAllowed();

    return true;
}

void player_hud::OnMovementChanged(ACTOR_DEFS::EMoveCommand cmd) const
{
    CHudItem* hudItem0 = m_attached_item ? m_attached_item->m_parent_hud_item : nullptr;

    if (cmd == 0)
    {
        if (hudItem0 && hudItem0->GetState() == CHUDState::eIdle)
            hudItem0->PlayAnimIdle();
    }
    else if (hudItem0)
        hudItem0->OnMovementChanged(cmd);
}
