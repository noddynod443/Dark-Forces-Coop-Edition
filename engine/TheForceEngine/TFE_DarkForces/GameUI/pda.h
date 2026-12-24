#pragma once
//////////////////////////////////////////////////////////////////////
// Dark Forces
// Mission Briefing
//////////////////////////////////////////////////////////////////////

#include <TFE_System/types.h>

namespace TFE_DarkForces
{
	void pda_start(const char* levelName);
	void pda_cleanup();
	void pda_resetState();
	void pda_resetTab();
	void pda_openPlansProbe(const char* levelName);

	JBool pda_isOpen();
	void  pda_update();
}
