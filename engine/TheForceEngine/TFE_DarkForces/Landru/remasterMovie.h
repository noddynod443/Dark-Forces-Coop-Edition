#pragma once

#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>
#include "TheoraPlay/theoraplay.h"
#include "lmusic.h"
#include <cstring>
#include <TFE_A11y/accessibility.h>
#include <TFE_Input/input.h>
#include <TFE_RenderBackend/renderBackend.h>
#include <TFE_RenderBackend/textureGpu.h>
#include <TFE_Ui/ui.h>

namespace TFE_DarkForces
{
	namespace
	{
		struct RemasterPlayback
		{
			THEORAPLAY_Decoder* decoder = nullptr;
			const THEORAPLAY_VideoFrame* nextFrame = nullptr;
			TextureGpu* texture = nullptr;
			SDL_AudioDeviceID device = 0;
			const char* name = nullptr;
			std::vector<u8> rgba;
			u32 opened = 0;
			u32 started = 0;
			u32 frameDuration = 0;
			u32 lastFrameTime = 0;
			u32 frames = 0;
			u32 droppedFrames = 0;
			u32 queuedFrames = 0;
			f32 peak = 0;
			bool captionVisible = false;
			bool opening = false;
			bool openingCueAttempted = false;
		};
		RemasterPlayback s_remasterMovie;
		constexpr u32 MovieSampleRate = 48000;
		constexpr u32 MovieAudioFrameBytes = sizeof(f32) * 2;

		bool startRemasterMovie(const char* name, const std::string& path)
		{
			auto* decoder = THEORAPLAY_startDecodeFile(path.c_str(), 8, THEORAPLAY_VIDFMT_IYUV, nullptr, 1);
			if (!decoder)
				return false;

			auto& movie = s_remasterMovie;
			movie.decoder = decoder;
			movie.name = name;
			movie.opening = std::strcmp(name, "logo") == 0;
			movie.opened = SDL_GetTicks();
			if (SDL_WasInit(SDL_INIT_AUDIO))
			{
				SDL_AudioSpec desired{};
				desired.freq = MovieSampleRate;
				desired.format = AUDIO_F32SYS;
				desired.channels = 2;
				desired.samples = 1024;
				movie.device = SDL_OpenAudioDevice(nullptr, 0, &desired, nullptr, 0);
			}
			TFE_System::logWrite(LOG_MSG, "Remaster movie", "Started %s audio=%s",
				name, movie.device ? SDL_GetCurrentAudioDriver() : "unavailable");
			return true;
		}

		u32 movieQueuedBytes()
		{
			return s_remasterMovie.device ? SDL_GetQueuedAudioSize(s_remasterMovie.device) : 0;
		}

		void stopRemasterMovie()
		{
			auto& movie = s_remasterMovie;
			if (!movie.decoder)
				return;

			TFE_System::logWrite(LOG_MSG, "Remaster movie",
				"Stopped %s frames=%u dropped=%u last_ms=%u audio_consumed=%u peak=%.5f",
				movie.name, movie.frames, movie.droppedFrames, movie.lastFrameTime,
				movie.queuedFrames - std::min(movie.queuedFrames, movieQueuedBytes() / MovieAudioFrameBytes), movie.peak);
			if (movie.openingCueAttempted)
			{
				lmusic_stop();
				lmusic_reset();
			}
			if (movie.device)
				SDL_CloseAudioDevice(movie.device);
			if (movie.nextFrame)
				THEORAPLAY_freeVideo(movie.nextFrame);
			THEORAPLAY_stopDecode(movie.decoder);
			delete movie.texture;
			movie = {};
		}

		bool submitMovieFrame(const THEORAPLAY_VideoFrame& frame)
		{
			auto& movie = s_remasterMovie;
			if (!frame.width || !frame.height || frame.width > 4096 || frame.height > 4096)
				return false;
			if (!movie.texture)
			{
				movie.texture = TFE_RenderBackend::createTexture(frame.width, frame.height, TexFormat::TEX_RGBA8);
				movie.rgba.resize(size_t(frame.width) * frame.height * 4);
			}
			if (!movie.texture || movie.texture->getWidth() != frame.width || movie.texture->getHeight() != frame.height)
				return false;

			// The decoder returns planar YUV. SDL uses CPU SIMD conversion where available,
			// and the original SDTV colour matrix keeps the installed artwork's colours.
			const auto previous = SDL_GetYUVConversionMode();
			SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_BT601);
			const int converted = SDL_ConvertPixels(int(frame.width), int(frame.height), SDL_PIXELFORMAT_IYUV,
				frame.pixels, int(frame.width), SDL_PIXELFORMAT_RGBA32, movie.rgba.data(), int(frame.width * 4));
			SDL_SetYUVConversionMode(previous);
			if (converted != 0 || !movie.texture->update(movie.rgba.data(), movie.rgba.size()))
				return false;
			if (!movie.frames)
				TFE_System::logWrite(LOG_MSG, "Remaster movie", "Decoded video %ux%u fps=%.3f", frame.width, frame.height, frame.fps);
			++movie.frames;
			movie.lastFrameTime = frame.playms;
			movie.frameDuration = frame.fps > 0 ? u32(1000.0 / frame.fps) : 33;
			return true;
		}

		void drawRemasterMovie(u32 elapsed)
		{
			if (!TFE_Ui::isGuiFrameActive())
				return;
			const auto* viewport = ImGui::GetMainViewport();
			auto* draw = ImGui::GetBackgroundDrawList();
			const auto& origin = viewport->Pos;
			const auto& size = viewport->Size;
			draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32_BLACK);
			if (auto* image = s_remasterMovie.texture)
			{
				const float scale = std::min(size.x / image->getWidth(), size.y / image->getHeight());
				const auto width = image->getWidth() * scale;
				const auto height = image->getHeight() * scale;
				const ImVec2 p(origin.x + (size.x - width) * 0.5f, origin.y + (size.y - height) * 0.5f);
				draw->AddImage(TFE_RenderBackend::getGpuPtr(image), p, ImVec2(p.x + width, p.y + height));
				const bool showingCaption = TFE_A11Y::drawRemasterMovieCaptions(s_remasterMovie.name, elapsed);
				if (showingCaption && !s_remasterMovie.captionVisible)
					TFE_System::logWrite(LOG_MSG, "Remaster movie", "Timed Remaster caption movie=%s position_ms=%u",
						s_remasterMovie.name, elapsed);
				s_remasterMovie.captionVisible = showingCaption;
			}
		}

		enum class RemasterProgress { Running, Finished, Failed };
		RemasterProgress updateRemasterMovie(bool allowInput)
		{
			if (allowInput && (TFE_Input::keyPressed(KEY_ESCAPE) || TFE_Input::keyPressed(KEY_SPACE) ||
				(TFE_Input::keyPressed(KEY_RETURN) && !TFE_Input::keyDown(KEY_LALT) && !TFE_Input::keyDown(KEY_RALT))))
				return RemasterProgress::Finished;
			auto& movie = s_remasterMovie;
			const u32 now = SDL_GetTicks();
			if (!movie.nextFrame)
				movie.nextFrame = THEORAPLAY_getVideo(movie.decoder);
			if (!movie.started && movie.nextFrame)
				movie.started = now;
			const u32 elapsed = movie.started ? now - movie.started : 0;
			const THEORAPLAY_VideoFrame* due = nullptr;
			while (movie.nextFrame && movie.nextFrame->playms <= elapsed)
			{
				if (due)
				{
					THEORAPLAY_freeVideo(due);
					++movie.droppedFrames;
				}
				due = movie.nextFrame;
				movie.nextFrame = THEORAPLAY_getVideo(movie.decoder);
			}
			// The installed opening movie has effects in its OGV and a separate
			// native score. Start CUTMUSE's title cue at the first title frame.
			constexpr u32 OpeningTitleTimeMs = 14799;
			if (movie.opening && movie.frames && !movie.openingCueAttempted && elapsed >= OpeningTitleTimeMs)
			{
				movie.openingCueAttempted = true;
				if (TFE_Settings::getSoundSettings()->cutsceneMusicVolume > 0.0f &&
					!lmusic_startAtCue(1, 2))
					return RemasterProgress::Failed;
			}
			const bool firstVideoFrame = due && !movie.frames;
			if (due)
			{
				const bool uploaded = submitMovieFrame(*due);
				THEORAPLAY_freeVideo(due);
				if (!uploaded)
					return RemasterProgress::Failed;
			}
			// Bound the queued PCM and consume the decoder's audio stream even when muted.
			while (movieQueuedBytes() < MovieSampleRate * MovieAudioFrameBytes / 8)
			{
				const auto* packet = THEORAPLAY_getAudio(movie.decoder);
				if (!packet)
					break;
				const bool valid = packet->freq == MovieSampleRate && packet->channels == 2;
				if (valid && movie.device)
				{
					const auto* sound = TFE_Settings::getSoundSettings();
					// The opening uses a separate score. Other OGVs retain their combined gain.
					const float gain = sound->masterVolume * (movie.opening ? sound->cutsceneSoundFxVolume :
						std::min(sound->cutsceneSoundFxVolume, sound->cutsceneMusicVolume));
					const u32 samples = packet->frames * packet->channels;
					for (u32 i = 0; i < samples; ++i)
					{
						packet->samples[i] *= gain;
						movie.peak = std::max(movie.peak, std::abs(packet->samples[i]));
					}
					if (SDL_QueueAudio(movie.device, packet->samples, packet->frames * MovieAudioFrameBytes) == 0)
						movie.queuedFrames += packet->frames;
				}
				THEORAPLAY_freeAudio(packet);
				if (!valid)
					return RemasterProgress::Failed;
			}
			if (firstVideoFrame && movie.device)
				SDL_PauseAudioDevice(movie.device, 0);
			if (THEORAPLAY_decodingError(movie.decoder) || (!movie.frames && now - movie.opened > 5000))
				return RemasterProgress::Failed;
			if (!movie.nextFrame && elapsed >= movie.lastFrameTime + movie.frameDuration &&
				!THEORAPLAY_isDecoding(movie.decoder) && !movieQueuedBytes())
			{
				return movie.frames ? RemasterProgress::Finished : RemasterProgress::Failed;
			}
			drawRemasterMovie(elapsed);
			return RemasterProgress::Running;
		}
	}
}
