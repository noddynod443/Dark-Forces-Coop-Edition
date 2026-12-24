#pragma once

#include <string>

namespace TFE_FrontEndUI
{
	enum class CoopMenuAction { None, Back, Launch };
	CoopMenuAction drawCoopMenu();
	void resetCoopMenu(const std::string& status = {});
	void toggleCoopGamePanel();
	bool coopGamePanelOpen();
	void drawCoopGamePanel();
}
