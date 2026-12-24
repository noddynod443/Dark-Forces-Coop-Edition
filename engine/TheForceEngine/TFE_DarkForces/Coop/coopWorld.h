#pragma once

#include <TFE_System/types.h>
#include <vector>

namespace TFE_Coop
{
	class Session;
	struct WorldState;
}

struct RWall;
struct RSector;
struct SecObject;
namespace TFE_Jedi { struct vec3_fixed; }

namespace TFE_DarkForces
{
	void coopWorldLoad(bool host, bool trace = false, bool metrics = false);
	void coopWorldClear();
	void coopWorldPublish(TFE_Coop::Session& session, u32 tick, u32 simulationTime, const u16* occupied, size_t occupiedCount);
	void coopWorldReceive(const TFE_Coop::WorldState& update);
	void coopWorldApply(s32 delta, u32 authorityTick, SecObject* rider, bool motionTrace);
	u32 coopWorldVertexSampleTick(const RWall& wall, bool second);
	void coopWorldProjectRider(const RSector* sector, u32 tick, TFE_Jedi::vec3_fixed& position, s32& yaw);
#ifdef _WIN32
	std::vector<TFE_Coop::WorldState> coopWorldSnapshot();
	bool coopWorldRestoreDelta(const std::vector<TFE_Coop::WorldState>& baseline, std::vector<TFE_Coop::WorldState>& delta);
	void coopWorldTrackFloorAnchors(const RWall& wall, s32 mid, s32 bottom, s32 sign);
#endif
}
