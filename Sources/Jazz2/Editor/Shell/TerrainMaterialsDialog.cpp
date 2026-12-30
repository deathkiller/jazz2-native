#include "TerrainMaterialsDialog.h"

#if defined(WITH_EDITOR)

#include "TextPrompt.h"
#include "../Tools/EditorContext.h"
#include "../Tools/EditorTool.h"
#include "../Tools/TerrainTool.h"
#include "../Common/TileStamp.h"
#include "../Document/CommandHistory.h"
#include "../Document/LevelDocument.h"
#include "../Runtime/TileDrawing.h"
#include "../Smart/SmartTileModel.h"
#include "../Smart/TerrainMaterials.h"
#include "../Smart/TerrainRaster.h"
#include "../../UI/Windows/Dialogs.h"
#include "../../UI/Windows/Menu.h"
#include "../../UI/Windows/Surface.h"
#include "../UI/EditorUi.h"
#include "../../Tiles/TileMap.h"

#include <Core/I18n.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace Jazz2::Editor
{
	namespace
	{
		constexpr std::int32_t Size = TerrainImage::Size;

		struct MaterialsState
		{
			std::int32_t Selected = 0;
		};

		// The material shown, or `nullptr` if there's none
		const TerrainMaterials::Entry* GetSelected(IEditorContext& session, const MaterialsState& state)
		{
			const SmallVector<TerrainMaterials::Entry, 0>& entries = session.GetTerrainMaterials().GetEntries();
			return (entries.empty() ? nullptr : &entries[std::size_t(std::clamp<std::int32_t>(state.Selected, 0, std::int32_t(entries.size()) - 1))]);
		}

		bool SaveCustom(IEditorContext& session, const SmallVectorImpl<TerrainMaterial>& materials, ArrayView<const std::int32_t> sources)
		{
			if (!TerrainMaterials::Save(session.GetDocument().Properties.DefaultTileSet, session.GetDocument(), materials, sources)) {
				session.ShowMessage(_x("editor", "The rules couldn't be saved"));
				return false;
			}
			session.InvalidateTerrainMaterials();
			return true;
		}

		// The materials made by hand, `sources` tells which of those in the rules each of them is, see TerrainMaterials::Save()
		void GetCustom(IEditorContext& session, SmallVectorImpl<TerrainMaterial>& materials, SmallVectorImpl<std::int32_t>& sources)
		{
			for (const TerrainMaterials::Entry& entry : session.GetTerrainMaterials().GetEntries()) {
				if (entry.IsCustom) {
					sources.push_back(std::int32_t(materials.size()));
					materials.push_back(entry.Material);
				}
			}
		}

		// Changes the material shown, a found one is copied first, those made by hand are before those found
		void ChangeSelected(IEditorContext& session, MaterialsState& state, Function<bool(TerrainMaterial&)>&& change)
		{
			SmallVector<TerrainMaterial, 0> materials;
			SmallVector<std::int32_t, 0> sources;
			GetCustom(session, materials, sources);
			const TerrainMaterials::Entry* selected = GetSelected(session, state);
			std::int32_t index = std::clamp<std::int32_t>(state.Selected, 0, std::max<std::int32_t>(std::int32_t(session.GetTerrainMaterials().GetEntries().size()) - 1, 0));
			if (selected == nullptr || !selected->IsCustom) {
				TerrainMaterial copy;
				if (selected != nullptr) {
					copy = selected->Material;
				}
				copy.Name = TerrainMaterials::GetUnusedName(session.GetDocument(), materials);
				index = std::int32_t(materials.size());
				materials.push_back(Death::move(copy));
				sources.push_back(-1);
			}
			if (change(materials[std::size_t(index)]) && SaveCustom(session, materials, sources)) {
				state.Selected = index;
			}
		}

		// The tiles of the brush, row by row, `false` if it has any that can't be kept in the rules, or gaps where there can't be any
		bool GetBrush(IEditorContext& session, std::int32_t maxWidth, std::int32_t maxHeight, bool canHaveGaps, std::int32_t& width, std::int32_t& height, SmallVectorImpl<TileRef>& tiles)
		{
			const TileStamp& stamp = session.GetStamp();
			width = std::min(stamp.Width, maxWidth);
			height = std::min(stamp.Height, maxHeight);
			for (std::int32_t y = 0; y < height; y++) {
				for (std::int32_t x = 0; x < width; x++) {
					std::size_t i = std::size_t(y) * std::size_t(stamp.Width) + std::size_t(x);
					if (canHaveGaps && (!stamp.Present[i] || stamp.Tiles[i].IsEmpty())) {
						tiles.push_back(TileRef{});
						continue;
					}
					if (!stamp.Present[i] || !TerrainRules::IsRuleTile(session.GetDocument(), stamp.Tiles[i])) {
						session.ShowMessage(_x("editor", "Choose tiles of a tile set as the brush first"));
						return false;
					}
					TileRef tile = stamp.Tiles[i];
					tile.Flags &= (Formats::TileRecord::FlipX | Formats::TileRecord::FlipY);
					tiles.push_back(tile);
				}
			}
			if (std::all_of(tiles.begin(), tiles.end(), [](const TileRef& tile) { return tile.IsEmpty(); })) {
				session.ShowMessage(_x("editor", "Choose tiles of a tile set as the brush first"));
				return false;
			}
			return true;
		}

		// Position of a tile of a strip as it is in the level, in a block of the strip
		Vector2i GetStripPosition(std::int32_t side, std::int32_t along, std::int32_t row, std::int32_t rows)
		{
			switch (side) {
				default: return Vector2i(along, row);
				case TerrainMaterial::Bottom: return Vector2i(along, rows - 1 - row);
				case TerrainMaterial::Left: return Vector2i(row, along);
				case TerrainMaterial::Right: return Vector2i(rows - 1 - row, along);
			}
		}

		bool IsWall(std::int32_t side)
		{
			return (side == TerrainMaterial::Left || side == TerrainMaterial::Right);
		}

		// How far the collision of the first tiles of a strip is from their side, on average
		std::int32_t MeasureOffset(TerrainTiles& tiles, const TerrainStrip& strip, std::int32_t side)
		{
			std::int32_t sum = 0, count = 0;
			for (std::int32_t i = 0; i < strip.Length; i++) {
				const TerrainImage* image = tiles.Get(strip.Tiles[std::size_t(i)]);
				if (image == nullptr) {
					continue;
				}
				for (std::int32_t along = 0; along < Size; along++) {
					std::int32_t depth = 0;
					for (; depth < Size; depth++) {
						std::int32_t x = (IsWall(side) ? (side == TerrainMaterial::Left ? depth : Size - 1 - depth) : along);
						std::int32_t y = (IsWall(side) ? along : (side == TerrainMaterial::Top ? depth : Size - 1 - depth));
						if (image->Solid[y * Size + x] != 0) {
							break;
						}
					}
					if (depth < Size) {
						sum += depth;
						count++;
					}
				}
			}
			return (count > 0 ? (sum + count / 2) / count : 0);
		}

		/** Tiles of a part of a material, -1 for the inside, a click takes those of the brush */
		class PartView : public Element
		{
		public:
			static constexpr float TileUnits = 24.0f;
			static constexpr std::int32_t ShownTiles = 4;

			PartView(IEditorContext& session, std::shared_ptr<MaterialsState> state, std::int32_t side)
				: _session(session), _state(Death::move(state)), _side(side)
			{
			}

			Vector2f Measure(const Context& context, Vector2f available) override
			{
				float tile = context.Px(TileUnits);
				return (IsWall(_side) ? Vector2f(tile * TerrainStrip::MaxRows, tile * ShownTiles) : Vector2f(tile * ShownTiles, tile * (_side < 0 ? ShownTiles : TerrainStrip::MaxRows)));
			}

			void Draw(Painter& painter) override
			{
				bool isHovered = (_hovered && GetSurface() != nullptr);
				painter.FillRect(Bounds, isHovered ? Theme::Hover : Colorf(0.0f, 0.0f, 0.0f, 0.25f), PaintLayer::Fill);
				const TerrainMaterials::Entry* entry = GetSelected(_session, *_state);
				Tiles::TileMap* tileMap = _session.GetTileMap();
				if (entry == nullptr || tileMap == nullptr) {
					return;
				}
				const TerrainMaterial& material = entry->Material;
				std::int32_t width, height;
				const TerrainStrip* strip = (_side >= 0 ? &material.Strips[_side] : nullptr);
				if (strip != nullptr) {
					if (strip->IsEmpty()) {
						return;
					}
					width = (IsWall(_side) ? strip->Rows : strip->Length);
					height = (IsWall(_side) ? strip->Length : strip->Rows);
				} else {
					if (material.IsEmpty()) {
						return;
					}
					width = material.FillWidth;
					height = material.FillHeight;
				}
				float tile = std::floor(std::min(Bounds.W / std::max<float>(float(width), 1.0f), Bounds.H / std::max<float>(float(height), 1.0f)));
				tile = std::min(tile, painter.Px(TileUnits) * 1.5f);
				Vector2f origin(std::floor(Bounds.X + (Bounds.W - tile * width) * 0.5f), std::floor(Bounds.Y + (Bounds.H - tile * height) * 0.5f));
				auto drawTile = [&](const TileRef& ref, Vector2i position) {
					Rectf rect(origin.X + position.X * tile, origin.Y + position.Y * tile, tile, tile);
					DrawTile(painter, *tileMap, _session.GetDocument(), ref, ref.Flags, rect, 1.0f, PaintLayer::Content);
				};
				if (strip != nullptr) {
					for (std::int32_t row = 0; row < strip->Rows; row++) {
						for (std::int32_t along = 0; along < strip->Length; along++) {
							drawTile(strip->Tiles[std::size_t(row * strip->Length + along)], GetStripPosition(_side, along, row, strip->Rows));
						}
					}
				} else {
					for (std::int32_t y = 0; y < height; y++) {
						for (std::int32_t x = 0; x < width; x++) {
							drawTile(material.Fill[std::size_t(y * width + x)], Vector2i(x, y));
						}
					}
				}
			}

			bool AcceptsPointer() const override
			{
				return true;
			}

			bool UsesRightButton(Vector2f pos) const override
			{
				return (_side >= 0);
			}

			bool OnPointerDown(const PointerEvent& event) override
			{
				IEditorContext& session = _session;
				std::int32_t side = _side;
				if (event.Button == MouseButton::Right) {
					ChangeSelected(_session, *_state, [side](TerrainMaterial& material) {
						if (side < 0) {
							// Without its inside there's nothing to draw
							return false;
						}
						material.Strips[side] = TerrainStrip();
						return true;
					});
					return false;
				}
				if (event.Button != MouseButton::Left) {
					return false;
				}
				std::int32_t maxWidth = (side < 0 ? TerrainMaterial::MaxFillSize : (IsWall(side) ? TerrainStrip::MaxRows : TerrainStrip::MaxLength));
				std::int32_t maxHeight = (side < 0 ? TerrainMaterial::MaxFillSize : (IsWall(side) ? TerrainStrip::MaxLength : TerrainStrip::MaxRows));
				std::int32_t width, height;
				SmallVector<TileRef, 0> tiles;
				if (!GetBrush(_session, maxWidth, maxHeight, false, width, height, tiles)) {
					return false;
				}
				ChangeSelected(_session, *_state, [&](TerrainMaterial& material) {
					if (side < 0) {
						material.Fill = tiles;
						material.FillWidth = width;
						material.FillHeight = height;
						return true;
					}
					TerrainStrip strip;
					strip.Length = (IsWall(side) ? height : width);
					strip.Rows = (IsWall(side) ? width : height);
					for (std::int32_t row = 0; row < strip.Rows; row++) {
						for (std::int32_t along = 0; along < strip.Length; along++) {
							Vector2i position = GetStripPosition(side, along, row, strip.Rows);
							strip.Tiles.push_back(tiles[std::size_t(position.Y * width + position.X)]);
						}
					}
					TerrainTiles source(session.GetDocument(), [&session](StringView name) { return session.GetTileSetData(name); });
					strip.Offset = MeasureOffset(source, strip, side);
					material.Strips[side] = Death::move(strip);
					return true;
				});
				return false;
			}

			StringView GetTooltip(Vector2f pos) const override
			{
				switch (_side) {
					case TerrainMaterial::Top: _tooltip = _x("editor", "Surface - click: tiles of the brush, the upper row is the edge - right button: none"); break;
					case TerrainMaterial::Bottom: _tooltip = _x("editor", "Ceiling - click: tiles of the brush, the lower row is the edge - right button: none"); break;
					case TerrainMaterial::Left: _tooltip = _x("editor", "Left wall - click: tiles of the brush, the left column is the edge - right button: none"); break;
					case TerrainMaterial::Right: _tooltip = _x("editor", "Right wall - click: tiles of the brush, the right column is the edge - right button: none"); break;
					default: _tooltip = _x("editor", "Inside - click: tiles of the brush, they repeat"); break;
				}
				return _tooltip;
			}

		private:
			IEditorContext& _session;
			std::shared_ptr<MaterialsState> _state;
			std::int32_t _side;
			mutable String _tooltip;
		};

		/** Tile of a corner of a material, a click takes the first one of the brush */
		class CornerView : public Element
		{
		public:
			CornerView(IEditorContext& session, std::shared_ptr<MaterialsState> state, std::int32_t corner)
				: _session(session), _state(Death::move(state)), _corner(corner)
			{
			}

			Vector2f Measure(const Context& context, Vector2f available) override
			{
				float tile = context.Px(PartView::TileUnits);
				return Vector2f(tile * TerrainStrip::MaxRows, tile * TerrainStrip::MaxRows);
			}

			void Draw(Painter& painter) override
			{
				bool isHovered = (_hovered && GetSurface() != nullptr);
				painter.FillRect(Bounds, isHovered ? Theme::Hover : Colorf(0.0f, 0.0f, 0.0f, 0.25f), PaintLayer::Fill);
				const TerrainMaterials::Entry* entry = GetSelected(_session, *_state);
				Tiles::TileMap* tileMap = _session.GetTileMap();
				if (entry == nullptr || tileMap == nullptr || entry->Material.Corners[_corner].IsEmpty()) {
					return;
				}
				const TileRef& ref = entry->Material.Corners[_corner];
				const TileRef upper = (_corner < TerrainMaterial::BottomLeft ? entry->Material.UpperCorners[_corner] : TileRef{});
				std::int32_t rows = (upper.IsEmpty() ? 1 : 2);
				float tile = std::floor(std::min(painter.Px(PartView::TileUnits) * 1.5f, Bounds.H / float(rows)));
				Rectf rect(std::floor(Bounds.X + (Bounds.W - tile) * 0.5f), std::floor(Bounds.Y + (Bounds.H + tile * float(rows - 2)) * 0.5f), tile, tile);
				DrawTile(painter, *tileMap, _session.GetDocument(), ref, ref.Flags, rect, 1.0f, PaintLayer::Content);
				if (!upper.IsEmpty()) {
					rect.Y -= tile;
					DrawTile(painter, *tileMap, _session.GetDocument(), upper, upper.Flags, rect, 1.0f, PaintLayer::Content);
				}
			}

			bool AcceptsPointer() const override
			{
				return true;
			}

			bool UsesRightButton(Vector2f pos) const override
			{
				return true;
			}

			bool OnPointerDown(const PointerEvent& event) override
			{
				std::int32_t corner = _corner;
				TileRef tile = {}, upper = {};
				if (event.Button == MouseButton::Left) {
					// Two above each other if the surface is so high too
					std::int32_t width, height;
					SmallVector<TileRef, 0> tiles;
					if (!GetBrush(_session, 1, corner < TerrainMaterial::BottomLeft ? 2 : 1, false, width, height, tiles)) {
						return false;
					}
					tile = tiles.back();
					upper = (height > 1 ? tiles[0] : TileRef{});
				} else if (event.Button != MouseButton::Right) {
					return false;
				}
				ChangeSelected(_session, *_state, [corner, tile, upper](TerrainMaterial& material) {
					material.Corners[corner] = tile;
					if (corner < TerrainMaterial::BottomLeft) {
						material.UpperCorners[corner] = upper;
					}
					return true;
				});
				return false;
			}

			StringView GetTooltip(Vector2f pos) const override
			{
				_tooltip = (_corner < TerrainMaterial::BottomLeft ? _x("editor", "Where the surface ends, as on the side of an island - click: tile of the brush - right button: none")
					: _x("editor", "Where the ceiling ends, as on the side of an island - click: tile of the brush - right button: none"));
				return _tooltip;
			}

		private:
			IEditorContext& _session;
			std::shared_ptr<MaterialsState> _state;
			std::int32_t _corner;
			mutable String _tooltip;
		};

		/** Blocks of tiles a material has beside each other, a click takes the tiles of the brush as another one */
		class BlocksView : public Element
		{
		public:
			/** What the blocks are */
			enum class Kind
			{
				Standing,		// Decorations on the ground
				Hanging,		// Decorations below ceilings
				Variation		// Variations of the inside
			};

			static constexpr float SlotUnits = 44.0f;
			static constexpr std::int32_t ShownVariations = 12;

			BlocksView(IEditorContext& session, std::shared_ptr<MaterialsState> state, Kind kind)
				: _session(session), _state(Death::move(state)), _kind(kind)
			{
			}

			Vector2f Measure(const Context& context, Vector2f available) override
			{
				// As wide as the others, whichever they are
				float width = context.Px(SlotUnits) * TerrainMaterial::MaxDecorations;
				return Vector2f(width, _kind == Kind::Variation ? width / float(ShownVariations) : context.Px(SlotUnits));
			}

			void Draw(Painter& painter) override
			{
				const TerrainMaterials::Entry* entry = GetSelected(_session, *_state);
				Tiles::TileMap* tileMap = _session.GetTileMap();
				std::int32_t hovered = (_hovered && GetSurface() != nullptr ? GetSlot(GetSurface()->GetPointerPos()) : -1);
				for (std::int32_t i = 0; i < GetSlotCount(); i++) {
					Rectf slot = GetSlotRect(i);
					painter.FillRect(slot, i == hovered ? Theme::Hover : Colorf(0.0f, 0.0f, 0.0f, 0.25f), PaintLayer::Fill);
					std::int32_t index = (entry != nullptr ? FindIndex(entry->Material, i) : -1);
					if (index < 0 || tileMap == nullptr) {
						continue;
					}
					bool isVariation = (_kind == Kind::Variation);
					const TerrainMaterial& material = entry->Material;
					const SmallVector<TileRef, 0>& tiles = (isVariation ? material.Variations[std::size_t(index)].Tiles : material.Decorations[std::size_t(index)].Tiles);
					std::int32_t width = (isVariation ? material.Variations[std::size_t(index)].Width : material.Decorations[std::size_t(index)].Width);
					std::int32_t height = (isVariation ? material.Variations[std::size_t(index)].Height : material.Decorations[std::size_t(index)].Height);
					// As large as it fits, on the bottom, as on the ground, or on the top
					float tile = std::floor(std::min(slot.W, slot.H) / float(std::max<std::int32_t>({ width, height, 1 })));
					Vector2f origin(std::floor(slot.X + (slot.W - tile * width) * 0.5f), std::floor(_kind == Kind::Hanging ? slot.Y : slot.Y + slot.H - tile * height));
					for (std::int32_t y = 0; y < height; y++) {
						for (std::int32_t x = 0; x < width; x++) {
							const TileRef& ref = tiles[std::size_t(y * width + x)];
							if (!ref.IsEmpty()) {
								DrawTile(painter, *tileMap, _session.GetDocument(), ref, ref.Flags, Rectf(origin.X + x * tile, origin.Y + y * tile, tile, tile), 1.0f, PaintLayer::Content);
							}
						}
					}
				}
			}

			bool AcceptsPointer() const override
			{
				return true;
			}

			bool UsesRightButton(Vector2f pos) const override
			{
				return (GetSlot(pos) >= 0);
			}

			bool OnPointerDown(const PointerEvent& event) override
			{
				std::int32_t slot = GetSlot(event.Pos);
				if (slot < 0) {
					return false;
				}
				if (event.Button == MouseButton::Right) {
					const TerrainMaterials::Entry* entry = GetSelected(_session, *_state);
					std::int32_t index = (entry != nullptr ? FindIndex(entry->Material, slot) : -1);
					if (index >= 0) {
						ChangeSelected(_session, *_state, [this, index](TerrainMaterial& material) {
							if (_kind == Kind::Variation) {
								material.Variations.erase(material.Variations.begin() + index);
							} else {
								material.Decorations.erase(material.Decorations.begin() + index);
							}
							return true;
						});
					}
					return false;
				}
				if (event.Button != MouseButton::Left) {
					return false;
				}
				static_assert(TerrainDecoration::MaxSize == TerrainVariation::MaxSize);
				std::int32_t width, height;
				SmallVector<TileRef, 0> tiles;
				if (!GetBrush(_session, TerrainDecoration::MaxSize, TerrainDecoration::MaxSize, _kind != Kind::Variation, width, height, tiles)) {
					return false;
				}
				ChangeSelected(_session, *_state, [&](TerrainMaterial& material) {
					std::int32_t index = FindIndex(material, slot);
					if (_kind == Kind::Variation) {
						if (index < 0) {
							index = std::int32_t(material.Variations.size());
							material.Variations.emplace_back().Chance = DefaultChance;
						}
						TerrainVariation& variation = material.Variations[std::size_t(index)];
						variation.Tiles = Death::move(tiles);
						variation.Width = width;
						variation.Height = height;
						return true;
					}
					TerrainDecoration& decoration = (index >= 0 ? material.Decorations[std::size_t(index)] : material.Decorations.emplace_back());
					decoration.Tiles = Death::move(tiles);
					decoration.Width = width;
					decoration.Height = height;
					decoration.IsHanging = (_kind == Kind::Hanging);
					return true;
				});
				return false;
			}

			bool OnWheel(const PointerEvent& event) override
			{
				const TerrainMaterials::Entry* entry = GetSelected(_session, *_state);
				std::int32_t slot = GetSlot(event.Pos), index = (entry != nullptr && slot >= 0 ? FindIndex(entry->Material, slot) : -1);
				if (_kind != Kind::Variation || index < 0 || event.Wheel.Y == 0.0f) {
					return false;
				}
				std::int32_t step = (event.Wheel.Y > 0.0f ? 1 : -1);
				ChangeSelected(_session, *_state, [index, step](TerrainMaterial& material) {
					std::int32_t& chance = material.Variations[std::size_t(index)].Chance;
					std::int32_t changed = std::clamp<std::int32_t>(chance + step, 1, 100);
					bool isChanged = (changed != chance);
					chance = changed;
					return isChanged;
				});
				return true;
			}

			StringView GetTooltip(Vector2f pos) const override
			{
				const TerrainMaterials::Entry* entry = GetSelected(_session, *_state);
				std::int32_t slot = GetSlot(pos), index = (entry != nullptr && slot >= 0 ? FindIndex(entry->Material, slot) : -1);
				switch (_kind) {
					case Kind::Hanging: _tooltip = _x("editor", "Things that hang from ceilings - click: tiles of the brush, up to 4 on a side - right button: remove it"); break;
					case Kind::Standing: _tooltip = _x("editor", "Things that stand on the ground - click: tiles of the brush, up to 4 on a side - right button: remove it"); break;
					default:
						// TRANSLATORS: Tooltip of tiles that are in the inside of terrain at random places, {} is how much of it they take
						_tooltip = (index >= 0 ? _fx("editor", "On {}% of the inside, at random places - click: tiles of the brush, up to 4 on a side - wheel: how much - right button: remove it", entry->Material.Variations[std::size_t(index)].Chance)
							: String(_x("editor", "Other tiles of the inside, at random places - click: tiles of the brush, up to 4 on a side")));
						break;
				}
				return _tooltip;
			}

		private:
			// How much of the inside a new variation takes in percent
			static constexpr std::int32_t DefaultChance = 10;

			IEditorContext& _session;
			std::shared_ptr<MaterialsState> _state;
			Kind _kind;
			mutable String _tooltip;

			std::int32_t GetSlotCount() const
			{
				return (_kind == Kind::Variation ? ShownVariations : TerrainMaterial::MaxDecorations);
			}

			// Index among all of the material, -1 if there's none in the slot
			std::int32_t FindIndex(const TerrainMaterial& material, std::int32_t slot) const
			{
				if (_kind == Kind::Variation) {
					return (slot < std::int32_t(material.Variations.size()) ? slot : -1);
				}
				for (std::size_t i = 0; i < material.Decorations.size(); i++) {
					if (material.Decorations[i].IsHanging == (_kind == Kind::Hanging) && slot-- == 0) {
						return std::int32_t(i);
					}
				}
				return -1;
			}

			Rectf GetSlotRect(std::int32_t index) const
			{
				float width = std::floor(Bounds.W / GetSlotCount());
				return Rectf(Bounds.X + width * index, Bounds.Y, width - 2.0f, Bounds.H);
			}

			std::int32_t GetSlot(Vector2f position) const
			{
				for (std::int32_t i = 0; i < GetSlotCount(); i++) {
					if (GetSlotRect(i).Contains(position)) {
						return i;
					}
				}
				return -1;
			}
		};

		/** A piece of terrain drawn with the material, with everything an outline can have */
		class MaterialPreview : public Element
		{
		public:
			static constexpr std::int32_t Columns = 13;
			static constexpr std::int32_t Rows = 7;

			MaterialPreview(IEditorContext& session, std::shared_ptr<MaterialsState> state)
				: _session(session), _state(Death::move(state)), _isEmpty(true), _revision(0), _selected(-1), _levelRevision(0)
			{
			}

			Vector2f Measure(const Context& context, Vector2f available) override
			{
				float scale = std::max(1.0f, std::floor(context.Px(1.0f)));
				return Vector2f(Columns * Size * scale * 0.75f, Rows * Size * scale * 0.75f);
			}

			void Draw(Painter& painter) override
			{
				painter.FillRect(Bounds, Colorf(0.06f, 0.06f, 0.14f, 1.0f), PaintLayer::Fill);
				Update();
				if (_texture != nullptr && !_isEmpty) {
					float scale = std::min(Bounds.W / float(Columns * Size), Bounds.H / float(Rows * Size));
					Vector2f size(Columns * Size * scale, Rows * Size * scale);
					Rectf rect(std::floor(Bounds.X + (Bounds.W - size.X) * 0.5f), std::floor(Bounds.Y + (Bounds.H - size.Y) * 0.5f), size.X, size.Y);
					painter.Image(*_texture, rect, Vector4f(1.0f, 0.0f, 1.0f, 0.0f), Colorf::White, -1, PaintLayer::Content);
				} else {
					painter.TextInRect(_x("editor", "Click the inside with tiles as the brush first"), Bounds, Theme::TextDim, Alignment::Center);
				}
			}

		private:
			IEditorContext& _session;
			std::shared_ptr<MaterialsState> _state;
			std::unique_ptr<Texture> _texture;
			bool _isEmpty;
			// What it was drawn of
			std::uint32_t _revision;
			std::int32_t _selected;
			std::uint32_t _levelRevision;

			void Update()
			{
				const TerrainMaterials& materials = _session.GetTerrainMaterials();
				const TerrainMaterials::Entry* entry = GetSelected(_session, *_state);
				if (_revision == materials.GetRevision() && _selected == _state->Selected && _levelRevision == _session.GetRevision()) {
					return;
				}
				_revision = materials.GetRevision();
				_selected = _state->Selected;
				_levelRevision = _session.GetRevision();
				_isEmpty = (entry == nullptr || entry->Material.IsEmpty());
				if (_isEmpty) {
					return;
				}

				// A level of its own, as large as the picture, only the tile sets and the palette are of the level
				const LevelDocument& level = _session.GetDocument();
				LevelDocument document;
				document.CreateNew(level.Properties.DefaultTileSet, level.DefaultTileCount, Vector2i(Columns, Rows));
				document.Flags = level.Flags;
				std::memcpy(document.LevelPalette, level.LevelPalette, sizeof(document.LevelPalette));
				document.ExtraTileSets = level.ExtraTileSets;
				document.DiffuseOverrides = level.DiffuseOverrides;
				document.MaskOverrides = level.MaskOverrides;

				TerrainData terrain;
				terrain.Materials.push_back(entry->Material);
				TerrainShape hill;
				hill.Layer = document.GetSpriteLayerIndex();
				hill.Material = 0;
				hill.Decorations = 60;
				auto addNode = [](TerrainShape& shape, float x, float y, Vector2f in = Vector2f(0.0f, 0.0f), Vector2f out = Vector2f(0.0f, 0.0f)) {
					TerrainNode& node = shape.Nodes.emplace_back(Vector2f(x, y));
					node.In = in;
					node.Out = out;
				};
				addNode(hill, -40.0f, 128.0f);
				addNode(hill, 64.0f, 128.0f, {}, Vector2f(48.0f, 0.0f));
				addNode(hill, 160.0f, 64.0f, Vector2f(-40.0f, 0.0f));
				addNode(hill, 224.0f, 64.0f);
				addNode(hill, 224.0f, 120.0f, {}, Vector2f(0.0f, 40.0f));
				addNode(hill, 288.0f, 168.0f, Vector2f(-36.0f, 0.0f), Vector2f(60.0f, 0.0f));
				addNode(hill, 456.0f, 96.0f, Vector2f(-60.0f, 0.0f));
				addNode(hill, 456.0f, 300.0f);
				addNode(hill, -40.0f, 300.0f);
				terrain.Shapes.push_back(Death::move(hill));
				TerrainShape island;
				island.Layer = document.GetSpriteLayerIndex();
				island.Material = 0;
				island.Decorations = 60;
				addNode(island, 264.0f, 48.0f, Vector2f(0.0f, 20.0f), Vector2f(0.0f, -24.0f));
				addNode(island, 330.0f, 20.0f, Vector2f(-30.0f, 0.0f), Vector2f(30.0f, 0.0f));
				addNode(island, 396.0f, 48.0f, Vector2f(0.0f, -24.0f), Vector2f(0.0f, 20.0f));
				addNode(island, 330.0f, 88.0f, Vector2f(30.0f, 0.0f), Vector2f(-30.0f, 0.0f));
				terrain.Shapes.push_back(Death::move(island));

				IEditorContext& session = _session;
				TerrainTiles tiles(document, [&session](StringView name) { return session.GetTileSetData(name); });
				TerrainRaster raster(tiles, document.GetSpriteLayerIndex(), terrain, [](Vector2i) { return TileRef{}; });
				constexpr std::int32_t Width = Columns * Size, Height = Rows * Size;
				SmallVector<std::uint32_t, 0> texels;
				texels.resize(std::size_t(Width) * std::size_t(Height), 0);
				auto image = std::make_unique<TerrainImage>();
				for (std::int32_t cy = 0; cy < Rows; cy++) {
					for (std::int32_t cx = 0; cx < Columns; cx++) {
						if (!raster.Draw(Vector2i(cx, cy), *image)) {
							continue;
						}
						image->MakeTrueColor(tiles.GetPalette());
						for (std::int32_t y = 0; y < Size; y++) {
							std::copy(&image->Pixels[y * Size], &image->Pixels[(y + 1) * Size], &texels[std::size_t(cy * Size + y) * Width + std::size_t(cx * Size)]);
						}
					}
				}
				if (_texture == nullptr) {
					_texture = std::make_unique<Texture>("EditorTerrainMaterial", Texture::Format::RGBA8, Width, Height);
					_texture->SetMinFiltering(SamplerFilter::Nearest);
					_texture->SetMagFiltering(SamplerFilter::Nearest);
					_texture->SetWrap(SamplerWrapping::ClampToEdge);
				}
				_texture->LoadFromTexels(reinterpret_cast<const std::uint8_t*>(texels.data()), 0, 0, Width, Height);
			}
		};
	}

	void ShowTerrainMaterialsDialog(IEditorContext& session)
	{
		Surface* surface = session.GetSurface();
		if (surface == nullptr) {
			return;
		}

		IEditorContext* s = &session;
		auto state = std::make_shared<MaterialsState>();
		auto* tool = static_cast<TerrainTool*>(session.GetTools().Get(EditorToolType::Ground));
		state->Selected = std::max<std::int32_t>(tool->GetMaterialIndex(), 0);
		// TRANSLATORS: Title of the dialog with the graphics terrain can be drawn with
		auto dialog = std::make_unique<Dialog>(_x("editor", "Terrain Materials"), true);
		Dialog* dialogPtr = dialog.get();
		auto* content = dialog->GetContent();

		{
			auto* row = content->Add<Stack>(Orientation::Horizontal, 2.0f);
			auto* materials = row->Add<Dropdown>([s, state]() {
				const TerrainMaterials& materials = s->GetTerrainMaterials();
				if (materials.GetEntries().empty()) {
					return String(s->GetSmartTiles().IsReady() ? _x("editor", "None") : _x("editor", "Learning..."));
				}
				return materials.GetLabel(std::clamp<std::int32_t>(state->Selected, 0, std::int32_t(materials.GetEntries().size()) - 1));
			}, [s, state](SmallVectorImpl<MenuEntry>& entries) {
				const TerrainMaterials& materials = s->GetTerrainMaterials();
				for (std::int32_t i = 0; i < std::int32_t(materials.GetEntries().size()); i++) {
					MenuEntry& entry = entries.emplace_back();
					entry.Label = materials.GetLabel(i);
					entry.IsChecked = [state, i]() { return (state->Selected == i); };
					entry.Execute = [state, i]() { state->Selected = i; };
				}
			});
			materials->Flex = 1.0f;
			auto* nameBox = row->Add<TextBox>();
			nameBox->Width = 100.0f;
			nameBox->Placeholder = _x("editor", "Name");
			nameBox->TextFunc = [s, state]() {
				const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
				return (entry != nullptr && entry->IsCustom ? entry->Material.Name : String());
			};
			nameBox->OnCommit = [s, state](StringView text) {
				String name = text.trimmed();
				const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
				if (name.empty() || entry == nullptr || name == entry->Material.Name) {
					return;
				}
				// Terrain is drawn again by the name of its material
				const SmallVector<TerrainMaterials::Entry, 0>& entries = s->GetTerrainMaterials().GetEntries();
				if (std::any_of(entries.begin(), entries.end(), [&name](const TerrainMaterials::Entry& other) { return (other.IsCustom && other.Material.Name == name); })) {
					s->ShowMessage(_x("editor", "Another material has this name already"));
					return;
				}
				ChangeSelected(*s, *state, [&name](TerrainMaterial& material) {
					material.Name = name;
					return true;
				});
			};
			// TRANSLATORS: Tooltip of the name of a material of terrain, {} is the name of a key
			nameBox->Tooltip = _fx("editor", "Name of the material, {} renames it", "Enter"_s);
			auto* add = row->Add<Button>(StringView(), EditorIcon::Plus, [s, state]() {
				SmallVector<TerrainMaterial, 0> materials;
				SmallVector<std::int32_t, 0> sources;
				GetCustom(*s, materials, sources);
				TerrainMaterial copy;
				std::int32_t source = -1;
				if (const TerrainMaterials::Entry* entry = GetSelected(*s, *state)) {
					copy = entry->Material;
					// Those made by hand are the first ones
					source = (entry->IsCustom ? std::int32_t(entry - s->GetTerrainMaterials().GetEntries().begin()) : -1);
				}
				copy.Name = TerrainMaterials::GetUnusedName(s->GetDocument(), materials);
				materials.push_back(Death::move(copy));
				sources.push_back(source);
				if (SaveCustom(*s, materials, sources)) {
					state->Selected = std::int32_t(materials.size()) - 1;
				}
			});
			add->Style = ButtonStyle::Flat;
			add->Tooltip = _x("editor", "Make a copy of the material that can be changed");
			auto* remove = row->Add<Button>(StringView(), EditorIcon::Delete, [s, state]() {
				const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
				if (entry == nullptr || !entry->IsCustom) {
					return;
				}
				SmallVector<TerrainMaterial, 0> materials;
				SmallVector<std::int32_t, 0> sources;
				GetCustom(*s, materials, sources);
				std::int32_t index = std::min<std::int32_t>(state->Selected, std::int32_t(materials.size()) - 1);
				materials.erase(materials.begin() + index);
				sources.erase(sources.begin() + index);
				if (SaveCustom(*s, materials, sources)) {
					state->Selected = std::max<std::int32_t>(index - 1, 0);
				}
			});
			remove->Style = ButtonStyle::Flat;
			remove->Tooltip = _x("editor", "Remove the material, terrain drawn with it stays as it is");
			remove->IsEnabledFunc = [s, state]() {
				const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
				return (entry != nullptr && entry->IsCustom);
			};
		}

		auto* status = content->Add<Label>(StringView(), Theme::TextDim);
		status->TextFunc = [s, state]() {
			SmartTileModel& model = s->GetSmartTiles();
			if (!model.IsReady()) {
				return String(_fx("editor", "Learning from the levels of the tile set - {}%", std::int32_t(model.GetProgress() * 100.0f)));
			}
			const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
			if (entry == nullptr) {
				return String(_x("editor", "No level tells how the tiles go together, make a material of tiles of the brush"));
			}
			return String(entry->IsCustom ? _x("editor", "Made by hand - click a part to take the tiles of the brush")
				: _x("editor", "Found in the levels - a change makes a copy of it"));
		};

		// The parts where they are on the ground, the inside in the middle
		{
			auto* parts = content->Add<Stack>(Orientation::Horizontal, Theme::Spacing);
			auto addSide = [&](TerrainMaterial::Side side, TerrainMaterial::Corner top, TerrainMaterial::Corner bottom) {
				auto* column = parts->Add<Stack>(Orientation::Vertical, Theme::Spacing);
				column->Add<CornerView>(session, state, top);
				column->Add<PartView>(session, state, side);
				column->Add<CornerView>(session, state, bottom);
			};
			addSide(TerrainMaterial::Left, TerrainMaterial::TopLeft, TerrainMaterial::BottomLeft);
			auto* middle = parts->Add<Stack>(Orientation::Vertical, Theme::Spacing);
			middle->Add<PartView>(session, state, TerrainMaterial::Top);
			middle->Add<PartView>(session, state, -1);
			middle->Add<PartView>(session, state, TerrainMaterial::Bottom);
			addSide(TerrainMaterial::Right, TerrainMaterial::TopRight, TerrainMaterial::BottomRight);
			auto* preview = parts->Add<MaterialPreview>(session, state);
			preview->Flex = 1.0f;
		}

		auto addBlocks = [&](BlocksView::Kind kind, StringView text) {
			auto* row = content->Add<Stack>(Orientation::Horizontal, Theme::Spacing);
			auto* label = row->Add<Label>(text, Theme::TextDim);
			label->Width = 74.0f;
			row->Add<BlocksView>(session, state, kind);
		};
		// TRANSLATORS: Label in the Terrain Materials dialog, tiles that are in the inside here and there instead of the usual ones
		addBlocks(BlocksView::Kind::Variation, _x("editor", "Variations"));
		// TRANSLATORS: Label in the Terrain Materials dialog, plants and other things that can stand on the ground
		addBlocks(BlocksView::Kind::Standing, _x("editor", "Decorations"));
		// TRANSLATORS: Label in the Terrain Materials dialog, plants and other things that can hang from ceilings
		addBlocks(BlocksView::Kind::Hanging, _x("editor", "Hanging"));

		{
			auto* row = content->Add<Stack>(Orientation::Horizontal, Theme::Spacing);
			auto addOverhang = [&](TerrainMaterial::Side side, StringView label, StringView tooltip) {
				row->Add<Label>(label, Theme::TextDim);
				auto* overhang = row->Add<NumberBox>([s, state, side]() {
					const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
					return (entry != nullptr ? float(entry->Material.Strips[side].Offset) : 0.0f);
				}, [s, state, side](float value, bool final) {
					if (final) {
						ChangeSelected(*s, *state, [side, value](TerrainMaterial& material) {
							TerrainStrip& strip = material.Strips[side];
							strip.Offset = std::clamp<std::int32_t>(std::int32_t(value), 0, std::max<std::int32_t>(strip.Rows * Size - 1, 0));
							return true;
						});
					}
				}, 0.0f, float(TerrainStrip::MaxRows * Size - 1));
				overhang->Width = 40.0f;
				overhang->Tooltip = tooltip;
			};
			// TRANSLATORS: Label in the Terrain Materials dialog, how many pixels of the surface stick out over the collision
			addOverhang(TerrainMaterial::Top, _x("editor", "Overhang"), _x("editor", "How many pixels of the surface stick out over the ground, as grass does, they aren't solid"));
			// TRANSLATORS: Label in the Terrain Materials dialog, how many pixels of a ceiling hang below its collision
			addOverhang(TerrainMaterial::Bottom, _x("editor", "Ceiling overhang"), _x("editor", "How many pixels of a ceiling hang down below it, as rocks and roots do, they aren't solid"));
			// TRANSLATORS: Label in the Terrain Materials dialog, the steepest angle in degrees an edge is a surface up to and not a wall
			row->Add<Label>(_x("editor", "Steepest surface"), Theme::TextDim);
			auto* angle = row->Add<NumberBox>([s, state]() {
				const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
				return (entry != nullptr ? float(entry->Material.MaxAngle) : float(TerrainMaterial::DefaultMaxAngle));
			}, [s, state](float value, bool final) {
				if (final) {
					ChangeSelected(*s, *state, [value](TerrainMaterial& material) {
						material.MaxAngle = std::int32_t(value);
						return true;
					});
				}
			}, 10.0f, 80.0f);
			angle->Width = 40.0f;
			angle->Tooltip = _x("editor", "Angle in degrees up to which an edge is a surface or a ceiling, a steeper one is a wall");
		}
		{
			auto* row = content->Add<Stack>(Orientation::Horizontal, Theme::Spacing);
			// TRANSLATORS: Label in the Terrain Materials dialog, how far the shadow of terrain falls on a wall behind it in pixels
			row->Add<Label>(_x("editor", "Shadow"), Theme::TextDim);
			auto* shadow = row->Add<NumberBox>([s, state]() {
				const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
				return (entry != nullptr ? float(entry->Material.Shadow) : 0.0f);
			}, [s, state](float value, bool final) {
				if (final) {
					ChangeSelected(*s, *state, [value](TerrainMaterial& material) {
						material.Shadow = std::int32_t(value);
						return true;
					});
				}
			}, 0.0f, float(TerrainMaterial::MaxShadow));
			shadow->Width = 40.0f;
			shadow->Tooltip = _x("editor", "How many pixels the shadow falls on a wall behind the terrain, down and to the right, 0 for none");
			// TRANSLATORS: Check box in the Terrain Materials dialog, tiles along the edges are in random order
			auto* random = row->Add<CheckBox>(_x("editor", "Random Edges"), [s, state]() {
				const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
				return (entry != nullptr && std::any_of(std::begin(entry->Material.Strips), std::end(entry->Material.Strips), [](const TerrainStrip& strip) { return (strip.Group > 0); }));
			}, [s, state](bool value) {
				ChangeSelected(*s, *state, [value](TerrainMaterial& material) {
					for (TerrainStrip& strip : material.Strips) {
						strip.Group = (value && strip.Length > 1 ? std::max<std::int32_t>(strip.Group, 1) : 0);
					}
					return true;
				});
			});
			random->Tooltip = _x("editor", "The tiles along the edges are in random order, not one after another");
			// TRANSLATORS: Check box in the Terrain Materials dialog, the material is a wall behind the player and not solid
			auto* background = row->Add<CheckBox>(_x("editor", "Background"), [s, state]() {
				const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
				return (entry != nullptr && entry->Material.IsBackground);
			}, [s, state](bool value) {
				ChangeSelected(*s, *state, [value](TerrainMaterial& material) {
					material.IsBackground = value;
					return true;
				});
			});
			background->Tooltip = _x("editor", "A wall behind the player, nothing of it is solid, and it's always behind the other terrain");
		}

		// TRANSLATORS: Button in the Terrain Materials dialog, terrain of the level drawn with the material before it was changed is drawn again
		auto* redraw = dialog->AddButton(_x("editor", "Redraw Terrain"), [s, state, tool]() {
			if (const TerrainMaterials::Entry* entry = GetSelected(*s, *state)) {
				std::int32_t count = tool->ReplaceMaterial(entry->Material);
				s->ShowMessage(count == 0 ? String(_x("editor", "No terrain of the level is drawn with another version of the material"))
					: String(_fnx("editor", "{} shape was drawn again", "{} shapes were drawn again", count, count)));
			}
		});
		redraw->Tooltip = _x("editor", "Terrain keeps the material it was drawn with, this draws it again with the material as it is now");
		redraw->IsEnabledFunc = [s, state]() {
			const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
			return (entry != nullptr && entry->IsCustom && !entry->Material.IsEmpty());
		};
		// TRANSLATORS: Button in the Terrain Materials dialog, new terrain is drawn with the material (verb)
		dialog->AddButton(_x("editor", "Use"), [s, state, tool]() {
			if (const TerrainMaterials::Entry* entry = GetSelected(*s, *state)) {
				tool->SetMaterial(entry->Material);
				s->GetTools().SetActive(EditorToolType::Ground);
			}
		}, true)->IsEnabledFunc = [s, state]() {
			const TerrainMaterials::Entry* entry = GetSelected(*s, *state);
			return (entry != nullptr && !entry->Material.IsEmpty());
		};
		dialog->OnCancel = [dialogPtr]() { dialogPtr->Close(); };

		ShowModeless(*surface, Death::move(dialog));
	}
}

#endif
