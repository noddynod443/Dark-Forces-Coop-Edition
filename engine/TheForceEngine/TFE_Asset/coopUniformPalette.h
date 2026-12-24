#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace TFE_Sprite_Jedi
{
	inline constexpr unsigned CoopUniformColorCount = 7;
	inline constexpr unsigned UniformGreenFirst = 112;
	inline constexpr unsigned UniformGreenEnd = 128;
	inline constexpr unsigned UniformShadeCount = UniformGreenEnd - UniformGreenFirst;
	using UniformRgb = std::array<int, 3>;
	using UniformPalette = std::array<UniformRgb, 256>;
	using UniformRamp = std::array<std::uint8_t, UniformShadeCount>;
	using UniformShades = std::array<UniformRgb, UniformShadeCount>;

	inline constexpr UniformShades janUniformShades()
	{
		UniformShades shades{};
		for (unsigned index = 0; index < shades.size(); ++index)
		{
			const int light = 177 - int(index) * 8;
			shades[index] = {light, light, light};
		}
		return shades;
	}

	inline UniformRgb uniformColorTarget(const UniformRgb& source, std::uint8_t color)
	{
		constexpr UniformRgb tones[] = {
			{0, 0, 0}, {255, 110, 0}, {255, 20, 36}, {12, 82, 255}, {255, 230, 65}, {211, 64, 240}, {224, 228, 244}
		};
		// Boost the dark source ramp enough to preserve separation after native
		// color quantization. Silver replaces cyan in restricted palettes.
		constexpr double contrast[] = { 1.0, 1.7, 1.0, 1.2, 1.5, 1.4, 1.9 };
		if (!color || color >= CoopUniformColorCount)
			return source;
		const double shade = std::pow(source[1] / 252.0, 0.8) * contrast[color];
		UniformRgb result{};
		for (unsigned channel = 0; channel < result.size(); ++channel)
			result[channel] = std::min(255, int(tones[color][channel] * shade));
		return result;
	}

	inline const std::array<UniformRgb, 256>& hdUniformRamp(std::uint8_t color)
	{
		using Ramp = std::array<UniformRgb, 256>;
		static const auto ramps = []
		{
			std::array<Ramp, CoopUniformColorCount> result{};
			for (unsigned id = 0; id < result.size(); ++id)
				for (int light = 0; light < 256; ++light)
					result[id][light] = uniformColorTarget({light, light, light}, std::uint8_t(id));
			return result;
		}();
		return ramps[color];
	}

	inline UniformRamp uniformPaletteRamp(const UniformPalette& palette, const UniformShades& sourceShades,
		std::uint8_t color, unsigned reservedStart, unsigned reservedCount, const std::uint8_t* colormap = nullptr)
	{
		// An indexed garment must go through the native light table. Look at the
		// mapped colors rather than hard-coding the fullbright indices of one level.
		const auto receivesLight = [&](unsigned index)
		{
			if (!colormap)
				return index >= reservedStart + reservedCount;
			return palette[colormap[index]] != palette[colormap[31 * 256 + index]];
		};
		const auto luma = [](const UniformRgb& rgb) { return (54 * rgb[0] + 183 * rgb[1] + 19 * rgb[2]) >> 8; };
		int maximumLight = 255;
		UniformRamp ramp{};
		for (unsigned shade = 0; shade < ramp.size(); ++shade)
		{
			const auto target = uniformColorTarget(sourceShades[shade], color);
			int bestDistance = 1000000;
			unsigned best = 0;
			for (unsigned index = 1; index < palette.size(); ++index)
			{
				if ((index >= reservedStart && index < reservedStart + reservedCount) || !receivesLight(index) ||
					luma(palette[index]) > maximumLight)
					continue;
				int distance = 0;
				for (unsigned channel = 0; channel < target.size(); ++channel)
				{
					const auto difference = target[channel] - palette[index][channel];
					distance += difference * difference;
				}
				if (color == 5)
				{
					// Favor available violet shades over neutral grays at similar lightness.
					const auto& rgb = palette[index];
					const int desired = std::min(30, std::min(target[0], target[2]) - target[1]);
					const int chroma = std::min(rgb[0], rgb[2]) - rgb[1];
					const int deficit = std::max(0, desired - chroma);
					const int coolDeficit = std::max(0, desired - (rgb[2] - rgb[1]));
					distance += 3 * deficit * deficit + 5 * coolDeficit * coolDeficit;
				}
				else if (color == 6)
				{
					const auto& rgb = palette[index];
					const int chroma = *std::max_element(rgb.begin(), rgb.end()) - *std::min_element(rgb.begin(), rgb.end());
					distance += 3 * chroma * chroma;
				}
				if (distance < bestDistance)
				{
					bestDistance = distance;
					best = index;
				}
			}
			ramp[shade] = std::uint8_t(best);
			if (best)
				maximumLight = luma(palette[best]);
		}
		return ramp;
	}
}

