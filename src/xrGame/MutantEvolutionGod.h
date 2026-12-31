#pragma once

class CEntity;

namespace mutant_evolution
{
// Actual single-player g_god flag, scoped to the current Evolution session.
bool god_mode();
bool god_target(const CEntity* target);
}
