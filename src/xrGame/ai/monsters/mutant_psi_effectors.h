#pragma once

#include "ai/monsters/ai_monster_effector.h"
#include "MutantEvolution.h"

// The same stock effect types are used for physical hits in other monsters.
// Only the two psychic call sites use these wrappers, so ordinary hit feedback
// and environmental effects are untouched. They also stop when the player
// leaves a human host before an already-started effect's lifetime expires.
class CMonsterPsiPPEffector final : public CMonsterEffector
{
public:
    using CMonsterEffector::CMonsterEffector;
    bool Process(SPPInfo& pp) override
    {
        return !mutant_evolution::mutant_psi_view_immune() && CMonsterEffector::Process(pp);
    }
};

class CMonsterPsiCamEffector final : public CMonsterEffectorHit
{
public:
    using CMonsterEffectorHit::CMonsterEffectorHit;
    bool ProcessCam(SCamEffectorInfo& info) override
    {
        return !mutant_evolution::mutant_psi_view_immune() && CMonsterEffectorHit::ProcessCam(info);
    }
};
