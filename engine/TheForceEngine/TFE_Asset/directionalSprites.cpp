#include "directionalSprites.h"
#include "coopUniformPalette.h"
#include <TFE_DarkForces/Coop/coopObjects.h>
#include <TFE_DarkForces/hud.h>
#include <TFE_DarkForces/Coop/coopRuntime.h>
#include <TFE_FileSystem/paths.h>
#ifdef _WIN32
#include <TFE_FileSystem/fileutil.h>
#include "../../../session/session.h"
#include <sstream>
#endif
#include <TFE_Jedi/Level/robjData.h>
#include <TFE_Jedi/Level/rsector.h>
#include <TFE_Settings/settings.h>
#include <TFE_System/system.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>

namespace TFE_Sprite_Jedi
{
	namespace
	{
		constexpr char PackMagic[] = "TFEDIR1";
		constexpr char HdPackMagic[] = "TFEDIRH";
		constexpr size_t PaletteBytes = 256 * 3;
		constexpr size_t MaxPackBytes = 16 * 1024 * 1024;
		constexpr size_t MaxHdPackBytes = 32 * 1024 * 1024;
		constexpr size_t MaxPreparedHdBytes = 128 * 1024 * 1024;
		constexpr size_t MaxPreparedCells = 4096;
		constexpr char UniformMagic[] = "TFEUNIF1";
		constexpr fixed16_16 CrawlspaceFitHeight = fixed16_16(2.86 * ONE_16);
		constexpr size_t MaxEntries = 512;
		constexpr size_t MaxCells = 2048;
		constexpr size_t MaxCellWidth = 288;
		constexpr size_t MaxCellHeight = 256;
		constexpr s32 MaxAnchor = 1024;
		constexpr u16 MirrorBit = 0x8000;
		constexpr u16 CellMask = MirrorBit - 1;

		struct Reader
		{
			const std::vector<u8>& bytes;
			size_t offset = 0;

			const u8* take(size_t count)
			{
				if (count > bytes.size() - offset)
					return nullptr;
				const u8* data = bytes.data() + offset;
				offset += count;
				return data;
			}
		};

		u16 readU16(const u8* bytes)
		{
			return u16(bytes[0] | (u16(bytes[1]) << 8));
		}

		s32 readS16(const u8* bytes)
		{
			const u16 value = readU16(bytes);
			return value < 0x8000 ? s32(value) : s32(value) - 0x10000;
		}

		std::string upperName(const char* text, size_t length)
		{
			std::string name(text, length);
			for (char& character : name)
			{
				if (character >= 'a' && character <= 'z')
					character -= 'a' - 'A';
			}
			return name;
		}

		bool validName(const std::string& name)
		{
			if (name.size() < 5 || name.compare(name.size() - 4, 4, ".WAX"))
				return false;
			return std::all_of(name.begin(), name.end() - 4, [](char character)
			{
				return (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') ||
					character == '_' || character == '-';
			});
		}

		struct Entry
		{
			u8 animation = 0;
			u8 frame = 0;
			std::array<u16, WAX_MAX_VIEWS> refs{};
		};

		struct SourceCell
		{
			u16 width;
			u16 height;
			s32 left;
			s32 top;
			const u8* pixels;
		};

		using SourceEntries = std::unordered_map<std::string, std::vector<Entry>>;

		// These are the native renderer's FME layout, with two frames sharing one
		// uncompressed cell. Pixels follow CellHeader, then an aligned offset table.
		struct CellHeader
		{
			WaxFrame normal;
			WaxFrame mirrored;
			WaxFrame fit;
			WaxFrame fitMirrored;
			WaxCell cell;
		};

		struct PreparedCell
		{
			std::unique_ptr<u8[]> storage;
			CellHeader* frames;
			std::vector<u32> hdPixels;
			HdWaxCell hdCell{};
			HdWax hdWax{};
		};

		using CellKey = std::tuple<u16, s32, s32, u8, bool, bool>;
		using DrawViews = std::array<DirectionalDrawFrame, WAX_MAX_VIEWS>;
		using DrawAnimations = std::map<u16, DrawViews>;

		constexpr const char* JanMapping = "JANCOOP.WAX";
		constexpr std::array<u8, 13> JanFrames{4, 1, 0, 7, 1, 1, 1, 0, 0, 0, 0, 0, 2};
		constexpr size_t JanMappingCount = 17;
		std::vector<u8> s_pack;
		std::vector<u8> s_janPack;
		std::vector<SourceCell> s_cells;
		size_t s_janCellStart = 0;
		std::array<u8, 256> s_remap{}, s_janRemap{};
		SourceEntries s_entries;
		std::vector<u8> s_avatarPack;
		std::vector<SourceCell> s_avatarCells;
		SourceEntries s_avatarEntries;
		std::array<u8, 256> s_avatarRemap{};
		std::vector<u8> s_hdPack;
		std::vector<SourceCell> s_hdCells;
		SourceEntries s_hdEntries;
		std::unordered_map<const void*, const HdWax*> s_directionalHdWaxes;
		std::unordered_map<const JediWax*, DrawAnimations> s_preparedHdActors;
		std::array<DrawAnimations, 3> s_preparedHdAvatars;
		std::array<std::array<DrawAnimations, 3>, CoopUniformColorCount - 1> s_preparedHdUniforms;
		using UniformMasks = std::vector<std::vector<u8>>;
		UniformMasks s_avatarUniformMasks, s_hdUniformMasks;
		std::array<UniformRamp, CoopUniformColorCount - 1> s_avatarUniformRamps{};
		bool s_remaster = false;
		std::map<CellKey, PreparedCell> s_preparedCells;
		std::unordered_map<const JediWax*, DrawAnimations> s_preparedActors;
		std::array<DrawAnimations, 2> s_preparedAvatars;
		DrawAnimations s_preparedJan;
		std::array<std::array<DrawAnimations, 2>, CoopUniformColorCount - 1> s_preparedUniforms;
		std::array<UniformRamp, CoopUniformColorCount - 1> s_uniformRamps{}, s_janUniformRamps{};
		std::array<DrawAnimations, CoopUniformColorCount - 1> s_preparedJanUniforms;
		std::vector<std::vector<u8>> s_janUniformMasks;
		bool s_auditedUniformPack = false;
		std::vector<DirectionalDrawFrame> s_textures;
		size_t s_preparedBytes = 0;
		size_t s_preparedHdBytes = 0;

		std::string s_attemptedPath;
		std::string s_status;

		bool readPack(const char* path, std::vector<u8>& bytes, size_t limit = MaxPackBytes)
		{
			std::ifstream file(std::filesystem::u8path(path), std::ios::binary | std::ios::ate);
			const auto size = file ? file.tellg() : std::streampos(-1);
			if (size <= 0 || size > std::streampos(limit))
				return false;
			bytes.resize(size_t(size));
			file.seekg(0);
			return bool(file.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())));
		}

		bool matchesPackDigest(const std::vector<u8>& bytes, const std::array<u8, 32>& identity)
		{
#ifdef _WIN32
			std::istringstream stream(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
			std::array<u8, 32> digest{};
			return TFE_Coop::archiveSha256(stream, digest) && identity == digest;
#else
			return false;
#endif
		}

		bool isAuditedUniformPack(const std::vector<u8>& bytes)
		{
			constexpr std::array<u8, 32> identity{
				0x8d, 0xa3, 0xd7, 0x4b, 0xd6, 0xa8, 0xdb, 0xf3, 0x10, 0x10, 0x93, 0x36, 0xdf, 0x92, 0x0c, 0x48,
				0xad, 0x57, 0x2e, 0xda, 0xb9, 0x62, 0xab, 0xf3, 0xa9, 0xa1, 0xac, 0xcf, 0xf2, 0x02, 0xec, 0x56
			};
			return matchesPackDigest(bytes, identity);
		}

		bool parsePack(const std::vector<u8>& bytes, SourceEntries& mappingsByName, std::vector<SourceCell>& sourceCells, bool hd = false)
		{
			Reader reader{bytes};
			const u8* header = reader.take(sizeof(PackMagic) + 4);
			if (!header || std::memcmp(header, hd ? HdPackMagic : PackMagic, sizeof(PackMagic)) ||
				(!hd && !reader.take(PaletteBytes)))
				return false;
			const u16 entries = readU16(header + sizeof(PackMagic));
			const u16 cells = readU16(header + sizeof(PackMagic) + 2);
			if (!entries || entries > MaxEntries || !cells || cells > MaxCells)
				return false;

			for (u16 index = 0; index < entries; ++index)
			{
				const u8* data = reader.take(18 + 2 * WAX_MAX_VIEWS);
				if (!data)
					return false;
				const u8* nameEnd = std::find(data, data + 16, 0);
				if (nameEnd == data + 16 || !std::all_of(nameEnd, data + 16, [](u8 value) { return !value; }))
					return false;
				const std::string name = upperName(reinterpret_cast<const char*>(data), size_t(nameEnd - data));
				if (!validName(name) || data[16] >= WAX_MAX_ANIM || data[17] >= WAX_MAX_FRAMES)
					return false;

				Entry entry;
				entry.animation = data[16];
				entry.frame = data[17];
				for (s32 view = 0; view < WAX_MAX_VIEWS; ++view)
				{
					const u16 ref = readU16(data + 18 + 2 * view);
					if ((ref && !(ref & CellMask)) || (ref & CellMask) > cells)
						return false;
					entry.refs[view] = ref;
				}
				auto& mappings = mappingsByName[name];
				if (std::none_of(entry.refs.begin(), entry.refs.end(), [](u16 ref) { return ref != 0; }) ||
					std::any_of(mappings.begin(), mappings.end(), [&](const Entry& item)
					{
						return item.animation == entry.animation && item.frame == entry.frame;
					}))
					return false;
				mappings.push_back(entry);
			}

			for (u16 index = 0; index < cells; ++index)
			{
				const u8* dimensions = reader.take(8);
				if (!dimensions)
					return false;
				SourceCell cell{readU16(dimensions), readU16(dimensions + 2), readS16(dimensions + 4), readS16(dimensions + 6), nullptr};
				const size_t scale = hd ? 2 : 1;
				const s32 anchorLimit = s32(scale) * MaxAnchor;
				if (!cell.width || cell.width > MaxCellWidth * scale ||
					!cell.height || cell.height > MaxCellHeight * scale ||
					cell.left < -anchorLimit || cell.left > anchorLimit || cell.top < -anchorLimit || cell.top > anchorLimit ||
					(hd && ((cell.width & 1) || (cell.height & 1))))
					return false;
				const size_t stride = hd ? 4 : 1;
				const size_t count = size_t(cell.width) * cell.height * stride;
				cell.pixels = reader.take(count);
				if (!cell.pixels)
					return false;
				bool visible = false;
				for (size_t pixel = stride - 1; pixel < count && !visible; pixel += stride)
					visible = cell.pixels[pixel] != 0;
				if (!visible)
					return false;
				sourceCells.push_back(cell);
			}
			return reader.offset == bytes.size();
		}

		void preparePalette(const std::vector<u8>& bytes, const u8* levelPalette, std::array<u8, 256>& remap)
		{
			const u8* palette = bytes.data() + sizeof(PackMagic) + 4;
			// The native palette channels are six-bit. Index 0 stays transparent,
			// and the HUD rewrites its palette entries while the player is alive.
			remap[0] = 0;
			for (s32 index = 1; index < 256; ++index)
			{
				s32 closest = 3 * 255 * 255 + 1;
				for (s32 i = 1; i < 256; ++i)
				{
					if (i >= TFE_DarkForces::HUD_COLORS_START && i < TFE_DarkForces::HUD_COLORS_START + TFE_DarkForces::HUD_COLORS_COUNT)
						continue;
					s32 distance = 0;
					for (s32 channel = 0; channel < 3; ++channel)
					{
						const s32 component = std::min<s32>(levelPalette[i * 3 + channel], 63);
						const s32 native8 = (component << 2) | (component >> 4);
						const s32 delta = palette[index * 3 + channel] - native8;
						distance += delta * delta;
					}
					if (distance < closest)
					{
						closest = distance;
						remap[index] = u8(i);
					}
				}
			}
		}

		void prepareUniformRamps(const u8* levelPalette, const u8* colormap, const UniformShades& source,
			std::array<UniformRamp, CoopUniformColorCount - 1>& ramps)
		{
			UniformPalette native{};
			for (unsigned index = 0; index < native.size(); ++index)
				for (unsigned channel = 0; channel < native[index].size(); ++channel)
				{
					const int value = std::min<int>(63, levelPalette[index * 3 + channel]);
					native[index][channel] = (value << 2) | (value >> 4);
				}
			for (u8 color = 1; color < CoopUniformColorCount; ++color)
				ramps[color - 1] = uniformPaletteRamp(native, source, color,
					TFE_DarkForces::HUD_COLORS_START, TFE_DarkForces::HUD_COLORS_COUNT, colormap);
		}

		const u8* supplementaryUniformMask(u16 id, bool hd)
		{
			const auto& masks = hd ? s_hdUniformMasks : s_avatarUniformMasks;
			return masks.empty() || masks[id - 1].empty() ? nullptr : masks[id - 1].data();
		}

		PreparedCell* prepareCell(u16 id, const WaxAnim& anim, u8 uniformColor, bool hd, bool overlay)
		{
			const CellKey key{id, anim.worldWidth, anim.worldHeight, uniformColor, hd, overlay};
			auto found = s_preparedCells.find(key);
			if (found != s_preparedCells.end())
				return &found->second;

			const SourceCell& source = (hd ? s_hdCells : overlay ? s_avatarCells : s_cells)[id - 1];
			const bool jan = !hd && !overlay && !s_janPack.empty() && id > s_janCellStart;
			const auto& remap = overlay ? s_avatarRemap : jan ? s_janRemap : s_remap;
			const auto* janMask = uniformColor && jan && !s_janUniformMasks.empty() ?
				s_janUniformMasks[id - s_janCellStart - 1].data() : nullptr;
			const auto* supplementMask = uniformColor && (hd || overlay) ? supplementaryUniformMask(id, hd) : nullptr;
			const s32 resolution = hd ? 2 : 1;
			const s32 width = source.width / resolution;
			const s32 height = source.height / resolution;
			const size_t pixels = size_t(width) * height;
			const size_t columnTableOffset = (sizeof(CellHeader) + pixels + 3) & ~size_t(3);
			const size_t bytes = columnTableOffset + sizeof(u32) * width;
			const size_t hdPixelCount = hd ? size_t(source.width) * source.height : 0;
			const size_t renderBytes = bytes + hdPixelCount * sizeof(u32);
			const size_t budget = hd ? MaxPreparedHdBytes : MaxPackBytes;
			auto& preparedBytes = hd ? s_preparedHdBytes : s_preparedBytes;
			const size_t preparedCount = hd ? s_directionalHdWaxes.size() :
				s_preparedCells.size() - s_directionalHdWaxes.size();
			if (preparedCount >= MaxPreparedCells || renderBytes > budget - preparedBytes)
				return nullptr;

			auto buffer = std::make_unique<u8[]>(bytes);
			auto* header = new (buffer.get()) CellHeader{};
			header->cell.sizeX = width;
			header->cell.sizeY = height;
			header->cell.columnOffset = u32(columnTableOffset);
			header->cell.textureId = -1;

			// Native sprite coordinates are relative to the bottom edge. The
			// supplier's top offset denotes the distance from the top to the feet.
			const auto scale = [resolution](s32 pixels, s32 scale16) {
				return s32(s64(pixels) * scale16 / ((SPRITE_SCALE_FIXED >> 16) * resolution));
			};
			WaxFrame& frame = header->normal;
			frame.widthWS = scale(source.width, anim.worldWidth);
			frame.heightWS = scale(source.height, anim.worldHeight);
			frame.offsetX = scale(source.left, anim.worldWidth);
			frame.offsetY = scale(source.height - source.top, anim.worldHeight);
			frame.cellOffset = s32(offsetof(CellHeader, cell));
			frame.pool = POOL_LEVEL;
			if (!frame.widthWS || !frame.heightWS)
				return nullptr;
			header->mirrored = frame;
			header->mirrored.offsetX = scale(source.width - source.left, anim.worldWidth);
			header->mirrored.flip = 1;
			// The body keeps its accepted physical size. A roomier artwork
			// silhouette uses the same texture and ground pivot in a short tunnel.
			header->fit = frame;
			const fixed16_16 aboveFeet = frame.heightWS - frame.offsetY;
			if (aboveFeet > CrawlspaceFitHeight)
			{
				header->fit.offsetY = fixed16_16(s64(frame.offsetY) * CrawlspaceFitHeight / aboveFeet);
				header->fit.heightWS = header->fit.offsetY + CrawlspaceFitHeight;
			}
			header->fitMirrored = header->fit;
			header->fitMirrored.offsetX = header->mirrored.offsetX;
			header->fitMirrored.flip = 1;

			PreparedCell prepared{std::move(buffer), header, {}};
			u8* image = prepared.storage.get() + sizeof(CellHeader);
			auto* columns = reinterpret_cast<u32*>(prepared.storage.get() + columnTableOffset);
			for (s32 x = 0; x < width; ++x)
				columns[x] = u32(x) * height;
			if (hd)
			{
				// TFEDIRH is top-down RGBA. Reverse each source row to match
				// WXX storage, whose atlas upload reverses both axes so the
				// resulting texture has the same bottom-up rows as native WAX.
				prepared.hdPixels.resize(hdPixelCount);
				const auto& tint = hdUniformRamp(uniformColor);
				for (size_t row = 0; row < source.height; ++row)
				{
					const size_t rowStart = row * source.width;
					for (size_t column = 0; column < source.width; ++column)
					{
						const size_t index = rowStart + column;
						const u8* rgba = source.pixels + 4 * index;
						u32 rgb = u32(rgba[0]) | (u32(rgba[1]) << 8) | (u32(rgba[2]) << 16);
						if (supplementMask && supplementMask[index])
						{
							const auto target = tint[(54 * rgba[0] + 183 * rgba[1] + 19 * rgba[2]) >> 8];
							rgb = u32(target[0]) | (u32(target[1]) << 8) | (u32(target[2]) << 16);
						}
						prepared.hdPixels[rowStart + source.width - column - 1] = rgb | (u32(rgba[3]) << 24);
					}
				}
			}
			else
			{
				for (s32 x = 0; x < width; ++x)
				{
					for (s32 y = 0; y < height; ++y)
					{
						const size_t offset = columns[x] + height - y - 1;
						const u8 index = source.pixels[offset];
						u8 target = remap[index];
						if (supplementMask && supplementMask[offset])
							target = s_avatarUniformRamps[uniformColor - 1][supplementMask[offset] - 1];
						else if (janMask && janMask[offset])
							target = s_janUniformRamps[uniformColor - 1][janMask[offset] - 1];
						else if (!jan && !overlay && uniformColor && index >= UniformGreenFirst && index < UniformGreenEnd)
							target = s_uniformRamps[uniformColor - 1][index - UniformGreenFirst];
						image[columns[x] + y] = target ? target : remap[index];
					}
				}
			}

			preparedBytes += renderBytes;
			auto& asset = s_preparedCells.emplace(key, std::move(prepared)).first->second;
			if (hd)
			{
				asset.hdCell = {0, u32(hdPixelCount), asset.hdPixels.data()};
				asset.hdWax = {1, &asset.hdCell};
				s_directionalHdWaxes.emplace(header, &asset.hdWax);
			}
			s_textures.push_back({&header->normal, header});
			return &asset;
		}

		u16 frameKey(s32 animation, s32 frame)
		{
			return u16(animation * WAX_MAX_FRAMES + frame);
		}
	}

	void clearEnemyDirections()
	{
		s_textures.clear();
		s_directionalHdWaxes.clear();
		s_preparedHdActors.clear();
		for (auto& avatar : s_preparedHdAvatars) avatar.clear();
		for (auto& colors : s_preparedHdUniforms)
			for (auto& avatar : colors) avatar.clear();
		s_avatarUniformMasks.clear();
		s_hdUniformMasks.clear();
		s_hdEntries.clear();
		s_hdCells.clear();
		s_hdPack.clear();
		s_remaster = false;
		s_preparedHdBytes = 0;
		s_preparedActors.clear();
		for (auto& avatar : s_preparedAvatars) avatar.clear();
		s_preparedJan.clear();
		for (auto& uniform : s_preparedJanUniforms) uniform.clear();
		s_janUniformMasks.clear();
		s_janPack.clear();
		s_janCellStart = 0;
		s_avatarEntries.clear();
		s_avatarCells.clear();
		s_avatarPack.clear();
		for (auto& colors : s_preparedUniforms)
			for (auto& avatar : colors) avatar.clear();
		s_auditedUniformPack = false;
		s_preparedCells.clear();
		s_entries.clear();
		s_cells.clear();
		s_pack.clear();
		s_preparedBytes = 0;
	}

	static constexpr const char* MissingPortablePack =
		"Directional artwork is missing. Copy your local Authentic-Directions.tfedir into Art beside DarkForcesCoop.exe, or select it in Multiplayer Settings. Native artwork is active.";

	static std::vector<std::filesystem::path> directionalPackPaths(bool hd = false, bool overlay = false)
	{
		const auto* settings = TFE_Settings::getGraphicsSettings();
		const auto program = std::filesystem::u8path(TFE_Paths::getPath(PATH_PROGRAM));
		std::vector<std::filesystem::path> paths;
		const auto add = [&](const std::filesystem::path& path)
		{
			const auto normalized = path.lexically_normal();
			if (std::find(paths.begin(), paths.end(), normalized) == paths.end())
				paths.push_back(normalized);
		};
		const char* filename = hd ? "HD-Directions.tfedir" : overlay ?
			"Coop-Avatar-Directions.tfedir" : "Authentic-Directions.tfedir";
		if (!hd && !overlay && settings->enemyDirectionPack[0])
		{
			const auto configured = std::filesystem::u8path(settings->enemyDirectionPack);
			add(configured.is_absolute() ? configured : program / configured);
		}
		add(program / "Art" / filename);
		add(program / filename);
#ifdef _WIN32
		// Development launchers may stage support files in the working directory.
		// A standalone install can also keep its pack beside the executable.
		char directory[TFE_MAX_PATH]{};
		FileUtil::getExecutionDirectory(directory);
		if (directory[0])
		{
			const auto install = std::filesystem::u8path(directory);
			add(install / "Art" / filename);
			add(install / filename);
		}
#endif
		return paths;
	}

	static bool packFileExists(const std::filesystem::path& path)
	{
		std::error_code error;
		return std::filesystem::is_regular_file(path, error);
	}

	static bool avatarArtKey(const std::string& name)
	{
		return name == "KYLE.WAX" || name == "REBEL.WAX" || name == JanMapping ||
			name == "STORMFIN.WAX" || name == "OFFCFIN.WAX" || name == "COMMANDO.WAX";
	}

	static bool avatarPoseEntry(const Entry& entry)
	{
		return entry.animation >= COOP_VISUAL_CROUCH_IDLE && entry.animation <= COOP_VISUAL_RECOVERY &&
			entry.frame <= (entry.animation == COOP_VISUAL_CRAWL ? 1 : 0);
	}

	static bool readSupplementaryUniformMasks(std::filesystem::path path, const std::vector<u8>& pack,
		const std::vector<SourceCell>& cells, const SourceEntries& entries, bool hd, UniformMasks& masks)
	{
		path.replace_extension(".uniform");
		if (!packFileExists(path))
			return false;
		std::vector<u8> bytes;
		if (!readPack(path.u8string().c_str(), bytes))
			return false;
		Reader reader{bytes};
		const size_t magicSize = sizeof(UniformMagic) - 1;
		const auto* magic = reader.take(magicSize);
		const auto* identity = reader.take(32);
		const auto* count = reader.take(2);
		if (!magic || std::memcmp(magic, UniformMagic, magicSize) || !count || readU16(count) != cells.size())
			return false;
		std::array<u8, 32> digest{};
		std::copy_n(identity, digest.size(), digest.begin());
		if (!matchesPackDigest(pack, digest))
			return false;

		std::vector<bool> allowed(cells.size(), false);
		for (const char* actor : {"KYLE.WAX", "REBEL.WAX", JanMapping})
		{
			const auto found = entries.find(actor);
			if (found != entries.end())
				for (const auto& entry : found->second)
					for (u16 ref : entry.refs)
						if (ref)
							allowed[(ref & CellMask) - 1] = true;
		}
		UniformMasks parsed(cells.size());
		size_t masked = 0;
		for (size_t index = 0; index < cells.size(); ++index)
		{
			const auto* present = reader.take(1);
			if (!present || *present > 1)
				return false;
			if (!*present)
				continue;
			if (!allowed[index])
				return false;
			const auto& cell = cells[index];
			const size_t size = size_t(cell.width) * cell.height;
			const auto* shades = reader.take(size);
			if (!shades)
				return false;
			for (size_t pixel = 0; pixel < size; ++pixel)
				if (shades[pixel] > (hd ? 1 : UniformShadeCount) ||
					(shades[pixel] && !cell.pixels[hd ? 4 * pixel + 3 : pixel]))
					return false;
			parsed[index].assign(shades, shades + size);
			++masked;
		}
		if (!masked || reader.offset != bytes.size())
			return false;
		masks = std::move(parsed);
		TFE_System::logWrite(LOG_MSG, "Directional sprites", "Loaded %s uniform masks cells=%zu", hd ? "HD" : "Classic", masked);
		return true;
	}

	static void loadAvatarOverlay(const u8* levelPalette, const u8* colormap)
	{
		for (const auto& candidate : directionalPackPaths(false, true))
		{
			if (!packFileExists(candidate))
				continue;
			const auto path = candidate.u8string();
			if (readPack(path.c_str(), s_avatarPack) && parsePack(s_avatarPack, s_avatarEntries, s_avatarCells) &&
				std::all_of(s_avatarEntries.begin(), s_avatarEntries.end(), [](const auto& family)
				{
					return avatarArtKey(family.first) && std::all_of(family.second.begin(), family.second.end(), avatarPoseEntry);
				}))
			{
				preparePalette(s_avatarPack, levelPalette, s_avatarRemap);
				if (TFE_DarkForces::coopEnabled() &&
					readSupplementaryUniformMasks(candidate, s_avatarPack, s_avatarCells, s_avatarEntries, false, s_avatarUniformMasks))
					prepareUniformRamps(levelPalette, colormap, janUniformShades(), s_avatarUniformRamps);
				TFE_System::logWrite(LOG_MSG, "Directional sprites", "Loaded Classic avatar pack '%s' families=%zu cells=%zu",
					path.c_str(), s_avatarEntries.size(), s_avatarCells.size());
				return;
			}
			s_avatarEntries.clear();
			s_avatarCells.clear();
			s_avatarPack.clear();
			TFE_System::logWrite(LOG_WARNING, "Directional sprites", "Ignoring incompatible Classic avatar pack '%s'.", path.c_str());
		}
	}

	static void loadHdDirections()
	{
		const auto* darkForces = TFE_Settings::getGameHeader("Dark Forces");
		s_remaster = darkForces && darkForces->sourcePath[0] &&
			packFileExists(std::filesystem::u8path(darkForces->sourcePath) / "enhanced.gob");
		if (!s_remaster)
			return;
		for (const auto& candidate : directionalPackPaths(true))
		{
			if (!packFileExists(candidate))
				continue;
			const std::string path = candidate.u8string();
			if (readPack(path.c_str(), s_hdPack, MaxHdPackBytes) && parsePack(s_hdPack, s_hdEntries, s_hdCells, true))
			{
				if (TFE_DarkForces::coopEnabled())
					readSupplementaryUniformMasks(candidate, s_hdPack, s_hdCells, s_hdEntries, true, s_hdUniformMasks);
				TFE_System::logWrite(LOG_MSG, "Directional sprites", "Loaded HD pack '%s'", path.c_str());
				return;
			}
			s_hdEntries.clear();
			s_hdCells.clear();
			s_hdPack.clear();
			TFE_System::logWrite(LOG_WARNING, "Directional sprites", "Ignoring incompatible HD pack '%s'.", path.c_str());
		}
	}

	const HdWax* getDirectionalHdWaxData(const void* base)
	{
		const auto found = s_directionalHdWaxes.find(base);
		return found == s_directionalHdWaxes.end() ? nullptr : found->second;
	}

	static std::vector<std::filesystem::path> janPackPaths()
	{
		std::vector<std::filesystem::path> paths{
			std::filesystem::u8path(TFE_Paths::getPath(PATH_PROGRAM)) / "Art" / "Jan-Ors.tfedir"
		};
#ifdef _WIN32
		char directory[TFE_MAX_PATH]{};
		FileUtil::getExecutionDirectory(directory);
		if (directory[0])
		{
			const auto install = std::filesystem::u8path(directory) / "Art" / "Jan-Ors.tfedir";
			if (install != paths.front())
				paths.push_back(install);
		}
#endif
		return paths;
	}

	static bool readJanPack(const char* path, std::vector<u8>& bytes, SourceEntries& mappings, std::vector<SourceCell>& cells)
	{
		if (!readPack(path, bytes) || !parsePack(bytes, mappings, cells) || mappings.size() != 1)
			return false;
		const auto actor = mappings.find(JanMapping);
		return actor != mappings.end() && actor->second.size() == JanMappingCount &&
			std::all_of(actor->second.begin(), actor->second.end(), [](const Entry& entry)
			{
				return entry.animation < JanFrames.size() && entry.frame < JanFrames[entry.animation] &&
					std::all_of(entry.refs.begin(), entry.refs.end(), [](u16 ref) { return ref != 0; });
			});
	}

	static bool readJanUniformMask(std::filesystem::path path, const std::vector<u8>& pack,
		const std::vector<SourceCell>& cells, std::vector<std::vector<u8>>& masks)
	{
		constexpr std::array<u8, 32> expectedPack{
			0x7d, 0x35, 0x39, 0x1b, 0x3c, 0x94, 0x56, 0xc0, 0x7d, 0x7a, 0xeb, 0x20, 0x9a, 0x69, 0x55, 0xda,
			0x12, 0x86, 0x99, 0xe7, 0x53, 0x49, 0x32, 0x42, 0xce, 0xa7, 0x97, 0xb6, 0x45, 0xcf, 0x42, 0x98
		};
		constexpr std::array<u8, 32> expectedMask{
			0xbb, 0x03, 0x9c, 0xda, 0xe8, 0xe7, 0x81, 0x42, 0x68, 0xbf, 0xce, 0x7e, 0x2a, 0xb4, 0x8a, 0xbb,
			0x53, 0xda, 0x87, 0xe1, 0xda, 0x46, 0x45, 0x88, 0xcc, 0x52, 0xcb, 0x81, 0x9c, 0x99, 0xbd, 0x4b
		};
		constexpr u8 maskMagic[]{'T', 'F', 'E', 'J', 'A', 'N', 'M', '1'};
		path.replace_extension(".uniform");
		std::vector<u8> bytes;
		if (!readPack(path.u8string().c_str(), bytes) || !matchesPackDigest(bytes, expectedMask) ||
			!matchesPackDigest(pack, expectedPack))
			return false;
		Reader reader{bytes};
		const u8* header = reader.take(sizeof(maskMagic) + expectedPack.size() + 2);
		if (!header || std::memcmp(header, maskMagic, sizeof(maskMagic)) ||
			!std::equal(expectedPack.begin(), expectedPack.end(), header + sizeof(maskMagic)) ||
			readU16(header + sizeof(maskMagic) + expectedPack.size()) != cells.size())
			return false;

		std::vector<std::vector<u8>> validated;
		for (const auto& cell : cells)
		{
			const size_t size = size_t(cell.width) * cell.height;
			const u8* mask = reader.take(size);
			if (!mask || std::none_of(mask, mask + size, [](u8 value) { return value != 0; }))
				return false;
			for (size_t pixel = 0; pixel < size; ++pixel)
				if (mask[pixel] > UniformShadeCount || (mask[pixel] && !cell.pixels[pixel]))
					return false;
			validated.emplace_back(mask, mask + size);
		}
		if (reader.offset != bytes.size())
			return false;
		masks = std::move(validated);
		return true;
	}

	bool hasCoopJanUniformColors()
	{
		for (const auto& candidate : janPackPaths())
		{
			if (!packFileExists(candidate))
				continue;
			std::vector<u8> bytes;
			SourceEntries mappings;
			std::vector<SourceCell> cells;
			std::vector<std::vector<u8>> masks;
			if (readJanPack(candidate.u8string().c_str(), bytes, mappings, cells))
				return readJanUniformMask(candidate, bytes, cells, masks);
		}
		return false;
	}

	bool hasCoopJanPack()
	{
		for (const auto& candidate : janPackPaths())
		{
			std::vector<u8> bytes;
			SourceEntries mappings;
			std::vector<SourceCell> cells;
			if (packFileExists(candidate) && readJanPack(candidate.u8string().c_str(), bytes, mappings, cells))
				return true;
		}
		return false;
	}

	static void loadJanDirections(const u8* levelPalette, const u8* colormap)
	{
		for (const auto& candidate : janPackPaths())
		{
			if (!packFileExists(candidate))
				continue;
			std::vector<u8> bytes;
			SourceEntries mappings;
			std::vector<SourceCell> cells;
			const auto path = candidate.u8string();
			if (!readJanPack(path.c_str(), bytes, mappings, cells) || s_cells.size() + cells.size() > MaxCells)
			{
				TFE_System::logWrite(LOG_WARNING, "Directional sprites", "Invalid experimental Jan pack '%s'.", path.c_str());
				continue;
			}
			s_janCellStart = s_cells.size();
			auto& entries = mappings.at(JanMapping);
			for (auto& entry : entries)
				for (auto& ref : entry.refs)
					ref = u16((ref & MirrorBit) | ((ref & CellMask) + s_janCellStart));
			s_entries.insert_or_assign(JanMapping, std::move(entries));
			s_cells.insert(s_cells.end(), cells.begin(), cells.end());
			if (TFE_DarkForces::coopEnabled() && readJanUniformMask(candidate, bytes, cells, s_janUniformMasks))
				prepareUniformRamps(levelPalette, colormap, janUniformShades(), s_janUniformRamps);
			s_janPack = std::move(bytes);
			preparePalette(s_janPack, levelPalette, s_janRemap);
			TFE_System::logWrite(LOG_MSG, "Directional sprites", "Loaded experimental Jan pack '%s'", path.c_str());
			break;
		}
	}

	bool hasCoopUniformColors()
	{
		for (const auto& candidate : directionalPackPaths())
		{
			if (!packFileExists(candidate))
				continue;
			std::vector<u8> bytes;
			SourceEntries mappings;
			std::vector<SourceCell> cells;
			const auto path = candidate.u8string();
			if (readPack(path.c_str(), bytes) && parsePack(bytes, mappings, cells))
				return isAuditedUniformPack(bytes);
		}
		return false;
	}

	bool readCoopAvatarPreview(const char* name, std::vector<u32>& rgba, s32& width, s32& height, u8 uniformColor)
	{
		const bool jan = std::strcmp(name, JanMapping) == 0;
		for (const auto& candidate : jan ? janPackPaths() : directionalPackPaths())
		{
			if (!packFileExists(candidate))
				continue;
			std::vector<u8> bytes;
			SourceEntries mappings;
			std::vector<SourceCell> cells;
			const auto path = candidate.u8string();
			if (jan ? !readJanPack(path.c_str(), bytes, mappings, cells) :
				(!readPack(path.c_str(), bytes) || !parsePack(bytes, mappings, cells)))
				continue;
			const auto actor = mappings.find(name);
			if (actor == mappings.end())
				return false;
			// Avatar idle uses native animation 5. Fall back to a moving pose
			// if a compatible local pack provides only movement frames.
			const auto idle = std::find_if(actor->second.begin(), actor->second.end(), [](const Entry& entry)
			{
				return entry.animation == 5 && entry.frame == 0;
			});
			const auto& entry = idle == actor->second.end() ? actor->second.front() : *idle;
			const auto first = std::find_if(entry.refs.begin(), entry.refs.end(), [](u16 ref) { return ref != 0; });
			const u16 ref = *first;
			const auto& cell = cells[(ref & CellMask) - 1];
			const bool colorUniform = uniformColor > 0 && uniformColor < CoopUniformColorCount &&
				(actor->first == "KYLE.WAX" || actor->first == "REBEL.WAX") && isAuditedUniformPack(bytes);
			std::vector<std::vector<u8>> janMasks;
			const bool colorJan = jan && uniformColor > 0 && uniformColor < CoopUniformColorCount &&
				readJanUniformMask(candidate, bytes, cells, janMasks);
			const auto shades = janUniformShades();
			const u8* palette = bytes.data() + sizeof(PackMagic) + 4;
			width = cell.width;
			height = cell.height;
			rgba.resize(size_t(width) * height);
			for (s32 y = 0; y < height; ++y)
				for (s32 x = 0; x < width; ++x)
				{
					const s32 sourceX = ref & MirrorBit ? width - 1 - x : x;
					const size_t offset = size_t(sourceX) * height + y;
					const u8 index = cell.pixels[offset];
					const u8* rgb = palette + index * 3;
					UniformRgb color{rgb[0], rgb[1], rgb[2]};
					if (colorJan && janMasks[(ref & CellMask) - 1][offset])
						color = uniformColorTarget(shades[janMasks[(ref & CellMask) - 1][offset] - 1], uniformColor);
					else if (colorUniform && index >= UniformGreenFirst && index < UniformGreenEnd)
						color = uniformColorTarget(color, uniformColor);
					rgba[y * width + x] = index ? 0xff000000u | (u32(color[2]) << 16) | (u32(color[1]) << 8) | color[0] : 0;
				}
			return true;
		}
		return false;
	}

	const char* directionalPackWarning()
	{
		const auto paths = directionalPackPaths();
		return std::any_of(paths.begin(), paths.end(), packFileExists) ? nullptr : MissingPortablePack;
	}

	const char* enemyDirectionsStatus()
	{
		const auto* settings = TFE_Settings::getGraphicsSettings();
		if (s_attemptedPath != settings->enemyDirectionPack || s_status.empty())
			return nullptr;
		return s_status.c_str();
	}

	void prepareEnemyDirections(const u8* levelPalette, const u8* colormap)
	{
		clearEnemyDirections();
		s_status.clear();
		const auto* settings = TFE_Settings::getGraphicsSettings();
		s_attemptedPath = settings->enemyDirectionPack;
		const char* warning = directionalPackWarning();
		try
		{
			std::string loadedPath;
			for (const auto& candidate : directionalPackPaths())
			{
				if (!packFileExists(candidate))
					continue;
				const auto path = candidate.u8string();
				if (readPack(path.c_str(), s_pack) && parsePack(s_pack, s_entries, s_cells))
				{
					preparePalette(s_pack, levelPalette, s_remap);
					s_auditedUniformPack = TFE_DarkForces::coopEnabled() && isAuditedUniformPack(s_pack);
					if (s_auditedUniformPack)
					{
						UniformShades green{};
						const auto* palette = s_pack.data() + sizeof(PackMagic) + 4;
						for (unsigned shade = 0; shade < green.size(); ++shade)
							std::copy_n(palette + (UniformGreenFirst + shade) * 3, 3, green[shade].begin());
						prepareUniformRamps(levelPalette, colormap, green, s_uniformRamps);
					}
					loadedPath = path;
					break;
				}
				clearEnemyDirections();
				TFE_System::logWrite(LOG_WARNING, "Directional sprites", "Could not load pack '%s'. Trying the next local path.", path.c_str());
			}
			if (TFE_DarkForces::coopEnabled())
			{
				loadJanDirections(levelPalette, colormap);
				loadAvatarOverlay(levelPalette, colormap);
			}
			loadHdDirections();
			if (loadedPath.empty())
			{
				s_status = warning ? warning : "No valid directional pack. Install Authentic-Directions.tfedir in Art and reload the mission.";
				TFE_System::logWrite(LOG_WARNING, "Directional sprites", "%s", s_status.c_str());
				if (s_hdEntries.empty() && s_avatarEntries.empty())
					return;
			}
			else
				TFE_System::logWrite(LOG_MSG, "Directional sprites", "Loaded pack '%s'", loadedPath.c_str());
			for (const AssetPool pool : {POOL_LEVEL, POOL_GAME})
			{
				for (JediWax* wax : getWaxList(pool))
				{
					AssetPool originalPool;
					if (const char* name = getWaxName(wax, originalPool))
						registerDirectionalWax(wax, name);
				}
			}
			size_t frames = 0;
			for (const auto& actor : s_preparedActors)
				frames += actor.second.size();
			s_status = frames ? "Ready: " + std::to_string(frames) + " mapped animation frames in this mission."
				: "Pack is valid. No mapped actors are loaded in this mission yet.";
			TFE_System::logWrite(LOG_MSG, "Directional sprites", "%s %zu render cells.",
				s_status.c_str(), s_preparedCells.size());
		}
		catch (const std::exception&)
		{
			clearEnemyDirections();
			s_status = "Pack could not be prepared. Original artwork is active.";
			TFE_System::logWrite(LOG_WARNING, "Directional sprites", "%s", s_status.c_str());
		}
	}

	static void prepareWaxMappings(JediWax* wax, const char* name, DrawAnimations& animations,
		bool avatar = false, u8 uniformColor = 0, bool hd = false, bool overlay = false)
	{
		const auto& entries = hd ? s_hdEntries : overlay ? s_avatarEntries : s_entries;
		const auto actor = upperName(name, std::strlen(name));
		const auto mappings = entries.find(actor);
		if (mappings == entries.end())
			return;

		for (const Entry& entry : mappings->second)
		{
			const bool visual = (overlay || hd) && avatarPoseEntry(entry) && avatarArtKey(actor);
			const WaxAnim* anim = WAX_AnimPtr(wax, visual ? 0 : entry.animation);
			if (!anim || (!visual && !avatar && entry.frame >= anim->frameCount) || anim->worldWidth <= 0 || anim->worldWidth > FIXED(16) ||
				anim->worldHeight <= 0 || anim->worldHeight > FIXED(16))
				continue;
			DrawViews views{};
			bool ready = false;
			for (s32 view = 0; view < WAX_MAX_VIEWS; ++view)
			{
				const u16 ref = entry.refs[view];
				if (!ref || (uniformColor && (hd || overlay) && !supplementaryUniformMask(ref & CellMask, hd)))
					continue;
				if (PreparedCell* asset = prepareCell(ref & CellMask, *anim, uniformColor, hd, overlay))
				{
					WaxFrame* frame = (ref & MirrorBit) ? &asset->frames->mirrored : &asset->frames->normal;
					views[view] = {frame, asset->frames};
					ready = true;
				}
			}
			if (ready)
				animations.emplace(frameKey(entry.animation, entry.frame), views);
		}
	}

	void registerDirectionalWax(JediWax* wax, const char* name)
	{
		if (TFE_Settings::getGraphicsSettings()->diagnosticNativeEnemyDirections)
			return;
		DrawAnimations classic;
		prepareWaxMappings(wax, name, classic);
		prepareWaxMappings(wax, name, classic, false, 0, false, true);
		if (!classic.empty())
			s_preparedActors.try_emplace(wax, std::move(classic));
		DrawAnimations hd;
		prepareWaxMappings(wax, name, hd, false, 0, true);
		if (!hd.empty())
			s_preparedHdActors.try_emplace(wax, std::move(hd));
	}

	bool hasCoopAvatarMappings()
	{
		return s_entries.count("KYLE.WAX") || s_entries.count("REBEL.WAX") || !s_janPack.empty();
	}

	bool prepareCoopAvatarDirections(JediWax* wax, bool uniformColors)
	{
		prepareWaxMappings(wax, "KYLE.WAX", s_preparedAvatars[0], true);
		prepareWaxMappings(wax, "REBEL.WAX", s_preparedAvatars[1]);
		const size_t classicKyle = s_preparedAvatars[0].size();
		const size_t classicRebel = s_preparedAvatars[1].size();
		if (!s_preparedAvatars[0].empty())
			prepareWaxMappings(wax, "KYLE.WAX", s_preparedAvatars[0], true, 0, false, true);
		if (!s_preparedAvatars[1].empty())
			prepareWaxMappings(wax, "REBEL.WAX", s_preparedAvatars[1], true, 0, false, true);
		if (!s_janPack.empty())
		{
			prepareWaxMappings(wax, JanMapping, s_preparedJan, true);
			if (s_preparedJan.size() != JanMappingCount ||
				!std::all_of(s_preparedJan.begin(), s_preparedJan.end(), [](const auto& entry)
				{
					return std::all_of(entry.second.begin(), entry.second.end(), [](const auto& view) { return view.frame != nullptr; });
				}))
				s_preparedJan.clear();
			TFE_System::logWrite(LOG_MSG, "Directional sprites", "Experimental Jan frames prepared: %zu", s_preparedJan.size());
		}
		if (!s_preparedAvatars[0].empty())
			prepareWaxMappings(wax, "KYLE.WAX", s_preparedHdAvatars[0], true, 0, true);
		if (!s_preparedAvatars[1].empty())
			prepareWaxMappings(wax, "REBEL.WAX", s_preparedHdAvatars[1], false, 0, true);
		if (!s_preparedJan.empty())
		{
			prepareWaxMappings(wax, JanMapping, s_preparedHdAvatars[2], true, 0, true);
			prepareWaxMappings(wax, JanMapping, s_preparedJan, true, 0, false, true);
		}
		if (uniformColors && !s_preparedJan.empty() && !s_janUniformMasks.empty())
		{
			const size_t cellsBefore = s_preparedCells.size();
			for (u8 color = 1; color < CoopUniformColorCount; ++color)
				prepareWaxMappings(wax, JanMapping, s_preparedJanUniforms[color - 1], true, color);
			TFE_System::logWrite(LOG_MSG, "Directional sprites", "Jan uniform cells prepared: %zu",
				s_preparedCells.size() - cellsBefore);
		}
		if (uniformColors && s_auditedUniformPack)
		{
			const size_t nativeCells = s_preparedCells.size();
			for (u8 color = 1; color < CoopUniformColorCount; ++color)
			{
				auto& matching = s_preparedUniforms[color - 1];
				prepareWaxMappings(wax, "KYLE.WAX", matching[0], true, color);
				prepareWaxMappings(wax, "REBEL.WAX", matching[1], false, color);
			}
			TFE_System::logWrite(LOG_MSG, "Directional sprites", "Cooperative uniform cells prepared: %zu",
				s_preparedCells.size() - nativeCells);
		}
		if (uniformColors && (!s_avatarUniformMasks.empty() || !s_hdUniformMasks.empty()))
		{
			const size_t previous = s_preparedCells.size();
			for (u8 color = 1; color < CoopUniformColorCount; ++color)
			{
				auto& hd = s_preparedHdUniforms[color - 1];
				auto& classic = s_preparedUniforms[color - 1];
				const std::array<const char*, 3> names{"KYLE.WAX", "REBEL.WAX", JanMapping};
				for (size_t i = 0; i < names.size(); ++i)
				{
					if ((i == 0 && !classicKyle) || (i == 1 && !classicRebel) || (i == 2 && s_preparedJan.empty()))
						continue;
					prepareWaxMappings(wax, names[i], i == 2 ? s_preparedJanUniforms[color - 1] : classic[i],
						true, color, false, true);
					prepareWaxMappings(wax, names[i], hd[i], true, color, true);
				}
			}
			TFE_System::logWrite(LOG_MSG, "Directional sprites", "Supplementary uniform cells prepared: %zu, HD bytes=%zu",
				s_preparedCells.size() - previous, s_preparedHdBytes);
		}
		TFE_System::logWrite(LOG_MSG, "Directional sprites", "Player art prepared Kyle=%zu Rebel=%zu",
			classicKyle, classicRebel);
		return !s_preparedAvatars[0].empty() || !s_preparedAvatars[1].empty() || !s_preparedJan.empty();
	}

	bool coopJanPrepared() { return !s_preparedJan.empty(); }

	s32 coopAvatarFrameCount(const SecObject& avatar, s32 anim, s32 nativeCount)
	{
		const auto& art = avatar.flags & OBJ_FLAG_COOP_JAN ? s_preparedJan :
			s_preparedAvatars[bool(avatar.flags & OBJ_FLAG_COOP_REBEL)];
		s32 count = nativeCount;
		while (count < WAX_MAX_FRAMES && art.count(frameKey(anim, count)))
			++count;
		return count;
	}

	const std::vector<DirectionalDrawFrame>& enemyDirectionTextures()
	{
		return s_textures;
	}

	DirectionalDrawFrame resolveEnemyDrawFrame(const SecObject& object, s32 view, bool gpu)
	{
		Wax* original = object.wax;
		const s32 animation = object.anim & 31;
		const s32 frame = object.frame & 31;
		const WaxAnim* anim = WAX_AnimPtr(original, animation);
		const WaxView* nativeView = anim ? WAX_ViewPtr(original, anim, view) : nullptr;
		const DirectionalDrawFrame native{nativeView && anim->frameCount > 0 ?
			WAX_FramePtr(original, nativeView, std::min(frame, anim->frameCount - 1)) : nullptr, original};
		const auto select = [&](const DrawAnimations& looks, bool visual = false) -> DirectionalDrawFrame
		{
			const auto found = looks.find(visual ? frameKey(object.coopVisualAnimation, object.coopVisualFrame) :
				frameKey(animation, frame));
			if (found != looks.end())
			{
				const auto& selected = found->second[view];
				if (selected.frame && (!gpu || WAX_CellPtr(selected.base, selected.frame)->textureId >= 0))
				{
					auto* frame = selected.frame;
					if (visual && object.sector && object.coopVisualAnimation >= COOP_VISUAL_CROUCH_IDLE &&
						object.coopVisualAnimation <= COOP_VISUAL_CROUCH_SHOT)
					{
						fixed16_16 floor, ceiling;
						sector_getObjFloorAndCeilHeight(object.sector, object.posWS.y, &floor, &ceiling);
						const fixed16_16 height = frame->heightWS - frame->offsetY;
						if (height > object.posWS.y - ceiling)
						{
							auto* cell = static_cast<CellHeader*>(selected.base);
							frame = frame->flip ? &cell->fitMirrored : &cell->fit;
						}
					}
					return {frame, selected.base, visual};
				}
			}
			return {};
		};
		const bool useHd = gpu && s_remaster && TFE_Settings::getEnhancementsSettings()->enableHdSprites &&
			TFE_Settings::getGraphicsSettings()->colorMode == COLORMODE_TRUE_COLOR;
		if (object.flags & OBJ_FLAG_COOP_AVATAR)
		{
			const bool rebel = (object.flags & OBJ_FLAG_COOP_REBEL) != 0;
			const bool jan = (object.flags & OBJ_FLAG_COOP_JAN) != 0;
			const u8 color = (object.flags & OBJ_FLAG_COOP_UNIFORM_MASK) >> OBJ_FLAG_COOP_UNIFORM_SHIFT;
			const auto& classic = jan ? s_preparedJan : s_preparedAvatars[rebel];
			const size_t family = jan ? 2 : int(rebel);
			const auto& hd = s_preparedHdAvatars[family];
			const auto* uniform = color > 0 && color < CoopUniformColorCount ?
				&(jan ? s_preparedJanUniforms[color - 1] : s_preparedUniforms[color - 1][rebel]) : nullptr;
			const auto* hdUniform = uniform ? &s_preparedHdUniforms[color - 1][family] : nullptr;
			const bool hdAvailable = useHd && (!uniform || !s_hdUniformMasks.empty());
			if (object.coopVisualAnimation)
			{
				const bool lowPose = object.coopVisualAnimation >= COOP_VISUAL_CROUCH_IDLE &&
					object.coopVisualAnimation <= COOP_VISUAL_CROUCH_SHOT;
				if (useHd && hdUniform)
					if (const auto selected = select(*hdUniform, true); selected.frame)
						return selected;
				// A missing HD tint within the checked pack keeps the authored
				// HD pose. Older installations retain their Classic uniforms.
				if (hdAvailable || (useHd && lowPose))
					if (const auto selected = select(hd, true); selected.frame)
						return selected;
				if (uniform)
					if (const auto selected = select(*uniform, true); selected.frame)
						return selected;

				// A legacy tinted standing cel cannot represent a crouch. If
				// this pose has no reviewed tint, keep the authored low pose.
				if (!uniform || lowPose)
				{
					if (const auto selected = select(classic, true); selected.frame)
						return selected;
				}
			}
			if (hdAvailable)
			{
				if (hdUniform)
					if (const auto selected = select(*hdUniform); selected.frame)
						return selected;
				if (const auto selected = select(hd); selected.frame)
					return selected;
			}
			if (uniform)
				if (const auto selected = select(*uniform); selected.frame)
					return selected;
			// Native Imperial art cannot stand in for these character identities.
			if (const auto selected = select(classic); selected.frame || jan)
				return selected;
		}

		const auto classicActor = s_preparedActors.find(original);
		const auto hdActor = s_preparedHdActors.find(original);
		if (classicActor == s_preparedActors.end() && hdActor == s_preparedHdActors.end())
			return native;
		const bool nativeActor = (object.entityFlags & (ETFLAG_AI_ACTOR | ETFLAG_CORPSE)) == ETFLAG_AI_ACTOR;
		if (!nativeActor && !(object.flags & OBJ_FLAG_COOP_NATIVE_AVATAR) && !TFE_DarkForces::coopReplicaIsDirectionalActor(&object))
			return native;
		if ((object.flags & OBJ_FLAG_COOP_NATIVE_AVATAR) && object.coopVisualAnimation)
		{
			if (useHd && hdActor != s_preparedHdActors.end())
				if (const auto selected = select(hdActor->second, true); selected.frame)
					return selected;
			if (classicActor != s_preparedActors.end())
				if (const auto selected = select(classicActor->second, true); selected.frame)
					return selected;
		}
		if (useHd)
		{
			if (hdActor != s_preparedHdActors.end())
				if (const auto selected = select(hdActor->second); selected.frame)
					return selected;
			if (native.frame && WAX_CellPtr(original, native.frame) && getHdWaxData(original))
				return native;
		}
		if (classicActor != s_preparedActors.end())
			if (const auto selected = select(classicActor->second); selected.frame)
				return selected;
		return native;
	}
}
