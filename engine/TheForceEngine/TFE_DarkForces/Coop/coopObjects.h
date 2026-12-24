#pragma once

#include <TFE_System/types.h>
#include <TFE_Jedi/Math/core_math.h>
#include <vector>

struct SecObject;
struct WaxFrame;
namespace TFE_Jedi { struct vec3_fixed; }

namespace TFE_Coop
{
	class Session;
	struct ObjectState;
}

namespace TFE_DarkForces
{
	enum class CoopActorProbe { None, Mouse, Direction, Special, Avatar, EnhancedDirection };

	void coopObjectsBegin(bool host);
	void coopObjectsEnd();
	void coopQueueObject(const TFE_Coop::ObjectState& state);
	void coopApplyObjects(u8 localSlot, bool probe);
	void coopObserveObjectsDrawn(bool probe);
	void coopPublishObjects(TFE_Coop::Session& session, bool probe, bool worldUpdate);
	void coopTrackCombatVisual(const SecObject* object);
#ifdef _WIN32
	std::vector<TFE_Coop::ObjectState> coopObjectsRestoreSnapshot();
#endif
	struct CoopActorCollider
	{
		TFE_Jedi::vec3_fixed position;
		s32 width, height;
		u32 id, tick;
	};
	const CoopActorCollider* coopActorCollider(const SecObject* body);
	const SecObject* coopReplicaForId(u32 id);
	bool coopReplicaIsDirectionalActor(const SecObject* object);
	const SecObject* coopProbeNearestReplicaActor(const SecObject* viewer);
	bool coopPlaceActorProbe(SecObject* host, SecObject* joiner, s32 mission);
	bool coopPlaceEnhancedDirectionProbe(SecObject* front, SecObject* side, SecObject* rear, s32 mission);
	void coopConfigureActorProbe(CoopActorProbe probe, s32 mission = 1, const char* target = nullptr, bool diagonal = false);
	void coopObserveWaxView(const SecObject* object, s32 index, const WaxFrame* frame, const void* frameBase = nullptr, bool gpu = false, bool avatarPose = false);
	void coopObserveAttackFacing(const SecObject* actor, const SecObject* player);
	void coopObserveActorProjectile(const SecObject* actor, const SecObject* target, const TFE_Jedi::vec3_fixed& velocity);
	void coopObserveMouseWake(const SecObject* mouse, const SecObject* player);

	u32 coopNativeObjectId(const SecObject* object);
	void coopNativeObjectRemoved(const SecObject* object);
}
