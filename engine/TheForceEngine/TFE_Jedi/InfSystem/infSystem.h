#pragma once
#include <array>
//////////////////////////////////////////////////////////////////////
// INF System
// Classic Dark Forces (DOS) Jedi derived INF system. The INF System
// is a "script-like" system that controls level interactivity,
// level animation, and tracks completion.
//
// Copyright note:
// While the project as a whole is licensed under GPL-2.0, some of the
// code under TFE_Jedi/InfSystem/ was derived from reverse-engineered
// code from "Dark Forces" (DOS) which is copyrighted by LucasArts.
//
// I consider the reverse-engineering to be "Fair Use" - a means of 
// supporting the games on other platforms and to improve support on
// existing platforms without claiming ownership of the games
// themselves or their IPs.
//
// That said using this code in a commercial project is risky without
// permission of the original copyright holders (LucasArts).
//////////////////////////////////////////////////////////////////////
#include "infPublicTypes.h"
#include <TFE_System/types.h>
#include <TFE_Jedi/Math/fixedPoint.h>

struct RWall;
struct RSector;
struct SecObject;

namespace TFE_Jedi
{
	void infResearchProbeCommand(const char* action, SecObject* actor);
	void infShowRequiredKey(s32 message);
	// Reserved IDs carried by the existing per-player pickup notice.
	enum InfKeyUseNotice : s32
	{
		INF_KEY_USED_RED = 0xfff0,
		INF_KEY_USED_YELLOW,
		INF_KEY_USED_BLUE,
	};
	void infShowUsedKey(InfKeyUseNotice notice);
	// Setup
	void inf_createElevatorTask();
	void inf_holdCompetitiveKeyDoorsOpen();
	bool inf_competitiveDoorHeldOpen(RSector* sector);
	void inf_createTeleportTask();
	void inf_createTriggerTask();

	// Serialization & State
	void inf_clearState();
    void inf_serialize(Stream* stream);
    bool inf_prepareSecurityCodes(s32 mission, bool restoring, std::array<u16, 7>& codes, bool activate = true);
    void inf_updateSecurityCodes();
    void inf_clearSecurityCodes();
	bool inf_serializeCheckpointResearch(Stream* stream, bool writing, bool researchMission);
	
	// ** Runtime API **
	// Messages are the way entities and the player interact with the INF system during gameplay.

	// Send a message to a specific wall or line, such as when "nudging" a switch or crossing a line.
	// wall:    message target.
	// entity:  entity involved (such as the player) or nullptr.
	// evt:     event(s) (see InfEventMask  in "infPublicTypes.h" such as INF_EVENT_CROSS_LINE_FRONT).
	// msgType: message type (such as IMSG_TRIGGER).
	void inf_wallSendMessage(RWall* wall, SecObject* entity, u32 evt, MessageType msgType);

	// Send a message to a specific wall or line at a specific location on the wall. This is used for projectiles hitting switches.
	// This always sends the "IMSG_TRIGGER" message.
	// wall:     message target.
	// entity:   entity involved (such as the player) or nullptr.
	// evt:      event(s) (see InfEventMask  in "infPublicTypes.h" such as INF_EVENT_CROSS_LINE_FRONT).
	// paramPos: the parametric horizontal position on the line from [0, length].
	// yPos:     the y position.
	// The exact native horizontal and vertical region of a textured Use switch.
	struct InfUseBounds
	{
		fixed16_16 left, right, top, bottom;
	};
	bool inf_wallUseBounds(const RWall* wall, InfUseBounds& bounds);
	void inf_wallSendMessageAtPos(RWall* wall, SecObject* entity, u32 evt, TFE_Jedi::fixed16_16 paramPos, TFE_Jedi::fixed16_16 yPos);
	void inf_wallAndMirrorSendMessageAtPos(RWall* wall, SecObject* entity, u32 evt, TFE_Jedi::fixed16_16 paramPos, TFE_Jedi::fixed16_16 yPos);
	void inf_triggerWallEvent(RWall* wall, SecObject* obj, u32 event);

	// Returns JTRUE if the object is sitting on a moving floor or second height.
	JBool inf_isOnMovingFloor(SecObject* obj, InfElevator* elev, RSector* sector);

	// Get the moving elevator velocity.
	void inf_getMovingElevatorVelocity(InfElevator* elev, vec3_fixed* vel, fixed16_16* speed);
	
	// ** Loadtime API **
	// These functions are used at load-time to setup special elevators based on sector flags or load
	// the level INF.

	// Used when loading levels.
	struct InfElevator;

	// For now load the INF data directly.
	// Move back to the asset system later.
	JBool inf_load(const char* levelName);

	// Sounds
	void inf_loadSounds();

	// TFE: Load Scripts
	void inf_loadScripts();

	InfElevator* inf_allocateSpecialElevator(RSector* sector, InfSpecialElevator type);
	InfElevator* inf_allocateElevItem(RSector* sector, InfElevatorType type);
	void inf_sendSectorMessage(RSector* sector, MessageType msgType);
	void inf_sendLinkMessages(Allocator* infLink, SecObject* entity, u32 evt, MessageType msgType);

	JBool sector_isDoor(RSector* sector);
	u8 sector_getKey(RSector* sector);
}
