#pragma once

#if defined(WITH_ANGELSCRIPT) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "Common.h"
#include "../../UI/Canvas.h"

#include <algorithm>

namespace Jazz2
{
	class LevelHandler;
}

namespace Jazz2::Actors
{
	class ActorBase;
}

namespace Jazz2::Scripting::Legacy
{
	/**
		@brief Canvas of a level script that can draw something else for each view of the level

		All views are visited before any of them is drawn, so what's drawn into a canvas for a view would change what it
		drew for the view before. The first view draws into the canvas itself, each of the others into one of its own.
	*/
	class ScriptViewCanvas : public UI::Canvas
	{
	protected:
		ScriptViewCanvas()
			: _viewFrame(UINT32_MAX), _viewCount(0) {}

		/** @brief Returns the canvas for the view that is visited now, ready to be drawn into */
		UI::Canvas* BeginView(RenderQueue& renderQueue);

	private:
		SmallVector<std::unique_ptr<UI::Canvas>, 0> _viewCanvases;
		std::uint32_t _viewFrame;
		std::uint32_t _viewCount;
	};

	/** @brief Count of what a level script drew into the level, see @ref ScriptWorldCanvas::GetCounts() */
	struct WorldDrawCounts
	{
		/** @brief Sprites */
		std::size_t Sprites;
		/** @brief Rectangles */
		std::size_t Solids;
		/** @brief Tiles */
		std::size_t Tiles;
		/** @brief Texts */
		std::size_t Texts;
	};

	/**
		@brief Sprites and rectangles a level script draws in the level (`jjDrawSprite()` and the like)

		Attached to the scene of the level, so what's drawn is in the level, at the depth of a layer. The script draws in
		its updates, everything is drawn until the next update of the script clears it, as in JJ2+ where a draw lasts
		one frame.
	*/
	class ScriptWorldCanvas : public ScriptViewCanvas
	{
	public:
		/** @brief Frame of a sprite drawn in the level */
		struct SpriteDraw {
			/** @brief Graphics with the frame */
			Resources::GenericGraphicResource* Graphics;
			/** @brief Frame of the graphics */
			std::int32_t Cell;
			/** @brief Position of the hotspot */
			float X, Y;
			/** @brief Direction, `SPRITE::Direction` */
			std::int8_t Direction;
			/** @brief Scale, negative flips */
			float ScaleX, ScaleY;
			/** @brief Angle, 1024 is a full turn */
			std::int32_t Angle;
			/** @brief Sprite mode (`SPRITE::Mode`) and its parameter */
			std::uint32_t Mode;
			std::uint8_t Param;
			/** @brief Depth */
			std::uint16_t Z;
			/** @brief Palette offset a palette-indexed frame is drawn with, see @ref LevelScriptLoader::GetSpritePaletteOffset() */
			std::int32_t PaletteOffset;
			/** @brief Object the position is relative to, where it is when it's drawn, `nullptr` for the level */
			Actors::ActorBase* Anchor = nullptr;
			/** @brief Where the object was when the script drew it, set by @ref AddSprite() */
			Vector2f AnchorStart;
			/** @brief The frame is `transparent`, see @ref AnimationTables::ResolveFrame() */
			bool TranslucentFrame = false;
			/** @brief Length of a swinging vine drawn of the frame from the position down, 0 for a plain sprite */
			std::int32_t VineLength = 0;
			/** @brief Curvature of the swinging vine */
			std::int32_t VineCurvature = 0;
			/** @brief Only player that sees it, see @ref DrawPlayerID */
			std::int8_t PlayerID = -1;
		};

		/** @brief Rectangle of a color of the palette drawn in the level */
		struct SolidDraw {
			/** @brief Position and size */
			float X, Y, Width, Height;
			/** @brief Index of the color in the palette */
			std::uint8_t Color;
			/** @brief Sprite mode (`SPRITE::Mode`) and its parameter */
			std::uint32_t Mode;
			std::uint8_t Param;
			/** @brief Depth */
			std::uint16_t Z;
			/** @brief Angle in radians, turned about its center */
			float Angle = 0.0f;
			/** @brief Only player that sees it, see @ref DrawPlayerID */
			std::int8_t PlayerID = -1;
		};

		/** @brief Tile drawn in the level */
		struct TileDraw {
			/** @brief Tile map of the tile */
			Tiles::TileMap* TileMap;
			/** @brief Position of the top left corner */
			float X, Y;
			/** @brief Tile, as JJ2+ has it, and `TILE::Quadrant` */
			std::uint16_t Tile;
			std::uint8_t Quadrant;
			/** @brief Depth */
			std::uint16_t Z;
			/** @brief Only player that sees it, see @ref DrawPlayerID */
			std::int8_t PlayerID = -1;
		};

		/** @brief Text drawn in the level */
		struct TextDraw {
			/** @brief Text, as the font of the game has it */
			String Text;
			/** @brief Position where the script puts it */
			float X, Y;
			/** @brief Size, `STRING::Size` */
			std::uint32_t Size;
			/** @brief Color the font is drawn in */
			Colorf Color;
			/** @brief Depth */
			std::uint16_t Z;
			/** @brief Only player that sees it, see @ref DrawPlayerID */
			std::int8_t PlayerID = -1;
		};

		ScriptWorldCanvas()
			: DrawShift(Vector2f::Zero)
		{
			// Weather of hundreds of particles is drawn in a few commands
			BatchedDraws = true;
		}

		/** @brief Draws a sprite in the level until the next @ref Clear() */
		void AddSprite(SpriteDraw draw);
		/** @brief Draws a rectangle in the level until the next @ref Clear() */
		void AddSolid(SolidDraw draw) {
			if (_solids.size() >= MaxDraws) {
				return;
			}
			draw.X += DrawShift.X;
			draw.Y += DrawShift.Y;
			draw.PlayerID = DrawPlayerID;
			_solids.push_back(draw);
		}
		/** @brief Draws a tile in the level until the next @ref Clear() */
		void AddTile(TileDraw draw) {
			if (_tiles.size() >= MaxDraws) {
				return;
			}
			draw.X += DrawShift.X;
			draw.Y += DrawShift.Y;
			draw.PlayerID = DrawPlayerID;
			_tiles.push_back(draw);
		}
		/** @brief Draws text in the level until the next @ref Clear() */
		void AddText(TextDraw draw) {
			if (_texts.size() >= MaxDraws) {
				return;
			}
			draw.X += DrawShift.X;
			draw.Y += DrawShift.Y;
			draw.PlayerID = DrawPlayerID;
			_texts.push_back(Death::move(draw));
		}
		/** @brief Leaves the sprites that follow an object where they are, before the object is destroyed */
		void ReleaseAnchor(const Actors::ActorBase* actor);
		/**
		 * @brief Moves what's drawn by it, while a behavior of a bullet of a player of a client runs on the server
		 *
		 * The player is drawn where it was a moment ago (see @ref Actors::Player::GetDrawnPosOffset()), a sword it holds goes along.
		 */
		Vector2f DrawShift;
		/** @brief Only player that sees what's drawn by it from now on, as scripts know the player, -1 for everybody */
		std::int8_t DrawPlayerID = -1;
		/** @brief Script that draws, it knows the numbers of players */
		const LevelScriptLoader* Owner = nullptr;
		/** @brief Level whose views give the copy of the scene the sprites of `SPRITE::CHROMAKEY` are keyed against, see @ref OnDraw() */
		LevelHandler* EffectsOwner = nullptr;

		/** @brief Removes everything drawn */
		void Clear() {
			_sprites.clear();
			_solids.clear();
			_tiles.clear();
			_texts.clear();
		}
		/** @brief Returns how much was drawn since the last @ref Clear() */
		WorldDrawCounts GetCounts() const {
			return { _sprites.size(), _solids.size(), _tiles.size(), _texts.size() };
		}
		/** @brief Removes everything drawn since @ref GetCounts() returned @p counts */
		void Truncate(const WorldDrawCounts& counts) {
			_sprites.truncate(std::min(_sprites.size(), counts.Sprites));
			_solids.truncate(std::min(_solids.size(), counts.Solids));
			_tiles.truncate(std::min(_tiles.size(), counts.Tiles));
			_texts.truncate(std::min(_texts.size(), counts.Texts));
		}

		bool OnDraw(RenderQueue& renderQueue) override;

	private:
		// Of each kind until the next Clear(), a script can call the functions in an endless loop
		static constexpr std::size_t MaxDraws = 65536;

		SmallVector<SpriteDraw, 0> _sprites;
		SmallVector<SolidDraw, 0> _solids;
		SmallVector<TileDraw, 0> _tiles;
		SmallVector<TextDraw, 0> _texts;
	};

	/**
		@brief Where `onDrawLayer1()` to `onDrawLayer8()` of a level script draw

		Attached to the scene of the level, the functions are called whenever it's drawn for a view, so with the coordinates
		of each layer in that view, and what they draw is at the depth of the layer, in front of its tiles.
	*/
	class ScriptLayerCanvas : public ScriptViewCanvas
	{
	public:
		/** @brief Creates a new instance of a script */
		explicit ScriptLayerCanvas(LevelScriptLoader* owner)
			: _owner(owner)
		{
		}

		bool OnDraw(RenderQueue& renderQueue) override;

	private:
		LevelScriptLoader* _owner;
	};
}

#endif
