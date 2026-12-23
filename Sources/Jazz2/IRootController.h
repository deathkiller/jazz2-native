#pragma once

#include "../Main.h"
#include "LevelInitialization.h"
#include "Compatibility/ConversionProgress.h"
#include "../nCine/Primitives/Vector2.h"

#if defined(WITH_MULTIPLAYER)
#	include "Multiplayer/ServerInitialization.h"
#endif
#if defined(WITH_EDITOR)
#	include "Editor/EditorInitialization.h"
#endif

#include <Containers/Function.h>

using namespace Death::Containers;

namespace Jazz2
{
	/**
		@brief Base interface of a root controller
		
		Top-level application controller that owns the active state handler and drives transitions between them
		(main menu, levels), manages resumable state, exposes async invocation, and on supported builds connects to
		or hosts a multiplayer server.
	*/
	class IRootController
	{
	public:
		/** @brief State flags of root controller, supports a bitwise combination of its member values */
		enum class Flags {
			None = 0x00,									/**< None */

			IsInitialized = 0x01,							/**< The controller has been initialized */
			IsVerified = 0x02,								/**< The assets have been verified */
			IsPlayable = 0x04,								/**< The game is playable */

#if defined(DEATH_TARGET_ANDROID)
			HasExternalStoragePermission = 0x10,			/**< External storage permission has been granted */
			HasExternalStoragePermissionOnResume = 0x20,	/**< External storage permission should be checked on resume */
#endif
		};

		DEATH_PRIVATE_ENUM_FLAGS(Flags);

		/** @brief How the previous state handler showed the world, see @ref GetLastSceneView() */
		struct SceneViewInfo {
			/** @brief Height of the view the world was shown at, 0 if unknown */
			std::int32_t Height;
			/** @brief The largest size the world could be shown at, empty for the default one */
			nCine::Vector2i Bound;
		};

		/** @brief Creates a new instance */
		IRootController() { }
		virtual ~IRootController() { }

		IRootController(const IRootController&) = delete;
		IRootController& operator=(const IRootController&) = delete;

		/** @brief Invokes the specified callback asynchronously, usually at the end of current frame */
		virtual void InvokeAsync(Function<void()>&& callback) = 0;
		/** @overload */
		virtual void InvokeAsync(std::weak_ptr<void> reference, Function<void()>&& callback) = 0;
		/** @brief Sets current state handler to main menu */
		virtual void GoToMainMenu(bool afterIntro) = 0;
		/** @brief Sets current state handler to level described by @ref LevelInitialization */
		virtual void ChangeLevel(LevelInitialization&& levelInit) = 0;
		/** @brief Returns `true` if any resumable state exists */
		virtual bool HasResumableState() const = 0;
		/** @brief Resumes saved resumable state */
		virtual void ResumeSavedState() = 0;
		/** @brief Saves current state if it's resumable */
		virtual bool SaveCurrentStateIfAny() = 0;
		/**
		 * @brief Shows or hides the mouse cursor as the current state handler wants
		 *
		 * The cursor follows @ref IStateHandler::GetCursorPolicy(), which is asked again here --- a state handler
		 * calls this when what it wants changes.
		 */
		virtual void ApplyCursorPolicy() = 0;

#if defined(WITH_MULTIPLAYER)
		/**
		 * @brief Connects to a multiplayer server asynchronously
		 *
		 * If @p expectedServerId is set, as for a server from the public list, a server with another ID is refused.
		 */
		virtual void ConnectToServer(StringView endpoint, std::uint16_t defaultPort, StringView password = {}, const Uuid* expectedServerId = nullptr) = 0;
		/** @brief Creates a multiplayer server */
		virtual bool CreateServer(Multiplayer::ServerInitialization&& serverInit) = 0;
#endif
#if defined(WITH_ADMIN_PANEL) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Opens the administration of the server asynchronously, if the player has rights for it */
		virtual void OpenAdministration() {}
		/** @brief Shows what an admin of the server can do with a player of the level, @p pos is a part of the window */
		virtual void ShowPlayerAdministration(std::uint32_t playerActorId, Vector2f pos) {}
		/** @brief Returns the actor ID of the player whose menu is shown by the administration of the server, zero if there's none */
		virtual std::uint32_t GetAdministeredPlayer() const {
			return 0;
		}
		/** @brief Returns `true` if the pointer is over the administration of the server, not over the level */
		virtual bool IsPointerOverAdministration() const {
			return false;
		}
		/** @brief Returns `true` if the administration of the server is open, it keeps its data up-to-date itself then */
		virtual bool IsAdministrationOpen() const {
			return false;
		}
		/**
		 * @brief Returns `true` if the keyboard, or gamepads with @p byGamepad, belong to the administration of the server, not to the level
		 *
		 * As long as it's open, unless it's in a window of its own next to the game.
		 */
		virtual bool IsInputTakenByAdministration(bool byGamepad) const {
			return false;
		}
#endif
#if defined(WITH_EDITOR)
		/**
		 * @brief Opens the level editor asynchronously
		 *
		 * Goes back to the main menu with a message if the level can't be opened.
		 */
		virtual void OpenEditor(Editor::EditorInitialization&& editorInit) = 0;
#endif

		/** @brief Returns current state flags */
		virtual Flags GetFlags() const = 0;
		/** @brief Returns version of the latest update */
		virtual StringView GetNewestVersion() const = 0;
		/**
		 * @brief Returns progress of the initialization in the range 0-1, or -1 if there is nothing to show
		 *
		 * Converting the original game files is the one part of the first start that can take long enough to be
		 * worth showing, so the loading screen turns this into a progress bar. It's -1 whenever no conversion is
		 * running --- including before one has reported anything at all, so a loading screen that is shown for
		 * some other reason never shows a bar.
		 */
		virtual float GetInitializationProgress() const = 0;
		/**
		 * @brief Returns how the previous state handler showed the world
		 *
		 * A level whose view may be of another size eases from it to its own.
		 */
		virtual SceneViewInfo GetLastSceneView() const = 0;

		/**
		 * @brief Recreates level cache from `Source` directory
		 *
		 * @param progress	Reports how far the conversion has got, see @relativeref{Compatibility,ConversionProgress}
		 */
		virtual void RefreshCacheLevels(bool recreateAll, Compatibility::ConversionProgress progress = {}) = 0;
	};
}