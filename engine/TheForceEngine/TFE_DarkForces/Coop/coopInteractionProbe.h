#pragma once

#include <TFE_System/types.h>

struct SecObject;
namespace TFE_Coop { struct PlayerInput; }

namespace TFE_DarkForces
{
	enum class CoopInteractionKind { None, SlidingDoor, OccupiedLift, TalayPowerHost, TalayPowerJoin, ResearchRotateHost, ResearchRotateJoin, ShuttleMoveHost, ShuttleMoveJoin };

	inline bool coopIsTalayProbe(CoopInteractionKind kind)
	{
		return kind == CoopInteractionKind::TalayPowerHost || kind == CoopInteractionKind::TalayPowerJoin;
	}

	inline bool coopIsResearchProbe(CoopInteractionKind kind)
	{
		return kind == CoopInteractionKind::ResearchRotateHost || kind == CoopInteractionKind::ResearchRotateJoin;
	}

	inline bool coopIsPlatformProbe(CoopInteractionKind kind)
	{
		return coopIsResearchProbe(kind) || kind == CoopInteractionKind::ShuttleMoveHost || kind == CoopInteractionKind::ShuttleMoveJoin;
	}

	bool coopInteractionProbeBegin(CoopInteractionKind kind, bool host);
	void coopInteractionProbeHostFrame(SecObject* hostBody, SecObject* joinBody, s64 elapsedMs, u32 publishTick);
	void coopInteractionProbeClientInput(TFE_Coop::PlayerInput& input, const SecObject* localBody, s64 elapsedMs);
	void coopInteractionProbeClientFrame(const SecObject* localBody, const SecObject* hostReplica, u32 authorityTick);
	void coopReportTalayInitialLight(const char* role, const SecObject* body);
	void coopInteractionProbeEnd();
}
