#pragma once
//////////////////////////////////////////////////////////////////////
// Dark Forces Player Collision
//////////////////////////////////////////////////////////////////////

#include <TFE_System/types.h>
#include <TFE_Jedi/Collision/collision.h>
#include "logic.h"
#include "playerLogic.h"

namespace TFE_DarkForces
{
	typedef JBool(*CollisionObjFunc)(RSector*);
	typedef JBool(*CollisionProxFunc)();

	void initPlayerCollision();

	JBool collision_handleCrushing(RSector* sector);
	JBool collision_checkPickups(RSector* sector);
	JBool handleCollisionFunc(RSector* sector);
	void playerHandleCollisionFunc(RSector* sector, CollisionObjFunc func, CollisionProxFunc proxFunc);

	struct CoopCollisionAttempt;
	JBool handlePlayerCollision(PlayerLogic* playerLogic, fixed16_16 yVel, CoopCollisionAttempt* trace = nullptr);
	JBool col_computeCollisionResponse(RSector* sector, fixed16_16 yVel, CoopCollisionAttempt* trace = nullptr);
	JBool playerMove(JBool alwaysMove);
	struct CoopPlayerCollision
	{
		bool hit = false;
		bool moved = false;
		vec2_fixed slide{};
		RWall* wall = nullptr;
		fixed16_16 floor = 0;
		fixed16_16 ceiling = 0;
		RSector* support = nullptr;
	};
	struct CoopCollisionAttempt
	{
		vec2_fixed displacement;
		vec2_fixed slide;
		const char* decision;
		const RWall* wall;
		const RSector* sector;
		s32 objectIndex;
		vec3_fixed objectPosition;
		u32 objectFlags;
		u32 objectId, objectTick;
	};
	struct CoopCollisionTrace
	{
		unsigned count;
		CoopCollisionAttempt attempts[4];
	};
	CoopPlayerCollision playerMoveCoopObject(SecObject* object, fixed16_16 dx, fixed16_16 dz,
		fixed16_16 verticalVelocity, fixed16_16 delta, bool authoritative, CoopCollisionTrace* trace = nullptr);
	void playerCollectCoopPickups(SecObject* object);
		
	extern fixed16_16 s_colWidth;
	extern fixed16_16 s_colDstPosX;
	extern fixed16_16 s_colDstPosY;
	extern fixed16_16 s_colDstPosZ;

	extern fixed16_16 s_colCurLowestFloor;
	extern fixed16_16 s_colCurHighestCeil;
	extern fixed16_16 s_colCurBot;
	extern fixed16_16 s_colExtCeilHeight;
	extern fixed16_16 s_colExtFloorHeight;

	extern RSector* s_colMinSector;
	extern RSector* s_colMaxSector;
	extern RWall* s_colWall0;
	extern vec2_fixed s_colResponseDir;
	extern JBool s_colResponseStep;
	extern JBool s_objCollisionEnabled;
}  // namespace TFE_DarkForces
