#pragma once

#include <cstdint>
#include <istream>
#include <string>
#include <utility>
#include <vector>

namespace TFE_A11Y
{
	struct RemasterSubtitle
	{
		std::string text;
		std::int64_t durationMs = 0;
		std::int64_t startMs = 0;
	};

	inline std::vector<RemasterSubtitle> readRemasterSubtitles(std::istream& input, std::size_t cueCount)
	{
		std::string line;
		const auto readLine = [&]() {
			if (!std::getline(input, line))
				return false;
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			return true;
		};
		const auto readTime = [](const std::string& window, std::size_t start) -> std::int64_t {
			if (window[start + 2] != ':' || window[start + 5] != ':' || window[start + 8] != ',')
				return -1;
			std::int64_t parts[4]{};
			const std::size_t offsets[] = {0, 3, 6, 9};
			for (std::size_t field = 0; field < 4; ++field)
			{
				const auto digits = field == 3 ? 3 : 2;
				for (int i = 0; i < digits; ++i)
				{
					const char digit = window[start + offsets[field] + i];
					if (digit < '0' || digit > '9')
						return -1;
					parts[field] = 10 * parts[field] + digit - '0';
				}
			}
			if (parts[1] >= 60 || parts[2] >= 60)
				return -1;
			return ((parts[0] * 60 + parts[1]) * 60 + parts[2]) * 1000 + parts[3];
		};

		std::vector<RemasterSubtitle> subtitles;
		std::int64_t previousStart = -1;
		while (readLine())
		{
			if (subtitles.empty() && line.compare(0, 3, "\xef\xbb\xbf") == 0)
				line.erase(0, 3);
			if (line.empty())
				continue;
			if (subtitles.size() >= cueCount || line != std::to_string(subtitles.size() + 1) ||
				!readLine() || line.size() != 29 || line.compare(12, 5, " --> ") != 0)
				return {};
			const auto start = readTime(line, 0);
			const auto end = readTime(line, 17);
			if (start < 0 || start < previousStart || end <= start || end - start > 60000)
				return {};
			previousStart = start;
			RemasterSubtitle cue;
			cue.durationMs = end - start;
			cue.startMs = start;
			while (readLine() && !line.empty())
			{
				if (!cue.text.empty())
					cue.text += '\n';
				cue.text += line;
			}
			if (cue.text.empty() || cue.text.size() > 4096 || cue.text.find('\0') != std::string::npos)
				return {};
			subtitles.push_back(std::move(cue));
		}
		return subtitles.size() == cueCount ? std::move(subtitles) : std::vector<RemasterSubtitle>{};
	}
}
