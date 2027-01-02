#if defined(WITH_ANGELSCRIPT)

#include "LevelScriptStateSession.h"
#include "Legacy/AnimationTables.h"
#include "Legacy/Animations.h"
#include "Legacy/Layers.h"
#include "Legacy/Objects.h"
#include "Legacy/Palette.h"
#include "Legacy/Player.h"

#include "../ContentResolver.h"
#include "../LevelHandler.h"
#include "../StateArchive.h"
#include "../WeaponDefinition.h"
#include "../Actors/ActorStateArchive.h"
#include "../Actors/Player.h"
#include "../Formats/LevelFile.h"
#include "../Rendering/PlayerViewport.h"
#include "../Tiles/TileMap.h"

#include <IO/MemoryStream.h>

#include <algorithm>
#include <utility>

using namespace Death::IO;

namespace Jazz2::Scripting
{
	namespace
	{
		constexpr std::int32_t LayerTextureBytes = Formats::LayerPropertiesChunk::TextureSize * Formats::LayerPropertiesChunk::TextureSize;
		constexpr std::int32_t TilePixelCount = Tiles::TileSet::DefaultTileSize * Tiles::TileSet::DefaultTileSize;
		constexpr std::int32_t CharacterCount = std::int32_t(PlayerType::Bird2) - std::int32_t(PlayerType::Jazz) + 1;

		struct ParticleEntry {
			std::uint32_t Index;
			float X;
			float Y;
			float SpeedX;
			float SpeedY;
			float Scale;
			std::uint8_t Type;
			bool Active;
			bool Weather;
			std::uint8_t Raw[10];
			std::uint16_t Age;
			std::uint32_t SnowFrameBase;
		};

		// A layer a script touched, its proxy and, for a layer of a script, its size and tiles
		struct LayerEntry {
			std::int32_t Index;
			bool IsScriptLayer;
			bool Visible;
			bool HasTexture;
			Tiles::LayerDescription Description;
			Vector2i Size;
			SmallVector<std::pair<std::uint32_t, Tiles::LayerTile>, 0> Tiles;
			ArrayView<const std::uint8_t> Texture;
			// The proxy it's written from, a read one is checked on a scratch proxy and read again into its own once it's applied
			Legacy::jjLAYER* Proxy;
			ArrayView<const std::uint8_t> ProxyData;
		};

		struct LayersState {
			// Layers of the level without those of scripts, -1 without a tile map
			std::int32_t LevelLayerCount;
			bool UseLayer8Speeds;
			SmallVector<LayerEntry, 0> Entries;
			SmallVector<bool, 0> OutOfOrder;
		};

		// The tiles scripts changed in a layer of the level, by their index in the layer, packed as TileMap::GetTile() returns them
		struct LayerTileGroup {
			std::int32_t Layer;
			SmallVector<std::pair<std::uint32_t, std::uint16_t>, 0> Tiles;
		};

		struct AnimatedTileEntry {
			std::int32_t Index;
			Tiles::AnimatedTile Tile;
		};

		struct TileImageEntry {
			std::int32_t TileId;
			bool TrueColor;
			ArrayView<const std::uint8_t> Pixels;
		};

		// What the tables of the animations had, the sets of the original in the order they got their places
		struct AnimationLayoutState {
			std::uint32_t AnimationCount;
			std::uint32_t FrameCount;
			SmallVector<Legacy::AnimationTables::SetPlacement, 0> Placements;
		};

		// The entries of the tables of the animations scripts changed after onLevelLoad()
		struct AnimationEntriesState {
			SmallVector<Legacy::AnimationTables::SetState, 0> Sets;
			SmallVector<Legacy::AnimationTables::AnimationState, 0> Animations;
			SmallVector<Legacy::AnimationTables::FrameState, 0> Frames;
		};

		// Where a script fixed the camera of a player (`jjPLAYER::cameraFreeze()`), on each axis
		struct CameraEntry {
			std::uint8_t PlayerIndex;
			bool FixedX, FixedY;
			Vector2f Center;
		};

		void PersistCameras(StateArchive& ar, SmallVectorImpl<CameraEntry>& cameras)
		{
			std::uint32_t count = std::uint32_t(cameras.size());
			ar.Count(count, 10);
			if (ar.IsLoading()) {
				cameras.resize(count);
			}
			for (CameraEntry& camera : cameras) {
				ar.Value(camera.PlayerIndex);
				ar.Flags8(camera.FixedX, camera.FixedY);
				ar.ValueAsLE(camera.Center.X);
				ar.ValueAsLE(camera.Center.Y);
			}
		}

		// The settings of the level scripts change while it's played, and once, so nothing else would set them again
		struct SettingsState {
			std::int32_t WaterInteraction, WaterLighting, WaterLayer, Echo, NextDifficulty, EnforcedLighting;
			float WaterChangeSpeed;
			Vector3f WaterColorTop, WaterColorBottom;
			bool WarpsTransmuteCoins, DelayGeneratedCrateOrigins, PlayersStickToSlopes, SugarRushAllowed;
			SmallVector<std::pair<std::uint32_t, String>, 0> HelpStrings;
		};

		void PersistSettings(StateArchive& ar, SettingsState& settings)
		{
			for (std::int32_t* value : { &settings.WaterInteraction, &settings.WaterLighting, &settings.WaterLayer, &settings.Echo,
				&settings.NextDifficulty, &settings.EnforcedLighting }) {
				ar.VariableInt32(*value);
			}
			ar.ValueAsLE(settings.WaterChangeSpeed);
			for (Vector3f* color : { &settings.WaterColorTop, &settings.WaterColorBottom }) {
				ar.ValueAsLE(color->X);
				ar.ValueAsLE(color->Y);
				ar.ValueAsLE(color->Z);
			}
			ar.Flags8(settings.WarpsTransmuteCoins, settings.DelayGeneratedCrateOrigins, settings.PlayersStickToSlopes, settings.SugarRushAllowed);
			std::uint32_t count = std::uint32_t(settings.HelpStrings.size());
			ar.Count(count, 2);
			if (ar.IsLoading()) {
				settings.HelpStrings.resize(count);
			}
			for (auto& [index, text] : settings.HelpStrings) {
				ar.VariableUint32(index);
				std::uint32_t size = std::uint32_t(text.size());
				ar.Count(size);
				if (ar.IsLoading()) {
					text = String(NoInit, size);
				}
				ar.Bytes(text.data(), size);
			}
		}

		// A mapping of the colors of sprites (`jjSpriteModeSetMapping()`), a byte for each index and with a palette 3 for each color
		struct SpriteMappingEntry {
			std::uint8_t Index;
			bool HasPalette;
			std::uint8_t Indices[256];
			std::uint8_t Colors[256 * 3];
		};

		void PersistSpriteMappings(StateArchive& ar, SmallVectorImpl<SpriteMappingEntry>& mappings)
		{
			std::uint32_t count = std::uint32_t(mappings.size());
			ar.Count(count, 2 + sizeof(SpriteMappingEntry::Indices));
			if (ar.IsLoading()) {
				mappings.resize(count);
			}
			for (SpriteMappingEntry& mapping : mappings) {
				ar.Value(mapping.Index);
				ar.Bool(mapping.HasPalette);
				ar.Bytes(mapping.Indices, sizeof(mapping.Indices));
				if (mapping.HasPalette) {
					ar.Bytes(mapping.Colors, sizeof(mapping.Colors));
				}
			}
		}

		struct TileMaskEntry {
			std::int32_t TileId;
			// A bit for each pixel, row after row, the lowest bit first
			std::uint8_t Bits[TilePixelCount / 8];
		};

		// A block of bytes with its size, read as a view of the data of the section
		void PersistBlock(StateArchive& ar, ArrayView<const std::uint8_t>& block, const std::uint8_t* data)
		{
			std::uint32_t size = std::uint32_t(block.size());
			ar.Count(size);
			Stream& stream = ar.GetStream();
			if (ar.IsSaving()) {
				if (size > 0) {
					stream.Write(block.data(), size);
				}
			} else {
				block = arrayView(data + stream.GetPosition(), size);
				stream.Seek(size, SeekOrigin::Current);
			}
		}

		void PersistTicks(StateArchive& ar, float& gameFrames, std::int32_t& nextTick)
		{
			ar.ValueAsLE(gameFrames);
			ar.VariableInt32(nextTick);
		}

		void PersistDarkness(StateArchive& ar, Vector3f& color)
		{
			ar.ValueAsLE(color.X);
			ar.ValueAsLE(color.Y);
			ar.ValueAsLE(color.Z);
		}

		void PersistWeaponOptions(StateArchive& ar, SmallVectorImpl<WeaponOptions>& weapons)
		{
			std::uint8_t count = std::uint8_t(weapons.size());
			ar.Value(count);
			if (count > std::uint8_t(WeaponType::Count)) {
				ar.SetError();
				return;
			}
			if (ar.IsLoading()) {
				weapons.resize(count);
			}
			for (WeaponOptions& o : weapons) {
				ar.VariableInt32(o.Multiplier);
				ar.VariableInt32(o.Maximum);
				ar.VariableInt32(o.GemsLost);
				ar.VariableInt32(o.GemsLostPowerup);
				ar.Value<std::uint8_t>(o.Spread);
				ar.Value<std::uint8_t>(o.Style);
				ar.Flags8(o.Infinite, o.Replenishes, o.ReplacedByShield, o.ReplacedByBubbles, o.ComesFromGunCrates, o.GradualAim, o.DefaultSample, o.Allowed);
				ar.Flags8(o.AllowedPowerup, o.ComesFromBirds, o.ComesFromBirdsPowerup);
			}
		}

		void PersistCharacters(StateArchive& ar, SmallVectorImpl<Legacy::jjCHARACTER>& characters)
		{
			std::uint8_t count = std::uint8_t(characters.size());
			ar.Value(count);
			if (count > CharacterCount) {
				ar.SetError();
				return;
			}
			if (ar.IsLoading()) {
				characters.resize(count);
			}
			for (Legacy::jjCHARACTER& c : characters) {
				ar.VariableInt32(c.airJump);
				ar.VariableInt32(c.groundJump);
				ar.VariableInt32(c.doubleJumpCountMax);
				ar.ValueAsLE(c.doubleJumpXSpeed);
				ar.ValueAsLE(c.doubleJumpYSpeed);
				ar.VariableInt32(c.helicopterDurationMax);
				ar.ValueAsLE(c.helicopterXSpeed);
				ar.ValueAsLE(c.helicopterYSpeed);
				ar.Flags8(c.canHurt, c.canRun, c.morphBoxCycle);
			}
		}

		void PersistParticles(StateArchive& ar, SmallVectorImpl<ParticleEntry>& particles)
		{
			std::uint32_t count = std::uint32_t(particles.size());
			ar.Count(count, 39);
			if (ar.IsLoading()) {
				particles.resize(count);
			}
			for (ParticleEntry& p : particles) {
				ar.VariableUint32(p.Index);
				for (float* value : { &p.X, &p.Y, &p.SpeedX, &p.SpeedY, &p.Scale }) {
					ar.ValueAsLE(*value);
				}
				ar.Value(p.Type);
				ar.Flags8(p.Active, p.Weather);
#if defined(DEATH_TARGET_BIG_ENDIAN)
				// The 16-bit field of a type is little-endian too
				std::size_t frameBase = (p.Type == Legacy::particleRAIN ? 1 : (p.Type == Legacy::particleSNOW ? 3 : (p.Type == Legacy::particleLEAF ? 4 : 0)));
				if (frameBase != 0 && ar.IsSaving()) {
					std::swap(p.Raw[frameBase], p.Raw[frameBase + 1]);
				}
				ar.Bytes(p.Raw, sizeof(p.Raw));
				if (frameBase != 0 && ar.IsLoading()) {
					std::swap(p.Raw[frameBase], p.Raw[frameBase + 1]);
				}
#else
				ar.Bytes(p.Raw, sizeof(p.Raw));
#endif
				ar.ValueAsLE(p.Age);
				ar.ValueAsLE(p.SnowFrameBase);
			}
		}

		void PersistLayerDescription(StateArchive& ar, Tiles::LayerDescription& d)
		{
			ar.ValueAsLE(d.Depth);
			for (float* value : { &d.SpeedX, &d.SpeedY, &d.AutoSpeedX, &d.AutoSpeedY, &d.OffsetX, &d.OffsetY, &d.Color.X, &d.Color.Y, &d.Color.Z,
				&d.Color.W, &d.TextureFadePosition.X, &d.TextureFadePosition.Y, &d.TextureInnerSpeed.X, &d.TextureInnerSpeed.Y,
				&d.TextureInnerAutoSpeed.X, &d.TextureInnerAutoSpeed.Y }) {
				ar.ValueAsLE(*value);
			}
			ar.Flags8(d.RepeatX, d.RepeatY, d.UseInherentOffset);
			ar.Value<std::uint8_t>(d.SpeedModelX);
			ar.Value<std::uint8_t>(d.SpeedModelY);
			ar.Value<std::uint8_t>(d.RendererType);
			ar.Value(d.TextureFade);
			ar.Value(d.TextureFlags);
			ar.Value(d.TextureMapping);
			ar.Value<std::uint8_t>(d.Blend);
			ar.Value(d.BlendParam);
		}

		void PersistLayerTile(StateArchive& ar, Tiles::LayerTile& tile)
		{
			ar.ValueAsLE(tile.TileID);
			ar.ValueAsLE(tile.TileParams);
			ar.ValueAsLE(tile.DestructAnimation);
			ar.ValueAsLE(tile.DestructFrameIndex);
			ar.Value<std::uint8_t>(tile.Flags);
			ar.Value(tile.Alpha);
			ar.Value<std::uint8_t>(tile.HasSuspendType);
			ar.Value<std::uint8_t>(tile.DestructType);
		}

		void PersistLayerTiles(StateArchive& ar, SmallVectorImpl<LayerTileGroup>& groups)
		{
			std::uint32_t count = std::uint32_t(groups.size());
			ar.Count(count, 2);
			if (ar.IsLoading()) {
				groups.resize(count);
			}
			for (LayerTileGroup& group : groups) {
				ar.VariableInt32(group.Layer);
				std::uint32_t tileCount = std::uint32_t(group.Tiles.size());
				ar.Count(tileCount, 3);
				if (ar.IsLoading()) {
					group.Tiles.resize(tileCount);
				}
				// By the distance from the previous one, they're in order
				std::uint32_t previous = 0;
				for (auto& [index, value] : group.Tiles) {
					std::uint32_t delta = index - previous;
					ar.VariableUint32(delta);
					index = previous + delta;
					previous = index;
					ar.ValueAsLE(value);
				}
			}
		}

		void PersistAnimatedTiles(StateArchive& ar, SmallVectorImpl<AnimatedTileEntry>& animatedTiles)
		{
			std::uint32_t count = std::uint32_t(animatedTiles.size());
			ar.Count(count, 10);
			if (ar.IsLoading()) {
				animatedTiles.resize(count);
			}
			for (AnimatedTileEntry& entry : animatedTiles) {
				Tiles::AnimatedTile& tile = entry.Tile;
				ar.VariableInt32(entry.Index);
				ar.ValueAsLE(tile.FrameDuration);
				ar.VariableInt32(tile.Delay);
				ar.VariableInt32(tile.DelayJitter);
				ar.VariableInt32(tile.PingPongDelay);
				ar.Bool(tile.IsPingPong);
				std::uint32_t frameCount = std::uint32_t(tile.Tiles.size());
				ar.Count(frameCount, 3);
				if (ar.IsLoading()) {
					tile.Tiles.resize(frameCount);
				}
				for (Tiles::AnimatedTileFrame& frame : tile.Tiles) {
					ar.ValueAsLE(frame.TileID);
					ar.Value<std::uint8_t>(frame.Flags);
				}
			}
		}

		void PersistTileTypes(StateArchive& ar, SmallVectorImpl<std::pair<std::int32_t, std::uint8_t>>& tileTypes)
		{
			std::uint32_t count = std::uint32_t(tileTypes.size());
			ar.Count(count, 2);
			if (ar.IsLoading()) {
				tileTypes.resize(count);
			}
			for (auto& [tileId, type] : tileTypes) {
				ar.VariableInt32(tileId);
				ar.Value(type);
			}
		}

		void PersistAnimationLayout(StateArchive& ar, AnimationLayoutState& layout)
		{
			ar.VariableUint32(layout.AnimationCount);
			ar.VariableUint32(layout.FrameCount);
			std::uint32_t count = std::uint32_t(layout.Placements.size());
			ar.Count(count, 3);
			if (ar.IsLoading()) {
				layout.Placements.resize(count);
			}
			for (Legacy::AnimationTables::SetPlacement& placement : layout.Placements) {
				ar.VariableUint32(placement.SetID);
				ar.VariableUint32(placement.FirstAnim);
				ar.VariableUint32(placement.FirstFrame);
				if (placement.SetID >= Legacy::AnimationTables::SetCount || placement.FirstAnim >= Legacy::AnimationTables::MaxAnimations ||
					placement.FirstFrame >= Legacy::AnimationTables::MaxFrames) {
					ar.SetError();
				}
			}
			if (layout.AnimationCount > Legacy::AnimationTables::MaxAnimations || layout.FrameCount > Legacy::AnimationTables::MaxFrames) {
				ar.SetError();
			}
		}

		void PersistAnimationEntries(StateArchive& ar, AnimationEntriesState& entries, const std::uint8_t* data)
		{
			using Tables = Legacy::AnimationTables;

			std::uint32_t setCount = std::uint32_t(entries.Sets.size());
			ar.Count(setCount, 2);
			if (ar.IsLoading()) {
				entries.Sets.resize(setCount);
			}
			for (Tables::SetState& set : entries.Sets) {
				ar.VariableUint32(set.SetID);
				ar.VariableUint32(set.FirstAnim);
				if (set.SetID >= Tables::SetCount || set.FirstAnim >= Tables::MaxAnimations) {
					ar.SetError();
					return;
				}
			}

			std::uint32_t animCount = std::uint32_t(entries.Animations.size());
			ar.Count(animCount, 6);
			if (ar.IsLoading()) {
				entries.Animations.resize(animCount);
			}
			for (Tables::AnimationState& anim : entries.Animations) {
				ar.VariableUint32(anim.Index);
				ar.ValueAsLE(anim.FrameCount);
				ar.ValueAsLE(anim.Fps);
				ar.VariableUint32(anim.FirstFrame);
				if (anim.Index >= Tables::MaxAnimations || anim.FirstFrame >= Tables::MaxFrames) {
					ar.SetError();
					return;
				}
			}

			std::uint32_t frameCount = std::uint32_t(entries.Frames.size());
			ar.Count(frameCount, 21);
			if (ar.IsLoading()) {
				entries.Frames.resize(frameCount);
			}
			for (Tables::FrameState& frame : entries.Frames) {
				ar.VariableUint32(frame.Index);
				ar.VariableUint32(frame.Owner);
				ar.ValueAsLE(frame.Width);
				ar.ValueAsLE(frame.Height);
				for (std::int16_t& spot : frame.Spots) {
					ar.ValueAsLE(spot);
				}
				ar.Bool(frame.Transparent);
				PersistBlock(ar, frame.Pixels, data);
				PersistBlock(ar, frame.Colors, data);
				const std::size_t pixelCount = std::size_t(frame.Width) * frame.Height;
				if (frame.Index >= Tables::MaxFrames || (!frame.Pixels.empty() && frame.Pixels.size() != pixelCount) ||
					(!frame.Colors.empty() && frame.Colors.size() != pixelCount * 4)) {
					ar.SetError();
					return;
				}
			}
		}

		void PersistTileMasks(StateArchive& ar, SmallVectorImpl<TileMaskEntry>& masks)
		{
			std::uint32_t count = std::uint32_t(masks.size());
			ar.Count(count, 1 + sizeof(TileMaskEntry::Bits));
			if (ar.IsLoading()) {
				masks.resize(count);
			}
			for (TileMaskEntry& mask : masks) {
				ar.VariableInt32(mask.TileId);
				ar.Bytes(mask.Bits, sizeof(mask.Bits));
			}
		}

		void PersistTileImages(StateArchive& ar, SmallVectorImpl<TileImageEntry>& images, const std::uint8_t* data)
		{
			std::uint32_t count = std::uint32_t(images.size());
			ar.Count(count, 3 + TilePixelCount);
			if (ar.IsLoading()) {
				images.resize(count);
			}
			for (TileImageEntry& image : images) {
				ar.VariableInt32(image.TileId);
				ar.Bool(image.TrueColor);
				PersistBlock(ar, image.Pixels, data);
				if (image.Pixels.size() != std::size_t(image.TrueColor ? TilePixelCount * 4 : TilePixelCount)) {
					ar.SetError();
				}
			}
		}
	}

	struct LevelScriptLoader::StateSession::Sections
	{
		struct EventWriteEntry {
			std::int32_t Position;
			EventWrite Write;
		};

		struct WrittenEventEntry {
			std::int32_t Position;
			WrittenEvent Written;
		};

		Sections(asIScriptModule* module, IScriptStateMapper* mapper);

		bool Has(Section section) const;
		void Add(Section section);

		static void PersistScriptLoads(StateArchive& ar, SmallVectorImpl<ScriptLoad>& loads);
		static void PersistEventWrites(StateArchive& ar, SmallVectorImpl<EventWriteEntry>& writes);
		static void PersistWrittenEvents(StateArchive& ar, SmallVectorImpl<WrittenEventEntry>& events);
		static void PersistLayers(StateArchive& ar, LayersState& layers, Legacy::jjLAYER* scratch, const std::uint8_t* data);

		// The sections that were read, a bit for each
		std::uint32_t Present;
		float GameFrames;
		std::int32_t NextTick;
		SmallVector<ScriptLoad, 0> ScriptLoads;
		SmallVector<EventWriteEntry, 0> EventWrites;
		SmallVector<WrittenEventEntry, 0> WrittenEvents;
		Vector3f Darkness;
		std::uint8_t EnabledCallbacks[32];
		SmallVector<WeaponOptions, 0> Weapons;
		SmallVector<Legacy::jjCHARACTER, 0> Characters;
		bool BossAreaActivated;
		bool VerticalSplitscreen;
		SmallVector<ParticleEntry, 0> Particles;
		LayersState Layers;
		SmallVector<LayerTileGroup, 0> LayerTiles;
		SmallVector<AnimatedTileEntry, 0> AnimatedTiles;
		SmallVector<std::pair<std::int32_t, std::uint8_t>, 0> TileTypes;
		SmallVector<TileImageEntry, 0> TileImages;
		SmallVector<TileMaskEntry, 0> TileMasks;
		SmallVector<CameraEntry, 0> Cameras;
		SettingsState Settings;
		SmallVector<SpriteMappingEntry, 0> SpriteMappings;
		AnimationLayoutState AnimationLayout;
		AnimationEntriesState AnimationEntries;
		ScriptStateRestorer Globals;
	};

	LevelScriptLoader::StateSession::Sections::Sections(asIScriptModule* module, IScriptStateMapper* mapper)
		: Present(0), GameFrames(0.0f), NextTick(0), EnabledCallbacks{}, BossAreaActivated(false), VerticalSplitscreen(false), Layers{}, Settings{}, AnimationLayout{}, AnimationEntries{}, Globals(module, mapper)
	{
	}

	bool LevelScriptLoader::StateSession::Sections::Has(Section section) const
	{
		return ((Present >> std::uint32_t(section)) & 1) != 0;
	}

	void LevelScriptLoader::StateSession::Sections::Add(Section section)
	{
		Present |= (std::uint32_t(1) << std::uint32_t(section));
	}

	void LevelScriptLoader::StateSession::Sections::PersistScriptLoads(StateArchive& ar, SmallVectorImpl<ScriptLoad>& loads)
	{
		std::uint32_t count = std::uint32_t(loads.size());
		ar.Count(count, 9);
		if (ar.IsLoading()) {
			loads.resize(count);
		}
		for (ScriptLoad& load : loads) {
			ar.Value<std::uint8_t>(load.Kind);
			for (std::int32_t& param : load.Params) {
				ar.VariableInt32(param);
			}
			ar.VariableUint32(load.AnimsBefore);
			ar.VariableUint32(load.FramesBefore);
			if (load.AnimsBefore > Legacy::AnimationTables::MaxAnimations || load.FramesBefore > Legacy::AnimationTables::MaxFrames) {
				ar.SetError();
			}
			std::uint32_t nameLength = std::uint32_t(load.Name.size());
			ar.Count(nameLength);
			if (ar.IsLoading()) {
				load.Name = String(NoInit, nameLength);
			}
			ar.Bytes(load.Name.data(), nameLength);
			std::uint32_t dataSize = std::uint32_t(load.Data.size());
			ar.Count(dataSize);
			if (ar.IsLoading()) {
				load.Data.resize_for_overwrite(dataSize);
			}
			ar.Bytes(load.Data.data(), dataSize);
			if (load.Kind > ScriptLoadKind::TrueColorTiles) {
				ar.SetError();
			}
			if (ar.HasError()) {
				break;
			}
		}
	}

	void LevelScriptLoader::StateSession::Sections::PersistEventWrites(StateArchive& ar, SmallVectorImpl<EventWriteEntry>& writes)
	{
		std::uint32_t count = std::uint32_t(writes.size());
		ar.Count(count, 5 + sizeof(EventWrite::Params));
		if (ar.IsLoading()) {
			writes.resize(count);
		}
		for (EventWriteEntry& entry : writes) {
			ar.VariableInt32(entry.Position);
			ar.ValueAsLE<std::uint16_t>(entry.Write.Type);
			ar.VariableUint32(entry.Write.Flags);
			ar.Bytes(entry.Write.Params, sizeof(entry.Write.Params));
			ar.Bool(entry.Write.IsInCheckpoint);
			if (ar.IsLoading()) {
				entry.Write.IsActive = false;
			}
		}
	}

	void LevelScriptLoader::StateSession::Sections::PersistWrittenEvents(StateArchive& ar, SmallVectorImpl<WrittenEventEntry>& events)
	{
		std::uint32_t count = std::uint32_t(events.size());
		ar.Count(count, 7 + sizeof(WrittenEvent::Params));
		if (ar.IsLoading()) {
			events.resize(count);
		}
		for (WrittenEventEntry& entry : events) {
			ar.VariableInt32(entry.Position);
			ar.ValueAsLE(entry.Written.Word);
			ar.ValueAsLE<std::uint16_t>(entry.Written.Type);
			ar.Bytes(entry.Written.Params, sizeof(entry.Written.Params));
		}
	}

	void LevelScriptLoader::StateSession::Sections::PersistLayers(StateArchive& ar, LayersState& layers, Legacy::jjLAYER* scratch, const std::uint8_t* data)
	{
		ar.VariableInt32(layers.LevelLayerCount);
		ar.Bool(layers.UseLayer8Speeds);
		std::uint32_t count = std::uint32_t(layers.Entries.size());
		ar.Count(count, 64);
		if (ar.IsLoading()) {
			layers.Entries.resize(count);
		}
		for (LayerEntry& e : layers.Entries) {
			ar.VariableInt32(e.Index);
			ar.Flags8(e.IsScriptLayer, e.Visible, e.HasTexture);
			PersistLayerDescription(ar, e.Description);
			if (e.IsScriptLayer) {
				ar.VariableInt32(e.Size.X);
				ar.VariableInt32(e.Size.Y);
				// As many as a layer of a script can have, see TileMap::AddLayer()
				if (e.Size.X < 1 || e.Size.Y < 1 || e.Size.X > INT16_MAX || e.Size.Y > INT16_MAX) {
					ar.SetError();
					return;
				}
				std::uint32_t tileCount = std::uint32_t(e.Tiles.size());
				ar.Count(tileCount, 13);
				if (ar.IsLoading()) {
					e.Tiles.resize(tileCount);
				}
				const std::uint64_t layoutSize = std::uint64_t(e.Size.X) * std::uint64_t(e.Size.Y);
				for (auto& [index, tile] : e.Tiles) {
					ar.VariableUint32(index);
					PersistLayerTile(ar, tile);
					if (index >= layoutSize) {
						ar.SetError();
					}
				}
			}
			if (e.HasTexture) {
				PersistBlock(ar, e.Texture, data);
				if (!e.Texture.empty() && e.Texture.size() != std::size_t(LayerTextureBytes)) {
					ar.SetError();
				}
			}
			std::int64_t proxyStart = ar.GetStream().GetPosition();
			PersistLayerProxy(ar, ar.IsLoading() ? *scratch : *e.Proxy);
			if (ar.IsLoading()) {
				e.ProxyData = arrayView(data + proxyStart, std::size_t(ar.GetStream().GetPosition() - proxyStart));
			}
			if (ar.HasError()) {
				return;
			}
		}
		std::uint32_t orderCount = std::uint32_t(layers.OutOfOrder.size());
		ar.Count(orderCount);
		if (ar.IsLoading()) {
			layers.OutOfOrder.resize(orderCount);
		}
		for (bool& outOfOrder : layers.OutOfOrder) {
			ar.Bool(outOfOrder);
		}
	}

	void LevelScriptLoader::StateSession::PersistLayerProxy(StateArchive& ar, Legacy::jjLAYER& p)
	{
		for (float* value : { &p.xSpeed, &p.ySpeed, &p.xAutoSpeed, &p.yAutoSpeed, &p.xOffset, &p.yOffset, &p.xInnerSpeed, &p.yInnerSpeed,
			&p.xInnerAutoSpeed, &p.yInnerAutoSpeed, &p._syncedOffsetX, &p._syncedOffsetY, &p._offsetDeltaX, &p._offsetDeltaY }) {
			ar.ValueAsLE(*value);
		}
		for (std::int32_t* value : { &p.rotationAngle, &p.rotationRadiusMultiplier, &p.SpeedModeX, &p.SpeedModeY, &p._textureStyle, &p._texture,
			&p._textureSurface }) {
			ar.VariableInt32(*value);
		}
		ar.Flags8(p.tileHeight, p.tileWidth, p.limitVisibleRegion, p.hasTileMap, p.hasTiles, p._hasSpriteMode, p._textureStars);
		ar.VariableUint32(p._spriteMode);
		ar.Value(p._spriteParam);
		ar.Bytes(p._textureColor, sizeof(p._textureColor));
		for (Legacy::jjLAYER::TextureStyleParams* params : { &p.warpHorizon, &p.tunnel, &p.menu, &p.tileMenu, &p.wave, &p.cylinder, &p.reflection }) {
			ar.ValueAsLE(params->X);
			ar.ValueAsLE(params->Y);
			ar.Bool(params->Fade);
			ar.Value(params->TintColor);
		}
		bool hasCustomTexture = (p._customTexture != nullptr);
		ar.Bool(hasCustomTexture);
		if (ar.IsLoading()) {
			p._customTexture = (hasCustomTexture && !ar.HasError() ? std::make_unique<std::uint8_t[]>(LayerTextureBytes) : nullptr);
		}
		if (p._customTexture != nullptr) {
			ar.Bytes(p._customTexture.get(), LayerTextureBytes);
		}
	}

	std::int64_t LevelScriptLoader::StateSession::BeginSection(Stream& dest, Section section)
	{
		// The size is written once the section is
		dest.WriteValue<std::uint8_t>(std::uint8_t(section));
		std::int64_t sizePosition = dest.GetPosition();
		dest.WriteValueAsLE<std::uint32_t>(0);
		return sizePosition;
	}

	void LevelScriptLoader::StateSession::EndSection(Stream& dest, std::int64_t sizePosition)
	{
		std::int64_t end = dest.GetPosition();
		dest.Seek(sizePosition, SeekOrigin::Begin);
		dest.WriteValueAsLE<std::uint32_t>(std::uint32_t(end - sizePosition - std::int64_t(sizeof(std::uint32_t))));
		dest.Seek(end, SeekOrigin::Begin);
	}

	void LevelScriptLoader::StateSession::Save(Stream& dest, const Actors::ActorStateContext& context)
	{
		WriteSections(dest);

		// The objects the level keeps by their kind are referred to by their indices among the stored objects
		const auto& slots = _loader._objectSlots;
		_savedActorIndices.resize_for_overwrite(slots.size());
		for (std::size_t i = 0; i < slots.size(); i++) {
			std::shared_ptr<Actors::ActorBase> actor = slots[i].Actor.lock();
			_savedActorIndices[i] = (actor != nullptr ? context.IndexOf(actor.get()) : -1);
		}
		std::int64_t sizePosition = BeginSection(dest, Section::Globals);
		ScriptStateSerializer::Save(_loader.GetMainModule(), this, dest);
		EndSection(dest, sizePosition);

		dest.WriteValue<std::uint8_t>(std::uint8_t(Section::End));
	}

	bool LevelScriptLoader::StateSession::Restore(ArrayView<const std::uint8_t> state, ArrayView<const std::weak_ptr<Actors::ActorBase>> restoredActors)
	{
		_restoredActors = restoredActors;
		Sections sections(_loader.GetMainModule(), this);

		// Every section is read before anything is restored
		MemoryStream src(state.data(), std::int64_t(state.size()));
		bool complete = false;
		while (src.GetPosition() < src.GetSize()) {
			Section section = Section(src.ReadValue<std::uint8_t>());
			if (section == Section::End) {
				complete = true;
				break;
			}
			if (src.GetSize() - src.GetPosition() < std::int64_t(sizeof(std::uint32_t))) {
				break;
			}
			std::uint32_t size = src.ReadValueAsLE<std::uint32_t>();
			std::int64_t offset = src.GetPosition();
			if (std::int64_t(size) > src.GetSize() - offset) {
				break;
			}
			src.Seek(size, SeekOrigin::Current);
			if (!ReadSection(section, arrayView(state.data() + offset, size), sections)) {
				break;
			}
		}
		if (!complete) {
			LOGW("The state of the script is damaged, it's not restored");
			return false;
		}
		if (sections.Has(Section::Globals) && sections.Globals.IsIncomplete()) {
			LOGW("The state of the script is not restored, objects of the script held objects of the level that weren't kept");
			return false;
		}

		ApplySections(sections);
		return true;
	}

	void LevelScriptLoader::StateSession::WriteSections(Stream& dest)
	{
		LevelScriptLoader& loader = _loader;
		LevelHandler* levelHandler = loader._levelHandler;
		Tiles::TileMap* tileMap = levelHandler->_tileMap.get();
		auto write = [&dest](Section section, auto&& persist) {
			std::int64_t sizePosition = BeginSection(dest, section);
			StateArchive ar(dest, false);
			persist(ar);
			EndSection(dest, sizePosition);
		};

		// jjGameTicks goes on from where it was, otherwise the first frame would run all the ticks since 0 at once
		loader.GetGameTick();
		float gameFrames = loader._lastElapsedFrames + loader._rolledBackFrames;
		std::int32_t nextTick = loader._onLevelUpdateLastFrame;
		write(Section::Ticks, [&](StateArchive& ar) { PersistTicks(ar, gameFrames, nextTick); });

		// What the script loaded after onLevelLoad(), the rest refers to it, and where the sets of the original are in the tables
		write(Section::ScriptLoads, [&](StateArchive& ar) { Sections::PersistScriptLoads(ar, loader._scriptLoads); });
		AnimationLayoutState animationLayout = {};
		if (const Legacy::AnimationTables* tables = loader._animTables.get()) {
			animationLayout.AnimationCount = tables->GetAnimationCount();
			animationLayout.FrameCount = tables->GetFrameCount();
			ArrayView<const Legacy::AnimationTables::SetPlacement> placements = tables->GetSetPlacements();
			animationLayout.Placements.assign(placements.begin(), placements.end());
		}
		write(Section::AnimationLayout, [&](StateArchive& ar) { PersistAnimationLayout(ar, animationLayout); });

		// What the script changed of the animations and their frames since, e.g. images saved into frames by `jjPIXELMAP`
		AnimationEntriesState animationEntries = {};
		if (Legacy::AnimationTables* tables = loader._animTables.get()) {
			tables->GetChangedEntries(animationEntries.Sets, animationEntries.Animations, animationEntries.Frames);
		}
		write(Section::AnimationEntries, [&](StateArchive& ar) { PersistAnimationEntries(ar, animationEntries, nullptr); });

		SmallVector<Sections::EventWriteEntry, 0> eventWrites;
		for (auto& [position, eventWrite] : loader._eventWrites) {
			eventWrites.push_back({ position, eventWrite });
		}
		write(Section::EventWrites, [&](StateArchive& ar) { Sections::PersistEventWrites(ar, eventWrites); });

		SmallVector<Sections::WrittenEventEntry, 0> writtenEvents;
		for (auto& [position, written] : loader._writtenEvents) {
			writtenEvents.push_back({ position, written });
		}
		write(Section::WrittenEvents, [&](StateArchive& ar) { Sections::PersistWrittenEvents(ar, writtenEvents); });

		// The color of the darkness, its intensity is kept with the players
		const Vector4f& ambientLight = levelHandler->_defaultAmbientLight;
		Vector3f darkness(ambientLight.X, ambientLight.Y, ambientLight.Z);
		write(Section::Darkness, [&](StateArchive& ar) { PersistDarkness(ar, darkness); });

		std::uint8_t enabledCallbacks[32] = {};
		for (std::int32_t i = 0; i < 256; i++) {
			if (loader._enabledCallbacks[i]) {
				enabledCallbacks[i >> 3] |= std::uint8_t(1 << (i & 7));
			}
		}
		write(Section::EnabledCallbacks, [&](StateArchive& ar) { ar.Bytes(enabledCallbacks, sizeof(enabledCallbacks)); });

		// The options of the weapons and the abilities of the characters, as jjWeapons and jjCharacters changed them
		SmallVector<WeaponOptions, 0> weapons;
		for (std::int32_t i = 0; i < std::int32_t(WeaponType::Count); i++) {
			const WeaponDefinition* definition = levelHandler->GetWritableWeaponDefinition(WeaponType(i));
			weapons.push_back(definition != nullptr ? definition->Options : WeaponOptions::MakeDefault(WeaponType(i)));
		}
		write(Section::WeaponOptions, [&](StateArchive& ar) { PersistWeaponOptions(ar, weapons); });

		SmallVector<Legacy::jjCHARACTER, 0> characters;
		for (std::int32_t i = 0; loader._characters != nullptr && i < CharacterCount; i++) {
			characters.push_back(loader._characters[i]);
		}
		write(Section::Characters, [&](StateArchive& ar) { PersistCharacters(ar, characters); });

		// A boss the script drives is fought already, and `jjVerticalSplitscreen` as the script set it
		bool bossAreaActivated = loader._bossAreaActivated;
		bool verticalSplitscreen = loader._verticalSplitscreen;
		write(Section::Flags, [&](StateArchive& ar) { ar.Flags8(bossAreaActivated, verticalSplitscreen); });

		SettingsState settings = {};
		settings.WaterInteraction = loader.waterInteraction;
		settings.WaterLighting = loader.waterLightMode;
		settings.WaterLayer = loader._waterLayer;
		settings.Echo = loader.levelEcho;
		settings.NextDifficulty = loader.DifficultyForNextLevel;
		settings.EnforcedLighting = loader.enforceAmbientLighting;
		settings.WaterChangeSpeed = levelHandler->_waterChangeSpeed;
		settings.WaterColorTop = levelHandler->_waterColorTop;
		settings.WaterColorBottom = levelHandler->_waterColorBottom;
		settings.WarpsTransmuteCoins = loader.warpsTransmuteCoins;
		settings.DelayGeneratedCrateOrigins = loader.delayGeneratedCrateOrigins;
		settings.PlayersStickToSlopes = loader.playersStickToSlopes;
		settings.SugarRushAllowed = loader.g_levelHasFood;
		for (auto& [index, text] : loader._helpStringWrites) {
			settings.HelpStrings.emplace_back(index, text);
		}
		write(Section::Settings, [&](StateArchive& ar) { PersistSettings(ar, settings); });

		SmallVector<SpriteMappingEntry, 0> spriteMappings;
		for (std::int32_t i = 0; loader._spriteModeMappings != nullptr && i < 256; i++) {
			const SpriteModeMapping& mapping = loader._spriteModeMappings[i];
			if (!mapping.Used) {
				continue;
			}
			SpriteMappingEntry& entry = spriteMappings.emplace_back();
			entry.Index = std::uint8_t(i);
			entry.HasPalette = mapping.HasPalette;
			std::memcpy(entry.Indices, mapping.Indices, sizeof(entry.Indices));
			for (std::int32_t j = 0; j < 256; j++) {
				entry.Colors[j * 3] = mapping.Colors[j].red;
				entry.Colors[j * 3 + 1] = mapping.Colors[j].green;
				entry.Colors[j * 3 + 2] = mapping.Colors[j].blue;
			}
		}
		write(Section::SpriteMappings, [&](StateArchive& ar) { PersistSpriteMappings(ar, spriteMappings); });

		// The particles in use, `jjParticles`
		SmallVector<ParticleEntry, 0> particles;
		for (std::int32_t i = 0; loader._particles != nullptr && i < MaxParticles; i++) {
			const Legacy::jjPARTICLE& p = loader._particles[i];
			if (p.particleType == Legacy::particleNONE) {
				continue;
			}
			ParticleEntry& entry = particles.emplace_back();
			entry.Index = std::uint32_t(i);
			entry.X = p.xPos;
			entry.Y = p.yPos;
			entry.SpeedX = p.xSpeed;
			entry.SpeedY = p.ySpeed;
			entry.Scale = p._scale;
			entry.Type = p.particleType;
			entry.Active = p.active;
			entry.Weather = p._weather;
			std::memcpy(entry.Raw, p.GENERIC.raw, sizeof(entry.Raw));
			entry.Age = p._age;
			entry.SnowFrameBase = p._snowFrameBase;
		}
		write(Section::Particles, [&](StateArchive& ar) { PersistParticles(ar, particles); });

		// The layers scripts touched have proxies, the layers of scripts are made again in their order
		LayersState layers = {};
		layers.LevelLayerCount = -1;
		const std::int32_t layerCount = (tileMap != nullptr ? std::int32_t(tileMap->_layers.size()) : 0);
		if (tileMap != nullptr) {
			layers.LevelLayerCount = (loader._firstScriptLayer >= 0 ? loader._firstScriptLayer : layerCount);
			layers.UseLayer8Speeds = loader._useLayer8Speeds;
			SmallVector<std::int32_t, 16> indices;
			for (auto& [index, proxy] : loader._layerProxies) {
				if (proxy != nullptr && index >= 0 && index < layerCount) {
					indices.push_back(index);
				}
			}
			std::sort(indices.begin(), indices.end());
			for (std::int32_t index : indices) {
				const Tiles::TileMapLayer& layer = tileMap->_layers[index];
				LayerEntry& e = layers.Entries.emplace_back();
				e.Index = index;
				e.IsScriptLayer = (loader._firstScriptLayer >= 0 && index >= loader._firstScriptLayer);
				e.Visible = layer.Visible;
				e.Description = layer.Description;
				e.Proxy = loader._layerProxies[index];
				// The texture of the level comes back with it, only another one is kept
				e.HasTexture = (e.IsScriptLayer || e.Proxy->_textureChanged);
				e.Texture = arrayView(layer.TexturePixels.data(), layer.TexturePixels.size());
				if (e.IsScriptLayer) {
					e.Size = layer.LayoutSize;
					for (std::size_t i = 0; i < layer.Layout.size(); i++) {
						if (layer.Layout.TileIDAt(i) != 0) {
							e.Tiles.emplace_back(std::uint32_t(i), layer.Layout[i]);
						}
					}
				}
			}
			layers.OutOfOrder.assign(loader._layersOutOfOrder.begin(), loader._layersOutOfOrder.end());
		}
		write(Section::Layers, [&](StateArchive& ar) { Sections::PersistLayers(ar, layers, nullptr, nullptr); });

		// The tiles scripts wrote to the layers of the level, as they are now
		SmallVector<LayerTileGroup, 0> layerTiles;
		for (std::int32_t i = 0; i < layers.LevelLayerCount && i < layerCount; i++) {
			const Tiles::TileMapLayer& layer = tileMap->_layers[i];
			std::int32_t width = std::max<std::int32_t>(layer.LayoutSize.X, 1);
			LayerTileGroup* group = nullptr;
			for (std::size_t word = 0; word < layer.ChangedTiles.size(); word++) {
				std::uint64_t bits = layer.ChangedTiles[word];
				for (std::uint32_t bit = 0; bits != 0; bit++, bits >>= 1) {
					if ((bits & 1) == 0) {
						continue;
					}
					if (group == nullptr) {
						group = &layerTiles.emplace_back();
						group->Layer = i;
					}
					std::uint32_t index = std::uint32_t(word * 64) + bit;
					group->Tiles.emplace_back(index, tileMap->GetTile(i, std::int32_t(index) % width, std::int32_t(index) / width));
				}
			}
		}
		write(Section::LayerTiles, [&](StateArchive& ar) { PersistLayerTiles(ar, layerTiles); });

		SmallVector<AnimatedTileEntry, 0> animatedTiles;
		for (auto& [index, unused] : loader._animatedTileWrites) {
			if (tileMap != nullptr && index >= 0 && index < std::int32_t(tileMap->_animatedTiles.size())) {
				animatedTiles.push_back({ index, tileMap->_animatedTiles[index] });
			}
		}
		write(Section::AnimatedTiles, [&](StateArchive& ar) { PersistAnimatedTiles(ar, animatedTiles); });

		SmallVector<std::pair<std::int32_t, std::uint8_t>, 0> tileTypes;
		for (auto& [tileId, unused] : loader._tileTypeWrites) {
			tileTypes.emplace_back(tileId, std::size_t(tileId) < loader._tileTypes.size() ? loader._tileTypes[tileId] : std::uint8_t(0));
		}
		write(Section::TileTypes, [&](StateArchive& ar) { PersistTileTypes(ar, tileTypes); });

		SmallVector<TileImageEntry, 0> tileImages;
		for (auto& [tileId, image] : loader._tileImageWrites) {
			std::size_t size = std::size_t(image.TrueColor ? TilePixelCount * 4 : TilePixelCount);
			tileImages.push_back({ tileId, image.TrueColor, arrayView(image.Pixels.get(), size) });
		}
		write(Section::TileImages, [&](StateArchive& ar) { PersistTileImages(ar, tileImages, nullptr); });

		SmallVector<TileMaskEntry, 0> tileMasks;
		for (auto& [tileId, mask] : loader._tileMaskWrites) {
			TileMaskEntry& entry = tileMasks.emplace_back();
			entry.TileId = tileId;
			std::memset(entry.Bits, 0, sizeof(entry.Bits));
			for (std::int32_t i = 0; i < TilePixelCount; i++) {
				if (mask[i] != 0) {
					entry.Bits[i >> 3] |= std::uint8_t(1 << (i & 7));
				}
			}
		}
		write(Section::TileMasks, [&](StateArchive& ar) { PersistTileMasks(ar, tileMasks); });

		SmallVector<CameraEntry, 0> cameras;
		for (auto& viewport : levelHandler->_assignedViewports) {
			auto* player = runtime_cast<Actors::Player>(viewport->_targetActor);
			if (player != nullptr && (viewport->_cameraFixedX || viewport->_cameraFixedY)) {
				cameras.push_back({ std::uint8_t(player->GetPlayerIndex()), viewport->_cameraFixedX, viewport->_cameraFixedY, viewport->_cameraFixedPos });
			}
		}
		write(Section::Cameras, [&](StateArchive& ar) { PersistCameras(ar, cameras); });
	}

	bool LevelScriptLoader::StateSession::ReadSection(Section section, ArrayView<const std::uint8_t> data, Sections& sections)
	{
		if (sections.Has(section)) {
			return false;
		}
		if (section == Section::Globals) {
			if (!sections.Globals.Read(data)) {
				return false;
			}
			sections.Add(section);
			return true;
		}

		MemoryStream src(data.data(), std::int64_t(data.size()));
		StateArchive ar(src, true);
		Legacy::jjLAYER scratchLayer;
		switch (section) {
			case Section::Ticks: PersistTicks(ar, sections.GameFrames, sections.NextTick); break;
			case Section::ScriptLoads: Sections::PersistScriptLoads(ar, sections.ScriptLoads); break;
			case Section::EventWrites: Sections::PersistEventWrites(ar, sections.EventWrites); break;
			case Section::WrittenEvents: Sections::PersistWrittenEvents(ar, sections.WrittenEvents); break;
			case Section::Darkness: PersistDarkness(ar, sections.Darkness); break;
			case Section::EnabledCallbacks: ar.Bytes(sections.EnabledCallbacks, sizeof(sections.EnabledCallbacks)); break;
			case Section::WeaponOptions: PersistWeaponOptions(ar, sections.Weapons); break;
			case Section::Characters: PersistCharacters(ar, sections.Characters); break;
			case Section::Flags: ar.Flags8(sections.BossAreaActivated, sections.VerticalSplitscreen); break;
			case Section::Particles: PersistParticles(ar, sections.Particles); break;
			case Section::Layers: Sections::PersistLayers(ar, sections.Layers, &scratchLayer, data.data()); break;
			case Section::LayerTiles: PersistLayerTiles(ar, sections.LayerTiles); break;
			case Section::AnimatedTiles: PersistAnimatedTiles(ar, sections.AnimatedTiles); break;
			case Section::TileTypes: PersistTileTypes(ar, sections.TileTypes); break;
			case Section::TileImages: PersistTileImages(ar, sections.TileImages, data.data()); break;
			case Section::AnimationLayout: PersistAnimationLayout(ar, sections.AnimationLayout); break;
			case Section::AnimationEntries: PersistAnimationEntries(ar, sections.AnimationEntries, data.data()); break;
			case Section::TileMasks: PersistTileMasks(ar, sections.TileMasks); break;
			case Section::Cameras: PersistCameras(ar, sections.Cameras); break;
			case Section::Settings: PersistSettings(ar, sections.Settings); break;
			case Section::SpriteMappings: PersistSpriteMappings(ar, sections.SpriteMappings); break;
			default:
				// Of a later version, it's left out
				return true;
		}
		// A section reads exactly what was written, a truncated one isn't applied with zeros
		if (ar.HasError() || src.GetPosition() != src.GetSize()) {
			return false;
		}
		sections.Add(section);
		return true;
	}

	void LevelScriptLoader::StateSession::ApplySections(Sections& sections)
	{
		LevelScriptLoader& loader = _loader;
		LevelHandler* levelHandler = loader._levelHandler;
		Tiles::TileMap* tileMap = levelHandler->_tileMap.get();

		if (sections.Has(Section::Ticks)) {
			loader._lastElapsedFrames = levelHandler->_elapsedFrames;
			loader._rolledBackFrames = sections.GameFrames - loader._lastElapsedFrames;
			loader._onLevelUpdateLastFrame = sections.NextTick;
			loader._scriptTick = sections.NextTick - 1;
		}
		bool animationLayoutKept = true;
		if (sections.Has(Section::ScriptLoads) || sections.Has(Section::AnimationLayout)) {
			animationLayoutKept = ReplayScriptLoads(sections);
		}
		if (sections.Has(Section::AnimationEntries)) {
			const AnimationEntriesState& entries = sections.AnimationEntries;
			if (!animationLayoutKept) {
				// The entries are by their indices, they'd be written over other animations
				LOGW("The animations the script changed aren't restored, the tables of the animations differ from when the state was saved");
			} else if (!entries.Sets.empty() || !entries.Animations.empty() || !entries.Frames.empty()) {
				Legacy::AnimationTables& tables = loader.GetAnimationTables();
				tables.RestoreChangedEntries(arrayView(entries.Sets.data(), entries.Sets.size()),
					arrayView(entries.Animations.data(), entries.Animations.size()), arrayView(entries.Frames.data(), entries.Frames.size()));
				tables.Flush();
			}
		}
		if (sections.Has(Section::EventWrites)) {
			// The events of the level came back with the level as they were, with what the game changed after the script
			// (a pickup the script marked is collected), they're written again only after a death (see ReapplyEventWrites())
			for (const auto& entry : sections.EventWrites) {
				loader._eventWrites[entry.Position] = entry.Write;
			}
		}
		if (sections.Has(Section::WrittenEvents)) {
			for (const auto& entry : sections.WrittenEvents) {
				loader._writtenEvents[entry.Position] = entry.Written;
			}
		}
		if (sections.Has(Section::Darkness)) {
			loader.SetDarknessColor(sections.Darkness);
		}
		if (sections.Has(Section::EnabledCallbacks)) {
			for (std::int32_t i = 0; i < 256; i++) {
				loader._enabledCallbacks.set(i, (sections.EnabledCallbacks[i >> 3] & (1 << (i & 7))) != 0);
			}
		}
		if (sections.Has(Section::WeaponOptions)) {
			for (std::size_t i = 0; i < sections.Weapons.size(); i++) {
				if (WeaponDefinition* definition = levelHandler->GetWritableWeaponDefinition(WeaponType(i))) {
					definition->Options = sections.Weapons[i];
				}
			}
		}
		if (sections.Has(Section::Characters)) {
			for (std::size_t i = 0; i < sections.Characters.size(); i++) {
				*loader.GetCharacter(PlayerType(std::int32_t(PlayerType::Jazz) + std::int32_t(i))) = sections.Characters[i];
			}
		}
		if (sections.Has(Section::Flags)) {
			loader._bossAreaActivated = sections.BossAreaActivated;
			loader._verticalSplitscreen = sections.VerticalSplitscreen;
		}
		if (sections.Has(Section::Settings)) {
			const SettingsState& settings = sections.Settings;
			loader.waterInteraction = settings.WaterInteraction;
			loader.waterLightMode = settings.WaterLighting;
			if (loader._waterLayer != settings.WaterLayer) {
				loader._waterLayer = settings.WaterLayer;
				loader._waterLayerPending = true;
			}
			loader.levelEcho = settings.Echo;
			levelHandler->SetSfxEcho(settings.Echo > 0 ? 1.0f : 0.0f);
			loader.DifficultyForNextLevel = settings.NextDifficulty;
			loader.enforceAmbientLighting = settings.EnforcedLighting;
			levelHandler->_waterChangeSpeed = settings.WaterChangeSpeed;
			loader.SetWaterColors(settings.WaterColorTop, settings.WaterColorBottom);
			loader.warpsTransmuteCoins = settings.WarpsTransmuteCoins;
			loader.delayGeneratedCrateOrigins = settings.DelayGeneratedCrateOrigins;
			loader.playersStickToSlopes = settings.PlayersStickToSlopes;
			loader.g_levelHasFood = settings.SugarRushAllowed;
			for (const auto& [index, text] : settings.HelpStrings) {
				loader.SetHelpString(index, text);
			}
		}
		if (sections.Has(Section::SpriteMappings)) {
			for (const SpriteMappingEntry& entry : sections.SpriteMappings) {
				SpriteModeMapping& mapping = loader.GetSpriteModeMapping(entry.Index);
				mapping.Used = true;
				mapping.HasPalette = entry.HasPalette;
				std::memcpy(mapping.Indices, entry.Indices, sizeof(mapping.Indices));
				for (std::int32_t i = 0; entry.HasPalette && i < 256; i++) {
					mapping.Colors[i].red = entry.Colors[i * 3];
					mapping.Colors[i].green = entry.Colors[i * 3 + 1];
					mapping.Colors[i].blue = entry.Colors[i * 3 + 2];
				}
				loader.ApplySpriteModeMapping(entry.Index);
			}
		}
		if (sections.Has(Section::Particles)) {
			// The particles of the level made already are replaced by those of the state
			if (!sections.Particles.empty()) {
				loader.EnsureParticles(loader.GetGameTick());
			}
			for (std::int32_t i = 0; loader._particles != nullptr && i < MaxParticles; i++) {
				loader._particles[i].particleType = Legacy::particleNONE;
				loader._particles[i].active = false;
			}
			for (const ParticleEntry& entry : sections.Particles) {
				if (entry.Index >= std::uint32_t(MaxParticles)) {
					continue;
				}
				Legacy::jjPARTICLE& p = loader._particles[entry.Index];
				p.xPos = entry.X;
				p.yPos = entry.Y;
				p.xSpeed = entry.SpeedX;
				p.ySpeed = entry.SpeedY;
				p._scale = entry.Scale;
				p.particleType = entry.Type;
				p.active = entry.Active;
				p._weather = entry.Weather;
				std::memcpy(p.GENERIC.raw, entry.Raw, sizeof(entry.Raw));
				p._age = entry.Age;
				p._snowFrameBase = entry.SnowFrameBase;
			}
		}
		if (sections.Has(Section::Layers)) {
			ApplyLayers(sections);
		}

		const std::int32_t levelLayerCount = (tileMap == nullptr ? 0 : (loader._firstScriptLayer >= 0 ? loader._firstScriptLayer : std::int32_t(tileMap->_layers.size())));
		if (sections.Has(Section::LayerTiles) && tileMap != nullptr) {
			for (const LayerTileGroup& group : sections.LayerTiles) {
				if (group.Layer < 0 || group.Layer >= levelLayerCount) {
					continue;
				}
				Vector2i size = tileMap->_layers[group.Layer].LayoutSize;
				for (auto& [index, value] : group.Tiles) {
					if (std::uint64_t(index) < std::uint64_t(size.X) * std::uint64_t(size.Y)) {
						tileMap->SetTile(group.Layer, std::int32_t(index % std::uint32_t(size.X)), std::int32_t(index / std::uint32_t(size.X)), value);
					}
				}
			}
		}
		if (sections.Has(Section::AnimatedTiles) && tileMap != nullptr) {
			for (AnimatedTileEntry& entry : sections.AnimatedTiles) {
				if (entry.Index < 0 || entry.Index >= std::int32_t(tileMap->_animatedTiles.size()) || entry.Tile.Tiles.empty()) {
					continue;
				}
				// It goes on from where the animation of the level is now
				Tiles::AnimatedTile& target = tileMap->_animatedTiles[entry.Index];
				target.Tiles = Death::move(entry.Tile.Tiles);
				target.FrameDuration = entry.Tile.FrameDuration;
				target.Delay = std::max<std::int16_t>(entry.Tile.Delay, 0);
				target.DelayJitter = std::max<std::int16_t>(entry.Tile.DelayJitter, 0);
				target.PingPongDelay = std::max<std::int32_t>(entry.Tile.PingPongDelay, 0);
				target.IsPingPong = entry.Tile.IsPingPong;
				target.CurrentTileIdx = std::clamp<std::int32_t>(target.CurrentTileIdx, 0, std::int32_t(target.Tiles.size()) - 1);
				target.FramesLeft = std::min(target.FramesLeft, target.FrameDuration);
				loader._animatedTileWrites[entry.Index] = true;
			}
		}
		if (sections.Has(Section::TileTypes)) {
			for (auto& [tileId, type] : sections.TileTypes) {
				loader.SetOriginalTileType(tileId, type);
			}
		}
		if (sections.Has(Section::TileImages)) {
			for (const TileImageEntry& image : sections.TileImages) {
				if (image.TrueColor) {
					Legacy::jjPALCOLOR colors[TilePixelCount];
					for (std::int32_t j = 0; j < TilePixelCount; j++) {
						const std::uint8_t* rgba = &image.Pixels[j * 4];
						colors[j] = Legacy::jjPALCOLOR{ rgba[0], rgba[1], rgba[2], rgba[3] };
					}
					loader.SetTileColors(image.TileId, colors);
				} else {
					loader.SetTilePixels(image.TileId, image.Pixels.data());
				}
			}
		}
		if (sections.Has(Section::TileMasks)) {
			for (const TileMaskEntry& entry : sections.TileMasks) {
				std::uint8_t mask[TilePixelCount];
				for (std::int32_t i = 0; i < TilePixelCount; i++) {
					mask[i] = std::uint8_t((entry.Bits[i >> 3] >> (i & 7)) & 1);
				}
				loader.SetTileMask(entry.TileId, mask);
			}
		}
		if (tileMap != nullptr) {
			tileMap->InvalidateTexturedBackground();
		}
		if (sections.Has(Section::Cameras)) {
			// A script may fix the camera once and leave it so for long (a finish sequence), it's fixed there again
			for (const CameraEntry& camera : sections.Cameras) {
				for (auto& viewport : levelHandler->_assignedViewports) {
					auto* player = runtime_cast<Actors::Player>(viewport->_targetActor);
					if (player != nullptr && player->GetPlayerIndex() == camera.PlayerIndex) {
						viewport->OverrideCamera(camera.FixedX ? CameraOverride::Fix : CameraOverride::Follow, camera.Center.X,
							camera.FixedY ? CameraOverride::Fix : CameraOverride::Follow, camera.Center.Y, true, true);
					}
				}
			}
		}

		if (sections.Has(Section::Globals)) {
			OnStateRestoring();
			ScriptStateRestorer::Summary summary = sections.Globals.Apply();
			OnStateRestored();
			LOGI("Script state restored - {} global variables ({} not restored), {} objects of the level, {} objects of the script",
				summary.RestoredGlobals, summary.SkippedGlobals, summary.Roots, summary.Objects);
		}
	}

	void LevelScriptLoader::StateSession::ApplyLayers(Sections& sections)
	{
		LevelScriptLoader& loader = _loader;
		Tiles::TileMap* tileMap = loader._levelHandler->_tileMap.get();
		LayersState& layers = sections.Layers;
		if (tileMap == nullptr || layers.LevelLayerCount < 0) {
			return;
		}
		const std::int32_t levelLayerCount = (loader._firstScriptLayer >= 0 ? loader._firstScriptLayer : std::int32_t(tileMap->_layers.size()));
		if (layers.LevelLayerCount != levelLayerCount) {
			LOGW("The level has other layers than when the state was saved, the layers aren't restored");
			return;
		}

		for (LayerEntry& e : layers.Entries) {
			std::int32_t index = e.Index;
			Tiles::LayerDescription description = e.Description;
			if (e.IsScriptLayer) {
				// Made again where it was, if the script hasn't made it again already
				std::int32_t layerCount = std::int32_t(tileMap->_layers.size());
				std::int32_t newIndex;
				if (index >= levelLayerCount && index < layerCount && tileMap->ResetLayer(index, e.Size, description)) {
					newIndex = index;
				} else {
					newIndex = tileMap->AddLayer(e.Size, description);
					if (newIndex >= 0 && loader._firstScriptLayer < 0) {
						loader._firstScriptLayer = newIndex;
					}
				}
				if (newIndex >= 0) {
					Tiles::LayerLayout& layout = tileMap->_layers[newIndex].Layout;
					for (auto& [tileIndex, tile] : e.Tiles) {
						if (tileIndex < layout.size()) {
							layout.Set(tileIndex, tile);
						}
					}
					_restoredLayerIndices.push_back({ index, newIndex });
				}
				index = newIndex;
			} else if (index < 0 || index >= levelLayerCount) {
				index = -1;
			}

			// The proxy stays in the list of the loader, the reference for a script isn't needed
			Legacy::jjLAYER scratch;
			Legacy::jjLAYER* p = (index >= 0 ? loader.GetLayerProxy(index) : nullptr);
			if (p != nullptr) {
				p->Release();
			} else {
				p = &scratch;
			}
			MemoryStream proxyData(e.ProxyData.data(), std::int64_t(e.ProxyData.size()));
			StateArchive ar(proxyData, true);
			PersistLayerProxy(ar, *p);
			if (index < 0) {
				continue;
			}

			p->_textureChanged = e.HasTexture;
			Tiles::TileMapLayer& layer = tileMap->_layers[index];
			p->width = p->widthReal = layer.LayoutSize.X;
			p->widthRounded = (layer.LayoutSize.X + 3) / 4;
			p->height = layer.LayoutSize.Y;
			if (index == tileMap->_sprLayerIndex) {
				tileMap->SetSpriteLayerRenderer(description.RendererType, description.Color);
				layer.Visible = e.Visible;
			} else {
				// Also a textured background of a layer of a script (`jjPIXELMAP::makeTexture()`), it's drawn so again
				if (e.HasTexture) {
					tileMap->SetLayerTexture(index, e.Texture);
				}
				tileMap->SetLayerDescription(index, description, e.Visible);
			}
		}

		// The layers of scripts that weren't there are left out of the order, as a layer a script made is
		const SmallVector<bool, 0>& savedOutOfOrder = layers.OutOfOrder;
		const std::int32_t layerCount = std::int32_t(tileMap->_layers.size());
		loader._layersOutOfOrder.assign(std::size_t(layerCount), false);
		for (std::int32_t i = 0; i < layerCount; i++) {
			loader._layersOutOfOrder[i] = (i >= levelLayerCount || (std::size_t(i) < savedOutOfOrder.size() && savedOutOfOrder[i]));
		}
		for (auto& [oldIndex, newIndex] : _restoredLayerIndices) {
			loader._layersOutOfOrder[newIndex] = (std::size_t(oldIndex) >= savedOutOfOrder.size() || savedOutOfOrder[oldIndex]);
		}
		loader.InvalidateLayerDrawZ();
		loader._useLayer8Speeds = layers.UseLayer8Speeds;
		loader.ApplyUseLayer8Speeds();
	}

	bool LevelScriptLoader::StateSession::ReplayScriptLoads(Sections& sections)
	{
		// The tables get the layout they had, scripts keep indices of animations and frames
		const AnimationLayoutState& layout = sections.AnimationLayout;
		Legacy::AnimationTables* tables = (layout.AnimationCount > 0 ? &_loader.GetAnimationTables() : nullptr);
		bool layoutKept = true;
		std::size_t nextPlacement = 0;
		auto placeSetsBefore = [&](std::uint32_t animIndex) {
			for (; tables != nullptr && nextPlacement < layout.Placements.size() && layout.Placements[nextPlacement].FirstAnim < animIndex; nextPlacement++) {
				const Legacy::AnimationTables::SetPlacement& placement = layout.Placements[nextPlacement];
				if (!tables->PlaceSet(placement.SetID, placement.FirstAnim, placement.FirstFrame)) {
					LOGW("Animation set {} isn't at {} as it was when the state was saved, the script may refer to other animations",
						placement.SetID, placement.FirstAnim);
					layoutKept = false;
				}
			}
		};

		_loader._scriptLoads.clear();
		for (const ScriptLoad& load : sections.ScriptLoads) {
			switch (load.Kind) {
				case ScriptLoadKind::AnimSet:
				case ScriptLoadKind::AllocatedAnimSet: {
					// After the sets that got their places before it, at the end of the tables as they were then
					if (tables == nullptr) {
						tables = &_loader.GetAnimationTables();
					}
					placeSetsBefore(load.AnimsBefore);
					if (!tables->PadTables(load.AnimsBefore, load.FramesBefore)) {
						LOGW("Animations the script loaded aren't at {} as they were when the state was saved, the script may refer to other animations",
							load.AnimsBefore);
						layoutKept = false;
					}
					Legacy::jjANIMSET* set = tables->GetSet(std::uint32_t(load.Params[0]));
					if (set == nullptr) {
						break;
					}
					if (load.Kind == ScriptLoadKind::AnimSet) {
						_loader.LoadAnimSet(*set, std::uint32_t(load.Params[1]), load.Name, load.Params[2], load.Params[3]);
					} else {
						SmallVector<std::uint32_t, 16> counts;
						for (std::size_t i = 0; i + 4 <= load.Data.size(); i += 4) {
							counts.push_back(std::uint32_t(load.Data[i]) | (std::uint32_t(load.Data[i + 1]) << 8) |
								(std::uint32_t(load.Data[i + 2]) << 16) | (std::uint32_t(load.Data[i + 3]) << 24));
						}
						_loader.AllocateAnimSet(*set, arrayView(counts.data(), counts.size()));
					}
					set->Release();
					break;
				}
				case ScriptLoadKind::Sample:
					_loader.LoadSample(load.Params[0], load.Name);
					break;
				case ScriptLoadKind::Tiles:
					_loader.AddTilesFromTileSet(load.Name, std::uint32_t(load.Params[0]), std::uint32_t(load.Params[1]),
						load.Data.size() >= 256 ? load.Data.data() : nullptr);
					break;
				case ScriptLoadKind::TrueColorTiles: {
					Legacy::jjPAL palette;
					bool hasPalette = (load.Data.size() >= std::size_t(ContentResolver::ColorsPerPalette) * 3);
					for (std::int32_t i = 0; hasPalette && i < ContentResolver::ColorsPerPalette; i++) {
						palette._palette[i].red = load.Data[i * 3];
						palette._palette[i].green = load.Data[i * 3 + 1];
						palette._palette[i].blue = load.Data[i * 3 + 2];
					}
					_loader.AddTrueColorTilesFromTileSet(load.Name, std::uint32_t(load.Params[0]), std::uint32_t(load.Params[1]), hasPalette ? &palette : nullptr);
					break;
				}
			}
		}
		// The sets used after the last load, and the entries scripts reached past them
		placeSetsBefore(UINT32_MAX);
		if (tables != nullptr && !tables->PadTables(layout.AnimationCount, layout.FrameCount)) {
			layoutKept = false;
		}
		return layoutKept;
	}

	void LevelScriptLoader::SerializeState(Stream& dest, const Actors::ActorStateContext& context)
	{
		StateSession session(*this, true);
		session.Save(dest, context);
	}

	bool LevelScriptLoader::RestoreState(ArrayView<const std::uint8_t> state, ArrayView<const std::weak_ptr<Actors::ActorBase>> restoredActors)
	{
		StateSession session(*this, false);
		if (!session.Restore(state, restoredActors)) {
			return false;
		}
		// The state is from after the level began
		_levelBeginDone = true;
		return true;
	}

	void LevelScriptLoader::LoadAnimSet(Legacy::jjANIMSET& set, std::uint32_t fileSetID, StringView filename, std::int32_t firstAnimToOverwrite, std::int32_t firstFrameToOverwrite)
	{
		Legacy::AnimationTables& tables = GetAnimationTables();
		std::uint32_t animsBefore = tables.GetAnimationCount();
		std::uint32_t framesBefore = tables.GetFrameCount();
		tables.LoadSet(set, fileSetID, filename, firstAnimToOverwrite, firstFrameToOverwrite);
		if (ScriptLoad* load = RecordScriptLoad(ScriptLoadKind::AnimSet, { std::int32_t(Legacy::AnimationTables::IndexOf(set)),
			std::int32_t(fileSetID), firstAnimToOverwrite, firstFrameToOverwrite }, filename, {})) {
			load->AnimsBefore = animsBefore;
			load->FramesBefore = framesBefore;
		}
	}

	void LevelScriptLoader::AllocateAnimSet(Legacy::jjANIMSET& set, ArrayView<const std::uint32_t> frameCounts)
	{
		Legacy::AnimationTables& tables = GetAnimationTables();
		std::uint32_t animsBefore = tables.GetAnimationCount();
		std::uint32_t framesBefore = tables.GetFrameCount();
		tables.AllocateSet(set, frameCounts);
		// Little-endian, as everything in the state
		SmallVector<std::uint8_t, 64> counts;
		for (std::uint32_t frameCount : frameCounts) {
			for (std::int32_t i = 0; i < 4; i++) {
				counts.push_back(std::uint8_t(frameCount >> (i * 8)));
			}
		}
		if (ScriptLoad* load = RecordScriptLoad(ScriptLoadKind::AllocatedAnimSet, { std::int32_t(Legacy::AnimationTables::IndexOf(set)) }, {},
			arrayView(counts.data(), counts.size()))) {
			load->AnimsBefore = animsBefore;
			load->FramesBefore = framesBefore;
		}
	}

	LevelScriptLoader::ScriptLoad* LevelScriptLoader::RecordScriptLoad(ScriptLoadKind kind, std::initializer_list<std::int32_t> params, StringView name, ArrayView<const std::uint8_t> data)
	{
		if (!_levelLoadDone) {
			return nullptr;
		}
		ScriptLoad load;
		load.Kind = kind;
		load.AnimsBefore = 0;
		load.FramesBefore = 0;
		std::size_t i = 0;
		for (std::int32_t param : params) {
			if (i < arraySize(load.Params)) {
				load.Params[i++] = param;
			}
		}
		for (; i < arraySize(load.Params); i++) {
			load.Params[i] = 0;
		}
		load.Name = name;
		load.Data.assign(data.begin(), data.end());
		// A sample replaces the one loaded into its slot before, the other loads add to the animations and the tiles in order
		if (kind == ScriptLoadKind::Sample) {
			_scriptLoads.erase(std::remove_if(_scriptLoads.begin(), _scriptLoads.end(), [&load](const ScriptLoad& other) {
				return (other.Kind == ScriptLoadKind::Sample && other.Params[0] == load.Params[0]);
			}), _scriptLoads.end());
		}
		return &_scriptLoads.emplace_back(Death::move(load));
	}
}

#endif
