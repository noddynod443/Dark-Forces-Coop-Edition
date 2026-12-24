#pragma once
#include <string>
#include <vector>
#include <TFE_System/system.h>
#include <TFE_A11y/filePathList.h>
using std::string;

namespace TFE_A11Y {
	///////////////////////////////////////////
	// Enums/structs
	///////////////////////////////////////////
	enum A11yStatus
	{
		CC_NOT_LOADED, CC_LOADED, CC_ERROR
	};

	enum CaptionEnv 
	{
		CC_GAMEPLAY, CC_CUTSCENE
	};

	enum CaptionType
	{
		CC_VOICE, CC_EFFECT
	};

	struct Caption 
	{
		string text;
		s64 microsecondsRemaining;
		CaptionType type;
		CaptionEnv env;
	};

	///////////////////////////////////////////
	// Constants
	///////////////////////////////////////////
	const string FILE_NAME_START = "subtitles-";
	const string FILE_NAME_EXT = ".txt";
	const f32 DEFAULT_LINE_HEIGHT = 20;

	///////////////////////////////////////////
	// Functions
	///////////////////////////////////////////

	// Initialize the A11y system. 
	void init();

	// Refresh the list of caption and font files, and reload the current caption file
	// (if any is loaded).
	void refreshFiles();

	// Fonts
	FilePathList getFontFiles();
	FilePath getCurrentFontFile();
	void setPendingFont(const string path);
	bool hasPendingFont();
	void loadPendingFont();

	// Captions
	FilePathList getCaptionFiles();
	FilePath getCurrentCaptionFile();
	A11yStatus getCaptionSystemStatus();
	void loadCaptions(const string path);
	void clearActiveCaptions();
	bool drawRemasterMovieCaptions(const char* movie, u32 elapsed);
	Vec2f drawCaptions();
	Vec2f drawExampleCaptions();
	void focusCaptions();
	void enqueueCaption(Caption caption);
	bool onSoundPlay(const char* name, CaptionEnv env);

	enum class RemasterCaptionAvailability { Unavailable, Partial, Available };
	RemasterCaptionAvailability remasterCaptionAvailability(const string& source, s32 language);

	// True if captions or subtitles are enabled for cutscenes
	bool cutsceneCaptionsEnabled();
	// True if captions or subtitles are enabled for gameplay
	bool gameplayCaptionsEnabled();

	// Helpers for External Use - this really should be in a separate file
	string toUpper(string input);
	string toLower(string input);
}