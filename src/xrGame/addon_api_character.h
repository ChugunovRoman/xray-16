#pragma once

// Plugin API, group "character" (addon_api_character.cpp): money, rank, reputation, name, community, goodwill and
// community relations, the characteristics of creatures; the engine side of the events npc_on_before_hit,
// monster_on_before_hit and relation_on_changed.
// Docs: wiki/doc/plugins/api/character.md

#include "xrAddonHost/include/gwp/gwp_api.h"

class CEntityAlive;
struct SHit;

namespace gw::addons::character
{
void FillEngineApi(GwpEngineApi& api);

// npc_on_before_hit / monster_on_before_hit: called by CAI_Stalker::Hit / CBaseMonster::Hit for a living victim,
// before the engine works on the hit. The subscribers may change hit.power; false = the hit is cancelled (the
// caller returns at once). Without subscribers: true and nothing else.
bool BeforeHit(CEntityAlive* victim, SHit& hit, bool monster);

// actor_on_before_hit_ex (plans/addon_api_ideas, group plugin, P22): called by CActor::Hit for a living actor (not
// in god mode) after the Lua callback _G.CActor__BeforeHitCallback (actor_on_before_hit) let the hit through and
// after the artefacts on the belt took their part. The same result as BeforeHit: a new power, false = cancelled.
bool ActorBeforeHit(CEntityAlive* actor, SHit& hit);

// npc_on_before_health_damage: after armor, outfit, immunity and bone multipliers, before queuing bullet/knife HP loss.
// available_health includes earlier queued damage. A finite number may only reduce the loss (0..damage); other results
// keep it. Only living, not already wounded stalkers; actors and monsters retain their normal condition processing.
float BeforeHealthDamage(CEntityAlive* victim, const SHit& hit, float available_health, float damage);

// relation_on_changed, from the setters of RELATION_REGISTRY (relation_registry.cpp). WantsRelationEvents tells the
// setter whether to read the old value at all (an emit without subscribers is skipped).
bool WantsRelationEvents();
void GoodwillChanged(u16 from, u16 to, int old_goodwill, int new_goodwill);
void CommunityGoodwillChanged(int community, u16 to, int old_goodwill, int new_goodwill);
void CommunityRelationChanged(int from, int to, int old_goodwill, int new_goodwill);
void RelationsReset();

// relation_on_before_action, from RELATION_REGISTRY::Action (relation_registry_actions.cpp) right before it changes
// the goodwill of the group of `to` toward `from`. action: "attack", "kill", "fight_help_human", "fight_help_monster".
// The subscribers may write another delta; false = no change of goodwill (the reputation and rank still change).
// Without subscribers: true and delta as it was.
bool BeforeRelationAction(pcstr action, u16 from, u16 to, int relation, int& delta, bool danger, int hit_type,
    float health_lost);
} // namespace gw::addons::character
