#pragma once

#include "../../AnimState.h"
#include "../../ContentResolver.h"
#include "../../LevelInitialization.h"
#include "../../PlayerAction.h"
#include "../Alignment.h"
#include "../BlendMode.h"

#if defined(WITH_MULTIPLAYER)
#	include "../../Multiplayer/ServerInitialization.h"
#endif

#include <algorithm>

namespace Jazz2::UI::Menu
{
	class MenuSection;

	/**
		@brief Metrics of the menu layout that follow the size of the view

		The menu has a compact layout for the handhelds' 272-row views and a full one for 405 rows and more.
		Rather than switching between the two at a threshold (which left every size in between - a PS Vita
		at 60% rendering resolution is 326 rows - with the full layout's margins squeezed into far less room),
		the header, footer, title and logo metrics are blended between the two by how far the view is from
		one to the other. Sections whose structure differs between the layouts still switch at 300 rows.
	*/
	namespace MenuLayout
	{
		/** @brief Height at and below which the compact layout applies entirely */
		constexpr std::int32_t CompactHeight = 272;
		/** @brief Height at and above which the full layout applies entirely */
		constexpr std::int32_t FullHeight = 400;

		/** @brief Returns how far the view is from the compact layout towards the full one (0 to 1) */
		inline float GetTransition(Vector2i viewSize) {
			return std::clamp((viewSize.Y - CompactHeight) / float(FullHeight - CompactHeight), 0.0f, 1.0f);
		}
		/** @brief Blends a metric between its compact and full layout values for the given view */
		inline float Blend(float compact, float full, Vector2i viewSize) {
			return compact + (full - compact) * GetTransition(viewSize);
		}
		/** @brief Returns the distance of a section title (and the logo baseline) above the content bounds */
		inline float GetTitleOffset(Vector2i viewSize) {
			return Blend(12.0f, 30.0f, viewSize);
		}
	}

	/**
		@brief Changed preferences
		
		Identifies which categories of settings were modified in a menu section, so that the owning
		container can apply or persist only the affected groups such as audio, graphics, gameplay,
		language, control scheme or touch button layout. Supports a bitwise combination of its member
		values.
	*/
	enum class ChangedPreferencesType {
		None = 0x00,					/**< None */
		Audio = 0x01,					/**< Audio */
		Graphics = 0x02,				/**< Graphics */
		Gameplay = 0x04,				/**< Gameplay */
		Language = 0x08,				/**< Language */
		ControlScheme = 0x10,			/**< Control Scheme */
		TouchButtons = 0x20,			/**< Touch Buttons layout */
		MainMenu = 0x40,				/**< Main Menu */
		Layout = 0x80					/**< View layout (the rendering resolution), all sections are recreated as for a language change */
	};

	DEATH_ENUM_FLAGS(ChangedPreferencesType);

	/**
		@brief Base interface of a menu container
		
		Interface for the host that owns the stack of @ref MenuSection screens. It manages switching between and
		leaving sections, exposes the drawing, string measurement, input, and sound primitives that sections build on,
		and bridges to higher-level actions such as changing levels or connecting to multiplayer servers.
	*/
	class IMenuContainer
	{
		DEATH_RUNTIME_OBJECT();

	public:
#ifndef DOXYGEN_GENERATING_OUTPUT
		static constexpr std::uint16_t MainLayer = 600;
		static constexpr std::uint16_t ShadowLayer = 580;
		static constexpr std::uint16_t BackgroundLayer = 550;
		static constexpr std::uint16_t FontLayer = 700;
		static constexpr std::uint16_t FontShadowLayer = 620;
#endif

		virtual ~IMenuContainer() { }

		/** @brief Creates a section by type and switches to it */
		template<typename T, typename... Params>
		T* SwitchToSection(Params&&... args)
		{
			return static_cast<T*>(SwitchToSectionDirect(std::make_unique<T>(std::forward<Params>(args)...)));
		}

		/** @brief Switches to already created section */
		virtual MenuSection* SwitchToSectionDirect(std::unique_ptr<MenuSection> section) = 0;
		/** @brief Leaves current section */
		virtual void LeaveSection() = 0;
		/** @brief Returns the current section */
		virtual MenuSection* GetCurrentSection() const = 0;
		/** @brief Returns the next section after the top one */
		virtual MenuSection* GetUnderlyingSection() const = 0;
		/** @brief Changes current level */
		virtual void ChangeLevel(LevelInitialization&& levelInit) = 0;
		/** @brief Returns `true` if a saved state can be resumed */
		virtual bool HasResumableState() const = 0;
		/** @brief Resumes a saved state */
		virtual void ResumeSavedState() = 0;
#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Connects to a multiplayer server asynchronously, see @ref IRootController::ConnectToServer() */
		virtual void ConnectToServer(StringView endpoint, std::uint16_t defaultPort, const Uuid* expectedServerId = nullptr) = 0;
		/** @brief Creates a multiplayer server */
		virtual bool CreateServer(Jazz2::Multiplayer::ServerInitialization&& serverInit) = 0;
#endif
		/** @brief Applies changes to preferences */
		virtual void ApplyPreferencesChanges(ChangedPreferencesType type) = 0;
		/** @brief Shows or hides the mouse cursor as the current state handler wants, see @ref IRootController::ApplyCursorPolicy() */
		virtual void ApplyCursorPolicy() = 0;
		/** @brief Returns `true` if specified action is pressed */
		virtual bool ActionPressed(PlayerAction action) = 0;
		/** @brief Returns `true` if specified action is hit (newly pressed) */
		virtual bool ActionHit(PlayerAction action) = 0;

		/** @brief Returns viewport size of the menu */
		virtual Vector2i GetViewSize() const = 0;
		/** @brief Returns content bounds */
		virtual Recti GetContentBounds() const = 0;
		/** @brief Returns the part of the view that is shown, without the bars at its sides */
		virtual Recti GetVisibleBounds() const = 0;
#if defined(NCINE_HAS_TOUCH_CONTROLS)
		/**
		 * @brief Returns `true` if the menu is currently being driven by touch
		 *
		 * The same recently-touched rule the on-screen controls themselves appear under (see
		 * @relativeref{Jazz2::UI,HUD::OnTouchEvent()}), rather than whether the platform has a touchscreen at
		 * all - a desktop build is compiled with touch support and is nevertheless played with a gamepad.
		 */
		virtual bool IsTouchInputActive() const = 0;
#endif

		/** @brief Draws a textured element */
		virtual void DrawElement(AnimState state, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align,
			const Colorf& color, float scaleX = 1.0f, float scaleY = 1.0f, bool additiveBlending = false, bool unaligned = false) = 0;
		/** @overload */
		virtual void DrawElement(AnimState state, float x, float y, std::uint16_t z, Alignment align,
			const Colorf& color, Vector2f size, const Vector4f& texCoords, bool unaligned = false) = 0;
		/** @brief Draws a solid rectangle */
		virtual void DrawSolid(float x, float y, std::uint16_t z, Alignment align, Vector2f size, const Colorf& color, BlendMode blending = BlendMode::Normal) = 0;
		/** @brief Draws a textured rectangle */
		virtual void DrawTexture(const Texture& texture, float x, float y, std::uint16_t z, Alignment align, Vector2f size, const Colorf& color, bool unaligned = false) = 0;
		/** @brief Measures a string */
		virtual Vector2f MeasureString(StringView text, float scale = 1.0f, float charSpacing = 1.0f, float lineSpacing = 1.0f) = 0;
		/** @brief Draws a string with shadow */
		virtual void DrawStringShadow(StringView text, std::int32_t& charOffset, float x, float y, std::uint16_t z, Alignment align,
			const Colorf& color, float scale = 1.0f, float angleOffset = 0.0f, float varianceX = 4.0f, float varianceY = 4.0f,
			float speed = 0.4f, float charSpacing = 1.0f, float lineSpacing = 1.0f) = 0;
		/** @brief Draw a string with underglow and shadow */
		virtual void DrawStringGlow(StringView text, std::int32_t& charOffset, float x, float y, std::uint16_t z, Alignment align, const Colorf& color,
			float scale = 1.0f, float angleOffset = 0.0f, float varianceX = 4.0f, float varianceY = 4.0f,
			float speed = 0.4f, float charSpacing = 1.0f, float lineSpacing = 1.0f) = 0;
		/** @brief Plays a common sound effect */
		virtual void PlaySfx(StringView identifier, float gain = 1.0f) = 0;

		/** @{ @name Standard menu chrome painters */

		/** @brief Draws the standard dimmed background frame between the given top and bottom divider lines */
		void DrawMenuFrame(float centerX, float topLine, float bottomLine);
		/** @brief Draws a section title above the top divider line */
		void DrawMenuTitle(std::int32_t& charOffset, StringView text, float centerX, float topLine);
		/** @brief Draws a menu list item, animating the selected one with the elastic glow */
		void DrawMenuListItem(std::int32_t& charOffset, StringView text, float centerX, float y, bool selected, float animation, bool transparent = false);
		/** @brief Draws the `<` `>` selection arrows around a value row; `arrowSpacing` pushes them further out for wider values */
		void DrawMenuArrows(std::int32_t& charOffset, float centerX, float y, float animation, float arrowSpacing = 0.0f);
		/** @brief Draws a setting's current value (with `<` `>` arrows when `showArrows`) below its label; `arrowSpacing` pushes the arrows further out for wider values */
		void DrawMenuValue(std::int32_t& charOffset, StringView value, float centerX, float y, bool selected, bool readOnly, bool showArrows, float animation, float arrowSpacing = 0.0f);
		/** @brief Draws the scroll-edge fade glow at the given line */
		void DrawMenuEdgeGlow(float centerX, float y);

		/** @} */
	};
}