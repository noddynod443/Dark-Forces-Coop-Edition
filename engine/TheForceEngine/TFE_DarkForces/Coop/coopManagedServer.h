#pragma once

#ifdef _WIN32
#include "coopDedicated.h"
#include <TFE_System/types.h>

namespace TFE_DarkForces
{
	struct ManagedDedicatedStatus
	{
		TFE_Coop::Endpoint endpoint;
		std::string name, error;
		TFE_Coop::GameMode mode = TFE_Coop::GameMode::Campaign;
		TFE_Coop::SessionStatus state = TFE_Coop::SessionStatus::Stopped;
		int mission = 0, humans = 0, bots = 0, freeSlots = 0, averagePing = -1;
		bool running = false, ready = false;
	};

	enum class ManagedDedicatedStart { Unrequested, Started, Failed };
	ManagedDedicatedStart configureManagedDedicated(int argc, char* argv[], std::string& error);
	void publishManagedDedicatedStatus(const TFE_Coop::Session* session, const std::string& error = {});
	bool launchManagedDedicated(const CoopDedicatedSettings& settings, std::string& error);
	std::vector<u16> managedDedicatedPorts();
	ManagedDedicatedStatus managedDedicatedStatus(u16 port);
	bool sendManagedDedicatedCommand(u16 port, const std::string& command, std::string& error);
}
#endif
