#include <cstdarg>
#include <cstring>

#include <TFE_System/system.h>
#include <TFE_FileSystem/filestream.h>
#include <TFE_FileSystem/paths.h>
#include <TFE_FrontEndUI/frontEndUi.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctime>
#include <chrono>
#include <filesystem>
#include <mutex>

#ifdef _WIN32
	#include <Windows.h>
	#include <io.h>
#endif

namespace TFE_System
{
	static FileStream s_logFile;
	static bool s_dedicatedLog = false;
	static std::mutex s_logMutex;
	static std::string s_diagnosticBase;
	static size_t s_diagnosticBytes = 0;
	static bool s_diagnosticSecondSegment = false;
	constexpr size_t DiagnosticSegmentLimit = 16 * 1024 * 1024;
	static char s_workStr[32768];
	static char s_msgStr[32768];
	static const char* c_typeNames[]=
	{
		"",			//LOG_MSG = 0,
		"Warning",	//LOG_WARNING,
		"Error",	//LOG_ERROR,
		"Critical", //LOG_CRITICAL,
	};

	bool includeTime = true;
	int maxLogRotations = 3;

	void logTimeToggle()
	{
		includeTime = !includeTime;
	}

	bool logOpen(const char* filename, bool append)
	{
		char logPath[TFE_MAX_PATH];
		TFE_Paths::appendPath(PATH_USER_DOCUMENTS, filename, logPath);
		if (append)
		{
			return s_logFile.open(logPath, Stream::MODE_APPEND);
		}
		else
		{
			return s_logFile.open(logPath, Stream::MODE_WRITE);
		}
	}

	static bool openUniqueLog(const std::filesystem::path& directory, bool diagnostics)
	{
		std::error_code error;
		std::filesystem::create_directories(directory, error);
		if (error)
			return false;

		const auto utc = std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::system_clock::now().time_since_epoch()).count();
		std::string name = (diagnostics ? "coop-" : "dedicated-") + std::to_string(utc);
#ifdef _WIN32
		name += "-" + std::to_string(GetCurrentProcessId());
#endif
		const auto base = (directory / (name + ".log")).u8string();
		if (!s_logFile.open(base.c_str(), Stream::MODE_WRITE))
			return false;
		if (diagnostics)
			s_diagnosticBase = base;
		if (s_dedicatedLog)
			logWrite(LOG_MSG, "Dedicated", "Log file: %s", base.c_str());
		return true;
	}

	bool openMultiplayerDiagnosticLog()
	{
		return openUniqueLog(std::filesystem::u8path(TFE_Paths::getPath(PATH_USER_DOCUMENTS)) / "Diagnostics", true);
	}

#ifdef _WIN32
	bool openDedicatedLog(bool diagnostics)
	{
		s_dedicatedLog = true;
		if (diagnostics)
		{
			if (openMultiplayerDiagnosticLog())
				return true;
		}
		else
		{
			openRotatingLog("the_force_engine_log.txt");
			if (s_logFile.isOpen())
				return true;
		}

		const auto install = std::filesystem::u8path(TFE_Paths::getPath(PATH_PROGRAM));
		if (!install.empty() && openUniqueLog(diagnostics ? install / "Diagnostics" : install, diagnostics))
			return true;
		std::error_code error;
		const auto temp = std::filesystem::temp_directory_path(error);
		return !error && openUniqueLog(temp / "TheForceEngine" / "Dedicated", diagnostics);
	}
#endif

	bool multiplayerDiagnosticLogActive() { return !s_diagnosticBase.empty(); }

	void logClose()
	{
		s_logFile.close();
	}

	void debugWrite(const char* tag, const char* str, ...)
	{
		if (!tag || !str) { return; }
		const std::lock_guard<std::mutex> lock(s_logMutex);

		//Handle the variable input, "printf" style messages
		va_list arg;
		va_start(arg, str);
		vsprintf(s_msgStr, str, arg);
		va_end(arg);

		sprintf(s_workStr, "[%s] %s\r\n", tag, s_msgStr);

		//Write to the debugger or terminal output.
#ifdef _WIN32
		OutputDebugStringA(s_workStr);
#else
		fprintf(stderr, "%s", s_workStr);
#endif
	}

	void logWrite(LogWriteType type, const char* tag, const char* str, ...)
	{
		const std::lock_guard<std::mutex> lock(s_logMutex);
		const bool reportToStderr = s_dedicatedLog && type >= LOG_ERROR;
		if (type >= LOG_COUNT || (!s_logFile.isOpen() && !reportToStderr) || !tag || !str) { return; }

		auto now = std::chrono::system_clock::now();
		std::time_t now_c = std::chrono::system_clock::to_time_t(now);
		std::tm now_tm;

#ifdef _WIN32
		localtime_s(&now_tm, &now_c);  // For thread safety on Windows
#else
		localtime_r(&now_c, &now_tm);  // For thread safety on Linux
#endif

		auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
			now.time_since_epoch()) % 1000;

		char timeStr[40];
		if (includeTime)
		{
			strftime(timeStr, sizeof(timeStr) - 4, "%Y-%b-%d %H:%M:%S", &now_tm); // Leave space for milliseconds

			// Add milliseconds to the formatted time
			snprintf(timeStr + strlen(timeStr), 8, ".%03lld - ", milliseconds.count());
		}
		else
		{
			timeStr[0] = 0;
		}

		//Handle the variable input, "printf" style messages
		va_list arg;
		va_start(arg, str);
		vsprintf(s_msgStr, str, arg);
		va_end(arg);

		//Format the message		
		if (type != LOG_MSG)
		{
			sprintf(s_workStr, "%s[%s : %s] %s\r\n", timeStr, c_typeNames[type], tag, s_msgStr);
		}
		else
		{
			sprintf(s_workStr, "%s[%s] %s\r\n", timeStr, tag, s_msgStr);
		}

		if (reportToStderr)
		{
			fputs(s_workStr, stderr);
			fflush(stderr);
		}
		if (!s_logFile.isOpen())
			return;

		//Write to disk
		const size_t lineBytes = strlen(s_workStr);
		if (!s_diagnosticBase.empty() && s_diagnosticBytes + lineBytes > DiagnosticSegmentLimit)
		{
			s_logFile.close();
			s_diagnosticSecondSegment = !s_diagnosticSecondSegment;
			const std::string path = s_diagnosticBase + (s_diagnosticSecondSegment ? ".1" : "");
			if (!s_logFile.open(path.c_str(), Stream::MODE_WRITE))
				return;
			s_diagnosticBytes = 0;
		}
		s_logFile.writeBuffer(s_workStr, u32(lineBytes));
		if (!s_diagnosticBase.empty())
			s_diagnosticBytes += lineBytes;
		//Make sure to flush the file to disk if a crash is likely.
		//if (type == LOG_ERROR || type == LOG_CRITICAL)
		{
			s_logFile.flush();
		}
		//Write to the debugger or terminal output.
#ifdef _WIN32
		OutputDebugStringA(s_workStr);
#else
		fprintf(stderr, "%s", s_workStr);
#endif
		//Critical log messages also act as asserts in the debugger.
		if (type == LOG_CRITICAL)
		{
			assert(0);
		}

		sprintf(s_workStr, "%s - [%s] %s", timeStr, tag, s_msgStr);
		size_t len = strlen(s_msgStr);
		char* msg = s_msgStr;
		char* msgStart = msg;
		for (size_t i = 0; i < len; i++)
		{
			if (msg[i] == '\n')
			{
				msg[i] = 0;
				TFE_FrontEndUI::logToConsole(msgStart);

				msgStart = msg + i + 1;
			}
		}
		if (msgStart < s_msgStr + len)
		{
			TFE_FrontEndUI::logToConsole(msgStart);
		}
	}

	void openRotatingLog(const char* fileName, bool append)
	{
		if (!fileName) { return; }

		char logPath[TFE_MAX_PATH];
		TFE_Paths::appendPath(PATH_USER_DOCUMENTS, fileName, logPath);

		// Handle rotations
		for (int i = maxLogRotations; i > 0; i--)
		{
			char oldLogPath[TFE_MAX_PATH];
			char newLogPath[TFE_MAX_PATH];
			if (i == 1)
			{
				sprintf(oldLogPath, "%s", logPath);
			}
			else
			{
				sprintf(oldLogPath, "%s.%d", logPath, i - 1);
			}

			if (FileUtil::exists(oldLogPath))
			{
				sprintf(newLogPath, "%s.%d", logPath, i);
				FileUtil::copyFile(oldLogPath, newLogPath);
			}
		}

		// Open file as normal
		logOpen(fileName, append);
	}
}
	