#pragma once
#include "../item.h"

struct SecObject;
namespace TFE_Coop { struct PlayerInput; }

namespace TFE_DarkForces
{
	bool coopPickupProbeBegin(ItemId item = ITEM_PLANS, s32 objective = 0, u32 skip = 0);
	bool coopPickupProbePlace(SecObject* body);
	void coopPickupProbeInput(TFE_Coop::PlayerInput& input, const SecObject* viewer);
	void coopPickupProbeOpenPda();
	void coopPickupProbeEnd();
	bool coopProbeClearOfWalls(const RSector& sector, const vec3_fixed& spot, fixed16_16 radius);
	bool coopCampaignProbeStageExit(SecObject* body, const char* extractionSector = "marr");
	void coopCampaignProbeInput(TFE_Coop::PlayerInput& input, const SecObject* viewer, const char* extractionSector = "marr");
}
