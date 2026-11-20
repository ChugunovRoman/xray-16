#include "pch_script.h"

#include "Torch.h"
#include "PDA.h"
#include "SimpleDetector.h"
#include "EliteDetector.h"
#include "AdvancedDetector.h"
#include "Flashlight.h"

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
