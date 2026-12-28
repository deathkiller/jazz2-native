// AssetPacker - converts original Jazz Jackrabbit 2 data into the layout a given platform loads.
//
// The game performs the same conversion on its first run (see GameEventHandler::RefreshCache), which stays
// the second, in-game way of doing it. This tool exists so the data can be prepared ahead of time - for the
// platforms that cannot convert anything themselves, and for build pipelines.

#include "CartridgeImage.h"
#include "ContentFilter.h"
#include "DiscImage.h"
#include "DosArchive.h"
#include "FontPacker.h"
#include "FormatVerifier.h"
#include "LevelText.h"
#include "ModuleConverter.h"
#include "N64Content.h"
#include "SpriteRepacker.h"
#include "TranslationFilter.h"
#include "XboxDiscImage.h"

#include "../../Main.h"
#include "../../Jazz2/ContentFileTypes.h"
#include "../../Jazz2/Compatibility/AssetConverter.h"
#include "../../Jazz2/Compatibility/J2vRecompressor.h"
#include "../../Jazz2/Compatibility/JJ2Anims.h"
#include "../../Jazz2/EventType.h"
#include "../../nCine/Base/Algorithms.h"

#include <Containers/Array.h>
#include <Containers/DateTime.h>
#include <Containers/SmallVector.h>
#include <Containers/String.h>
#include <Containers/StringUtils.h>
#include <Containers/StringConcatenable.h>
#include <Core/Logger.h>
#include <IO/FileSystem.h>
#include <Utf8.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#if defined(DEATH_TARGET_EMSCRIPTEN)
#	include <emscripten.h>

/** Version of the game this tool was built for, the page shows it when a conversion starts (see Web/assetpacker-worker.js) */
extern "C" EMSCRIPTEN_KEEPALIVE const char* GetGameVersion()
{
	return NCINE_VERSION;
}
#endif

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Trace;
using namespace Jazz2;

#define NCINE_VERSION_s DEATH_PASTE(NCINE_VERSION, _s)
#define NCINE_APP_NAME_s DEATH_PASTE(NCINE_APP_NAME, _s)
#define NCINE_GAMECUBE_GAME_ID_s DEATH_PASTE(NCINE_GAMECUBE_GAME_ID, _s)

namespace
{
	/**
		@brief Prints trace messages to the console

		The converters report their progress through the usual logging macros, which go nowhere without a sink
		attached - the game attaches the application itself. This prints plainly to stdout (errors to stderr),
		which is what a command-line tool wants.
	*/
	class ConsoleSink : public ITraceSink
	{
	protected:
		void OnTraceFlushed() override
		{
			std::fflush(stdout);
			std::fflush(stderr);
		}

		void OnTraceReceived(TraceLevel level, std::uint64_t timestamp, StringView threadId,
			StringView functionName, StringView content) override
		{
			static_cast<void>(timestamp);
			static_cast<void>(threadId);
			static_cast<void>(functionName);

			FILE* target = (level >= TraceLevel::Error ? stderr : stdout);
			if (level == TraceLevel::Warning) {
				std::fputs("Warning: ", target);
			} else if (level >= TraceLevel::Error) {
				std::fputs("Error: ", target);
			}
			std::fwrite(content.data(), 1, content.size(), target);
			std::fputc('\n', target);
			std::fflush(target);
		}
	};

	/** @brief What the output directory is going to be loaded by */
	enum class TargetProfile {
		/** @brief Desktop `Cache/` layout, including the index the game checks on startup */
		Desktop,
		/** @brief Staged `Content/` tree for the consoles, which cannot rewrite a cache of their own */
		Console,
		/** @brief Layout for the web build, likewise prepared entirely ahead of time */
		Emscripten
	};

	/** @brief How the cinematics end up in the output */
	enum class VideoHandling {
		/** @brief Not at all - the game reads the original files where they are */
		None,
		/** @brief Copied across unchanged */
		Copy,
		/**
			@brief Re-encoded into the container the game decodes cheaply

			The consoles whose CPU cannot inflate the original container inside a frame need this: it costs
			55-115 ms a frame on the Dreamcast against a 42 ms budget, and the PlayStation 2 - which also
			draws the cinematics at a quarter of their pixels, see @ref DefaultVideoDownscaleForProfile() -
			is in the same position, where the re-encoded one costs under a millisecond on either. The GameCube
			can inflate the original, but not the way it has to be read: its four streams are interleaved, and
			reading them from the disc as they are consumed made the intro take 61 s instead of 34. Everything
			else decodes the original perfectly well and is better off with the smaller file. Downscaling also
			requires it, since the frames have to be re-encoded either way.
		*/
		Recompress,
		/**
			@brief Encoded as full-motion video with the sound mixed in, for the Nintendo 64

			libdragon's decoder plays MPEG-1 with the RSP's help, which is the only way that console shows the
			cinematics at their own speed - and the video file is far smaller than the engine's container, which
			is what lets the ending fit on the cartridge at all. See @ref AssetPacker::N64Content.
		*/
		FullMotionVideo
	};

	/** @brief What the tool was asked to do */
	enum class Command {
		/** @brief Convert the original game data, which is what the tool exists for */
		Convert,
		/** @brief Pack an authored bitmap font into the file the game loads */
		PackFont,
		/** @brief Unpack a bitmap font back into the form it is authored in */
		UnpackFont,
		/** @brief Replace the palette indices of an image with the colors they stand for */
		ApplyPalette,
		/** @brief Resolve the colors of an image back to palette indices */
		ToIndices,
		/** @brief Re-encode one cinematic into the container the game plays, optionally downscaling it */
		RecompressVideo,
		/** @brief Translate one of the game's Galaxy Music System modules into a FastTracker II module */
		ConvertMusic,
		/** @brief Replace the game content of an already built console disc or ROM image */
		SwapDiscContent,
		/** @brief Make a bootable GameCube disc image out of the executable, its apploader and a content directory */
		CreateImage,
		/** @brief Check that every level and tile set in a directory is written back unchanged after being read, see @ref AssetPacker::FormatVerifier */
		VerifyFormats,
		/** @brief Write a level as text, for version control, see @ref AssetPacker::LevelText */
		LevelToText,
		/** @brief Make a level of its text again, see @ref AssetPacker::LevelText */
		TextToLevel,
		/** @brief Attack the readers of levels and tile sets with mutated files, see @ref AssetPacker::FormatVerifier::FuzzDirectory() */
		FuzzFormats
	};

	struct Options {
		Command Action = Command::Convert;
		String SourcePath;
		String TargetPath;
		/** @brief The source directory named by `--source=` instead of as a positional argument */
		String SourceOverride;
		/** @brief The game's own content directory named by `--content=`, wherever the originals are */
		String ContentOverride;
		/** @brief The profile named by `--target=`, empty if none was */
		String ProfileName;
		/** @brief Whether `--video-downscale=` was given, which overrides what the profile asks for */
		bool VideoDownscaleSet = false;
		TargetProfile Profile = TargetProfile::Desktop;
		/** @brief How much the cinematics are downscaled; 1 keeps their original resolution */
		std::int32_t VideoDownscale = 1;
		/** @brief What happens to the cinematics */
		VideoHandling Videos = VideoHandling::None;
		/** @brief Deploy every cinematic present, not just the two the game plays */
		bool AllVideos = false;
		/** @brief Convert only the levels the original game shipped */
		bool OriginalsOnly = false;
		/** @brief Convert only what the Shareware Demo shipped */
		bool SharewareOnly = false;
		/** @brief Skip the levels that belong to no episode */
		bool SkipNonEpisodeLevels = false;
		/** @brief Whether the tree is for the Nintendo 64, which gets its audio and cinematics in libdragon's formats */
		bool N64 = false;
		/** @brief Where libdragon's converters are, named by `--n64-tools=` (otherwise `N64_INST`) */
		String N64Tools;
		/** @brief Whether the sprite sheets and tilesets are written in LZ4, see @ref Compatibility::JJ2Anims::ImageCompression */
		bool Lz4Images = false;
		/** @brief Whether re-encoded cinematics get their frames in LZ4, see @ref ProfileUsesLz4Videos() */
		bool Lz4Videos = false;
		/** @brief Whether the translations keep the texts of the level editor, see @ref ProfileHasEditor() */
		bool HasEditor = true;
		/** @brief Whether every name in the tree is cut to 8.3, see @ref ProfileUsesShortNames() */
		bool ShortNames = false;
		/** @brief Whether the original files the level scripts read go into the tree, see @ref ProfileBundlesScriptSources() */
		bool ScriptSources = false;
		/** @brief The apploader named by `--apploader=`, which `create-image` puts on the disc */
		String ApploaderPath;
		/** @brief The game ID named by `--game-id=`, see @ref DefaultGameCubeGameId */
		String GameId;
		/** @brief The name the disc header carries, named by `--title=` */
		String Title;
		/** @brief What `fuzz-formats` does, named by `--iterations=`, `--seed=`, `--timeout=` and `--memory-limit=` */
		AssetPacker::FormatVerifier::FuzzOptions Fuzz;
		/** @brief Whether `verify-formats` also reads every level cut short, named by `--sweep-truncated` */
		bool SweepTruncated = false;
	};

	/** @brief Game ID of a GameCube disc when `--game-id=` names none, the one the game is built with (see @ref NCINE_GAMECUBE_GAME_ID) */
	constexpr StringView DefaultGameCubeGameId = NCINE_GAMECUBE_GAME_ID_s;

	/** @brief Name the GameCube disc header carries when `--title=` names none, the one the game is built with */
	constexpr StringView DefaultGameCubeTitle = NCINE_APP_NAME_s;

	/**
		@brief Where the original files, and optionally the game's own content, live under a given directory

		The source can be either a directory of original game files or a whole game installation, which keeps
		them in a `Source` subdirectory next to the `Content` the game ships and the `Cache` it converts into.
		Pointing the tool at the installation is the convenient thing to do, so it looks for both layouts.

		The two halves do not have to sit together, though, and outside an installation they usually do not ---
		a checkout has the game's content and no original data, and a copy of the original game is the other way
		round. `--content=` therefore names @ref ContentPath on its own, which is what lets a console tree be
		built from the two directories where they already are.
	*/
	struct SourceLayout {
		/** @brief Directory holding `Anims.j2a` and the rest of the original files */
		String OriginalsPath;
		/** @brief The game's own content directory, if one was found beside the originals or named explicitly */
		String ContentPath;
	};

	bool TryParseCommand(StringView value, Command& command)
	{
		if (value == "convert"_s) {
			command = Command::Convert;
		} else if (value == "pack-font"_s) {
			command = Command::PackFont;
		} else if (value == "unpack-font"_s) {
			command = Command::UnpackFont;
		} else if (value == "apply-palette"_s) {
			command = Command::ApplyPalette;
		} else if (value == "to-indices"_s) {
			command = Command::ToIndices;
		} else if (value == "recompress-video"_s) {
			command = Command::RecompressVideo;
		} else if (value == "convert-music"_s) {
			command = Command::ConvertMusic;
		} else if (value == "swap-content"_s) {
			command = Command::SwapDiscContent;
		} else if (value == "create-image"_s) {
			command = Command::CreateImage;
		} else if (value == "verify-formats"_s) {
			command = Command::VerifyFormats;
		} else if (value == "level-to-text"_s) {
			command = Command::LevelToText;
		} else if (value == "text-to-level"_s) {
			command = Command::TextToLevel;
		} else if (value == "fuzz-formats"_s) {
			command = Command::FuzzFormats;
		} else {
			return false;
		}
		return true;
	}

	/**
		@brief How far a platform's cinematics are downscaled when nothing asks for a particular factor

		A console that cannot show a 640x480 frame decodes three quarters of every one of them for nothing:
		the player caps the frame texture at the drawable and picks every n-th index back out, per frame, on
		the CPU. Doing it here instead costs the same picture and none of the work - the decoder then walks a
		quarter of the pixels, the player's downscale pass disappears, and the file that has to come off the
		disc is smaller as well.

		The PlayStation 2 gets 2: it reads its disc (or a USB drive, through a loader) on the same thread that
		draws, so the video has to stay small, and the filtered 320x240 it gets is drawn smoothly upscaled.
		The Dreamcast and the GameCube show 640x480 as it is, and read on a thread of their own, so they get
		the original resolution re-encoded (1); `--video-downscale=` is there for anyone who wants the trade
		on those consoles as well. Zero means the profile makes no choice and the videos are copied across as
		they are.
	*/
	std::int32_t DefaultVideoDownscaleForProfile(StringView value)
	{
		if (value == "ps2"_s) {
			return 2;
		}
		if (value == "dreamcast"_s || value == "gamecube"_s) {
			return 1;	// Re-encoded, but at the original resolution
		}
		return 0;
	}

	/**
		@brief Whether a target profile gets its sprite sheets and tilesets in LZ4

		The consoles that cannot convert on the device at all - their builds have no converter, and their tree
		is authored into the medium they boot from - so nothing but a tree made by this tool ever reaches
		them, and their builds carry an LZ4 decoder for it (`NCINE_WITH_LZ4`). The rest keep the game's own
		format, which every platform reads.
	*/
	bool ProfileUsesLz4Images(StringView value)
	{
		return (value == "n64"_s || value == "dreamcast"_s || value == "ps2"_s || value == "gamecube"_s);
	}

	/**
		@brief Whether a target profile gets the frames of its re-encoded cinematics in LZ4

		The delta commands of the game's own container spend a byte on every pixel that changes, so a busy scene
		at 640x480 needs more than a disc drive delivers: the ending of the original game comes to 1.8 MB a second
		for five seconds in a row. LZ4 takes about 40% off that, and its decoder - which these builds carry for
		the images anyway - costs little more than a copy (see @ref Jazz2::VideoFormat::CodecDeltaRleLz4).
	*/
	bool ProfileUsesLz4Videos(StringView value)
	{
		return (value == "dreamcast"_s || value == "gamecube"_s || value == "ps2"_s);
	}

	/**
		@brief Whether the build of the game for a target profile has the level editor

		The consoles that read all their content from a cartridge or a disc are built without it (see `WITH_EDITOR`),
		so the texts of its `editor` context are left out of their translations (see @ref AssetPacker::TranslationFilter)
		and what only it reads out of their tree (see @ref AssetPacker::ContentFilter). The generic `console` profile
		keeps them, as it doesn't say which console the tree is for.
	*/
	bool ProfileHasEditor(StringView value)
	{
		return !(value == "n64"_s || value == "dreamcast"_s || value == "ps2"_s || value == "gamecube"_s || value == "dos"_s ||
			value == "xbox"_s);
	}

	/**
		@brief Whether a target profile gets every name in its tree cut to 8.3

		MS-DOS cuts a longer name it is asked for to eight characters and three of the extension, so the game finds
		`Translations` as `TRANSLAT` there, but only if that is the name on the disk.
	*/
	bool ProfileUsesShortNames(StringView value)
	{
		return (value == "dos"_s);
	}

	/**
		@brief Whether a target profile gets the original files its level scripts read in its tree

		The game reads what a level script includes, the layers of other levels and the animations it loads from the
		files of the original game (see @ref BundleScriptSources()). Only MS-DOS runs the scripts without the original
		files next to the content.
	*/
	bool ProfileBundlesScriptSources(StringView value)
	{
		return (value == "dos"_s);
	}

	bool TryParseProfile(StringView value, TargetProfile& profile, std::int32_t& defaultVideoDownscale, bool& isN64, bool& lz4Images,
		bool& lz4Videos, bool& hasEditor)
	{
		defaultVideoDownscale = DefaultVideoDownscaleForProfile(value);
		isN64 = (value == "n64"_s);
		lz4Images = ProfileUsesLz4Images(value);
		lz4Videos = ProfileUsesLz4Videos(value);
		hasEditor = ProfileHasEditor(value);
		if (value == "desktop"_s) {
			profile = TargetProfile::Desktop;
		} else if (value == "console"_s || value == "dreamcast"_s || value == "wii"_s || value == "gamecube"_s ||
				value == "psp"_s || value == "ps2"_s || value == "n64"_s || value == "dos"_s || value == "xbox"_s) {
			// The consoles all consume the same staged tree, so they share one profile - only the cinematics
			// are decided per platform, so that is tracked separately
			profile = TargetProfile::Console;
		} else if (value == "emscripten"_s || value == "web"_s) {
			profile = TargetProfile::Emscripten;
		} else {
			return false;
		}
		return true;
	}

	void PrintUsage()
	{
		LOGI("Usage: AssetPacker [<command>] [<source>] <target> [options]");
		LOGI("");
		LOGI("  convert [<source directory>] <target directory>   (the default command)");
		LOGI("    <source directory>   Directory containing the original game files (Anims.j2a, *.j2l, *.j2t, ...),");
		LOGI("                         or a game installation that keeps them in a \"Source\" subdirectory - in which");
		LOGI("                         case its \"Content\" is copied to the target as well. May be given as");
		LOGI("                         --source= instead, leaving <target directory> the only positional argument");
		LOGI("    <target directory>   Directory the converted data is written to (created if needed)");
		LOGI("    --source=<dir>       The same directory as <source directory>, named explicitly");
		LOGI("    --content=<dir>      Directory holding the game's own content - the fonts, \"Animations\",");
		LOGI("                         \"Metadata\" and translations that are not derived from the original data,");
		LOGI("                         which is the repository's \"Content\". Overrides one found beside the");
		LOGI("                         originals, and is what makes a console or web tree self-contained when");
		LOGI("                         the two halves are not kept together");
		LOGI("    --target=<profile>   desktop (default) | console | dreamcast | wii | gamecube | psp | ps2 | n64 |");
		LOGI("                         dos | xbox | emscripten. dreamcast, ps2, gamecube and n64 get their sprite sheets and");
		LOGI("                         tilesets in LZ4, and dreamcast, gamecube and ps2 the frames of their");
		LOGI("                         re-encoded cinematics too, which only their builds decode. Their builds");
		LOGI("                         have no level editor either, so its texts are left out of the translations.");
		LOGI("                         dos has no editor too and gets every name cut to 8.3 (one that would be");
		LOGI("                         another file's gets an alias listed in LONGNAME.MAP), and the original");
		LOGI("                         files its level scripts read in \"Source\", which goes next to \"Content\".");
		LOGI("                         xbox is the same as console, only without the texts of the level editor");
		LOGI("    --n64-tools=<dir>    libdragon toolchain (or its \"bin\") for --target=n64, if N64_INST is not set.");
		LOGI("                         That profile stores the sound effects, the music and the cinematics in");
		LOGI("                         libdragon's formats, made with audioconv64, and videoconv64 with ffmpeg,");
		LOGI("                         where they are installed - and by the encoders built into the tool where");
		LOGI("                         not (if this build has them). \"builtin\" uses those even where libdragon's");
		LOGI("                         converters are installed");
		LOGI("    --video-downscale=N  Downscale cinematics by N (1-4); 1 keeps them at their original size.");
		LOGI("                         Cinematics are re-encoded for dreamcast, gamecube and ps2 (or any N > 1) and");
		LOGI("                         otherwise copied unchanged; desktop gets none, as the game reads the");
		LOGI("                         originals. A smaller video is filtered down and gets palettes of its");
		LOGI("                         own. Defaults to what the profile asks for - 2 for ps2, which draws it");
		LOGI("                         smoothly upscaled - and to 1 everywhere else");
		LOGI("    --originals-only     Convert only the episodes and levels the original game shipped");
		LOGI("    --shareware-only     Convert only what the Shareware Demo shipped (implies --originals-only)");
		LOGI("    --all-videos         Deploy every cinematic found, not just the two the game plays");
		LOGI("    --skip-non-episode-levels");
		LOGI("                         Convert only levels that belong to an episode");
		LOGI("");
		LOGI("  pack-font <source .png> <target .font>");
		LOGI("    Packs a grid image and the character list next to it into a single file. The list is read from");
		LOGI("    <source .png>.json, or from the binary <source .png>.font if there is no JSON next to the image");
		LOGI("  unpack-font <source .font> <target .png>");
		LOGI("    Unpacks a font back into a grid image and a character list, ready to be edited and packed again.");
		LOGI("    The list is written both as <target .png>.json, which is the one to edit, and as the binary");
		LOGI("    <target .png>.font");
		LOGI("  apply-palette <source .png> <target .png>");
		LOGI("    Replaces the palette indices of an image with the colors they stand for, so it can be edited");
		LOGI("  to-indices <source .png> <target .png>");
		LOGI("    Resolves the colors of an edited image back to the nearest palette indices");
		LOGI("  recompress-video <source .j2v> <target .j2v> [--video-downscale=N] [--target=<profile>]");
		LOGI("    Re-encodes one cinematic on its own; N defaults to 1, which keeps the original resolution, or");
		LOGI("    to what the profile asks for, which also decides whether the frames are written in LZ4");
		LOGI("  convert-music <source .j2b> <target .xm>");
		LOGI("    Translates one of the game's Galaxy Music System modules into a FastTracker II module");
		LOGI("  swap-content <source image> [<target image>] --content=<dir>");
		LOGI("    Replaces the \"Content\" directory of an already built console disc or ROM image with <dir>,");
		LOGI("    keeping its bootstrap and its executable exactly as they are - so the image can be given new game");
		LOGI("    data without the console toolchain it was built with. Reads a Dreamcast \".cdi\", a PlayStation 2");
		LOGI("    \".iso\", a GameCube \".iso\", an Xbox \".iso\", a Nintendo 64 \".z64\" and a \".zip\" of the MS-DOS");
		LOGI("    build; <dir> is a directory prepared by \"convert --target=dreamcast\", \"--target=ps2\",");
		LOGI("    \"--target=gamecube\", \"--target=xbox\", \"--target=n64\" or \"--target=dos\". The image");
		LOGI("    is rewritten in place if no target is given, and a \".cdi\" grows only if the new content does not fit");
		LOGI("    in the space the disc already has");
		LOGI("  swap-content <source image> [<target image>] --source=<dir> [--content=<dir>] [options]");
		LOGI("    The same, converting the original game files in --source= first, for the console the image is for");
		LOGI("    (a \".z64\" is n64, a \".cdi\" dreamcast, an image starting with a GameCube disc header gamecube,");
		LOGI("    one with the file system of the Xbox xbox, a ZIP archive with the MS-DOS build of the game dos,");
		LOGI("    anything else ps2, unless --target= says otherwise); --content= is then the game's own content, as");
		LOGI("    for \"convert\", and the options of \"convert\" apply");
		LOGI("    A ZIP archive of the MS-DOS build is told by the executable in it, the \"Content\" next to it is");
		LOGI("    replaced and everything else is taken over as it is");
		LOGI("  create-image <executable .dol> <target .iso> --content=<dir> --apploader=<file> [--target=gamecube]");
		LOGI("               [--game-id=<id>] [--title=<name>]");
		LOGI("    Makes a bootable GameCube disc image: an ISO 9660 volume with the executable and <dir> as \"Content\",");
		LOGI("    whose first 32 KB are the disc header and the apploader the console's boot ROM loads the executable");
		LOGI("    with (built by the GameCube target, see GameCubeApploader.c). --game-id= is the six characters of the");
		LOGI("    game and maker codes (default {}), --title= the name in the header (default \"{}\")",
			DefaultGameCubeGameId, DefaultGameCubeTitle);
		LOGI("  verify-formats <directory> [--sweep-truncated]");
		LOGI("    Reads every level and tile set in the game's own format under <directory> and writes it back into");
		LOGI("    memory, which has to give the same file byte for byte. Original JJ2 files are skipped.");
		LOGI("    --sweep-truncated also reads every file cut short at 76 places, none of which may be read as");
		LOGI("    something it isn't - which makes the check many times slower");
		LOGI("  level-to-text <source .j2l> <target .txt>");
		LOGI("    Writes a level of the game's own format as text, one thing on a line, so its versions can be compared");
		LOGI("    and merged by the usual tools. The text is checked to give the same level again before it's written");
		LOGI("  text-to-level <source .txt> <target .j2l>");
		LOGI("    Makes the level of such a text again, the same file byte for byte as the level it came from");
		LOGI("  fuzz-formats <directory> [<findings directory>] [--iterations=N] [--seed=N] [--timeout=seconds]");
		LOGI("               [--memory-limit=MB] [--focus-level-texts]");
		LOGI("    Attacks the readers with seeded random mutations of every level and tile set in the game's own format");
		LOGI("    under <directory>, also inside their compressed content. An input that crashes, asserts, hangs, asks");
		LOGI("    for too much memory or isn't written back the same is saved into <findings directory> (default");
		LOGI("    \"FuzzFindings\"). Given a single file instead, only runs it through the readers once, to reproduce one.");
		LOGI("    --focus-level-texts attacks only levels, each given a chunk of translated texts, and that chunk more");
	}

	/** @brief Works out everything the profile named by `--target=` implies */
	bool ResolveProfile(Options& options)
	{
		std::int32_t profileVideoDownscale = 0;
		if (!options.ProfileName.empty() &&
			!TryParseProfile(options.ProfileName, options.Profile, profileVideoDownscale, options.N64, options.Lz4Images, options.Lz4Videos,
				options.HasEditor)) {
			LOGE("Unknown target profile \"{}\"", options.ProfileName);
			return false;
		}
		options.ShortNames = ProfileUsesShortNames(options.ProfileName);
		options.ScriptSources = ProfileBundlesScriptSources(options.ProfileName);

		// A profile that names a downscale of its own supplies it unless the command line already did, so
		// "--target=ps2" alone produces what that console actually plays
		if (!options.VideoDownscaleSet && profileVideoDownscale > 0) {
			options.VideoDownscale = profileVideoDownscale;
		}

		// The desktop game finds the originals on its own, so nothing has to be done for it unless a downscale
		// was asked for; every other target needs them in the output tree
		if (options.N64) {
			// Where a cinematic cannot be encoded as video, it falls back to the engine's container at the size the
			// console displays (see the conversion below)
			options.Videos = VideoHandling::FullMotionVideo;
			if (!options.VideoDownscaleSet) {
				options.VideoDownscale = 2;
			}
		} else if (options.VideoDownscale > 1 || profileVideoDownscale > 0) {
			options.Videos = VideoHandling::Recompress;
		} else if (options.Profile != TargetProfile::Desktop) {
			options.Videos = VideoHandling::Copy;
		} else if (options.VideoDownscaleSet) {
			options.Videos = VideoHandling::Recompress;
		}
		return true;
	}

	bool ParseOptions(ArrayView<const StringView> args, Options& options)
	{
		std::size_t firstArgument = 1;
		if (args.size() > 1 && TryParseCommand(args[1], options.Action)) {
			firstArgument = 2;
		}

		for (std::size_t i = firstArgument; i < args.size(); i++) {
			StringView arg = args[i];
			if (arg.hasPrefix("--target="_s)) {
				options.ProfileName = arg.exceptPrefix("--target="_s);
			} else if (arg.hasPrefix("--source="_s)) {
				options.SourceOverride = arg.exceptPrefix("--source="_s);
			} else if (arg.hasPrefix("--content="_s)) {
				options.ContentOverride = arg.exceptPrefix("--content="_s);
			} else if (arg.hasPrefix("--video-downscale="_s)) {
				options.VideoDownscale = std::atoi(String(arg.exceptPrefix("--video-downscale="_s)).data());
				if (options.VideoDownscale < 1 || options.VideoDownscale > 4) {
					LOGE("Video downscale must be between 1 and 4");
					return false;
				}
				options.VideoDownscaleSet = true;
			} else if (arg == "--originals-only"_s) {
				options.OriginalsOnly = true;
			} else if (arg == "--shareware-only"_s) {
				options.SharewareOnly = true;
			} else if (arg == "--all-videos"_s) {
				options.AllVideos = true;
			} else if (arg == "--skip-non-episode-levels"_s) {
				options.SkipNonEpisodeLevels = true;
			} else if (arg.hasPrefix("--n64-tools="_s)) {
				options.N64Tools = arg.exceptPrefix("--n64-tools="_s);
			} else if (arg.hasPrefix("--apploader="_s)) {
				options.ApploaderPath = arg.exceptPrefix("--apploader="_s);
			} else if (arg.hasPrefix("--game-id="_s)) {
				options.GameId = arg.exceptPrefix("--game-id="_s);
			} else if (arg.hasPrefix("--title="_s)) {
				options.Title = arg.exceptPrefix("--title="_s);
			} else if (arg.hasPrefix("--iterations="_s)) {
				options.Fuzz.Iterations = std::max<std::int32_t>(std::atoi(String(arg.exceptPrefix("--iterations="_s)).data()), 1);
			} else if (arg.hasPrefix("--seed="_s)) {
				options.Fuzz.Seed = std::uint64_t(std::strtoull(String(arg.exceptPrefix("--seed="_s)).data(), nullptr, 10));
			} else if (arg.hasPrefix("--timeout="_s)) {
				options.Fuzz.TimeoutSeconds = std::max<std::int32_t>(std::atoi(String(arg.exceptPrefix("--timeout="_s)).data()), 1);
			} else if (arg.hasPrefix("--memory-limit="_s)) {
				options.Fuzz.MemoryLimitMegabytes = std::max<std::int32_t>(std::atoi(String(arg.exceptPrefix("--memory-limit="_s)).data()), 64);
			} else if (arg == "--focus-level-texts"_s) {
				options.Fuzz.FocusLevelTexts = true;
			} else if (arg == "--sweep-truncated"_s) {
				options.SweepTruncated = true;
			} else if (arg == "--help"_s || arg == "-h"_s) {
				return false;
			} else if (options.SourcePath.empty()) {
				options.SourcePath = arg;
			} else if (options.TargetPath.empty()) {
				options.TargetPath = arg;
			} else {
				LOGE("Unexpected argument \"{}\"", arg);
				return false;
			}
		}

		// `--source=` names exactly what the positional source argument does, so with it the target is the only
		// positional left and a lone one is that target. Giving both is a mistake rather than an override,
		// because there is no sensible reading in which the tool converts two different source directories.
		if (options.Action == Command::Convert && !options.SourceOverride.empty()) {
			if (options.TargetPath.empty()) {
				options.TargetPath = Death::move(options.SourcePath);
				options.SourcePath = String{};
			} else if (!options.SourcePath.empty()) {
				LOGE("A source directory and \"--source=\" were both given, which name the same thing");
				return false;
			}
		}

		if (!ResolveProfile(options)) {
			return false;
		}

		if (options.Action == Command::Convert) {
			return !options.TargetPath.empty() && (!options.SourcePath.empty() || !options.SourceOverride.empty());
		}
		if (options.Action == Command::CreateImage) {
			// The only kind of image there is no authoring tool for (see DiscImage::CreateGameCubeImage())
			if (!options.ProfileName.empty() && options.ProfileName != "gamecube"_s) {
				LOGE("\"create-image\" makes GameCube disc images only, not \"{}\" ones", options.ProfileName);
				return false;
			}
			if (options.ContentOverride.empty() || options.ApploaderPath.empty()) {
				LOGE("\"create-image\" needs the directory that is to become the content of the disc, named by \"--content=\", "
					"and the apploader, named by \"--apploader=\"");
				return false;
			}
			return !options.SourcePath.empty() && !options.TargetPath.empty();
		}
		if (options.Action == Command::VerifyFormats) {
			return !options.SourcePath.empty() && options.TargetPath.empty();
		}
		if (options.Action == Command::FuzzFormats) {
			if (options.TargetPath.empty()) {
				options.TargetPath = "FuzzFindings"_s;
			}
			return !options.SourcePath.empty();
		}
		// The only command that rewrites what it is given, so it is also the only one whose target is optional
		if (options.Action == Command::SwapDiscContent) {
			if (options.ContentOverride.empty() && options.SourceOverride.empty()) {
				LOGE("\"swap-content\" needs the directory that is to become the content of the disc, named by \"--content=\", "
					"or the original game files to convert into it, named by \"--source=\"");
				return false;
			}
			return !options.SourcePath.empty();
		}
		return !options.SourcePath.empty() && !options.TargetPath.empty();
	}

	/** @brief Locates `Anims.j2a`, or the shareware `AnimsSw.j2a`, in the specified directory */
	String FindAnimsFile(StringView path)
	{
		String result = fs::FindPathCaseInsensitive(fs::CombinePath(path, "Anims.j2a"_s));
		if (!fs::IsReadableFile(result)) {
			result = fs::FindPathCaseInsensitive(fs::CombinePath(path, "AnimsSw.j2a"_s));
		}
		return result;
	}

	/** @brief Works out whether the source is a directory of original files or a whole game installation */
	SourceLayout ResolveSourceLayout(StringView sourcePath)
	{
		SourceLayout layout;

		// An installation keeps the original files one level down, so that is where to look first - a directory
		// that has them at the top is taken as they are
		String nested = fs::FindPathCaseInsensitive(fs::CombinePath(sourcePath, "Source"_s));
		if (fs::DirectoryExists(nested) && fs::IsReadableFile(FindAnimsFile(nested))) {
			layout.OriginalsPath = Death::move(nested);

			String content = fs::FindPathCaseInsensitive(fs::CombinePath(sourcePath, "Content"_s));
			if (fs::DirectoryExists(content)) {
				layout.ContentPath = Death::move(content);
			}
		} else {
			layout.OriginalsPath = sourcePath;
		}

		return layout;
	}

	/**
		@brief Copies the game's own content, adding to whatever is already at the target

		What @ref AssetPacker::ContentFilter leaves out for the target isn't copied.

		@param packedDirectories	Entries of the top level that go into the package instead, so aren't copied either
		@param hasEditor			Whether the build the content is for has the level editor
		@param isTopLevel			Whether @p sourcePath is the root of the content
	*/
	bool CopyContentDirectory(StringView sourcePath, StringView targetPath, ArrayView<const StringView> packedDirectories,
		bool hasEditor, bool isTopLevel = true)
	{
		if (!fs::CreateDirectories(targetPath)) {
			return false;
		}

		bool success = true;
		for (auto item : fs::Directory(sourcePath)) {
			StringView itemName = fs::GetFileName(item);
			const bool isDirectory = fs::DirectoryExists(item);
			if (AssetPacker::ContentFilter::IsLeftOut(itemName, isDirectory, isTopLevel, hasEditor)) {
				continue;
			}
			bool packed = false;
			for (StringView packedDirectory : packedDirectories) {
				if (itemName == packedDirectory) {
					packed = true;
					break;
				}
			}
			if (packed) {
				continue;
			}

			String targetItem = fs::CombinePath(targetPath, itemName);
			if (isDirectory) {
				success &= CopyContentDirectory(item, targetItem, {}, hasEditor, false);
				continue;
			}

			if (!fs::Copy(item, targetItem)) {
				LOGW("Cannot copy \"{}\" to \"{}\"", item, targetItem);
				success = false;
			}
		}
		return success;
	}

	/** @brief Name of the list of long names of a tree cut to 8.3, which goes next to the executable, as `nCine::Backends::DosPlatform::LongNameMapFile` */
	constexpr StringView LongNameMapFile = "LONGNAME.MAP"_s;

	/** @brief A long name that MS-DOS can't cut to the name the file has in the tree, see @ref ShortenNames() */
	struct LongNameEntry {
		/** @brief Path relative to the root with the long names, in lowercase */
		String LongPath;
		/** @brief Path relative to the root with the names in the tree */
		String ShortPath;
	};

	/** @brief Returns `true` if MS-DOS accepts the character in a name */
	bool IsDosNameCharacter(char c)
	{
		return ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '!' ||
			c == '#' || c == '$' || c == '%' || c == '&' || c == '\'' || c == '(' || c == ')' || c == '@' || c == '^' || c == '`' ||
			c == '{' || c == '}' || c == '~');
	}

	/** @brief The characters MS-DOS accepts, the others replaced by an underscore */
	String ToDosNameCharacters(StringView value)
	{
		String result = value;
		for (char& c : result) {
			if (!IsDosNameCharacter(c)) {
				c = '_';
			}
		}
		return result;
	}

	/**
		@brief Renames everything in a directory tree to the 8.3 name MS-DOS cuts a longer name to

		A name that can't be told apart within 8.3 from one already there, or that MS-DOS can't express, gets a name
		of its own the way Windows makes them (`HH24_L~1.J2L`) and is listed in @p longNames, which go into
		@ref LongNameMapFile of the game directory --- the game finds the file by its long name through it (see
		`nCine::Backends::DosPlatform::LoadLongNameMap()`). The first of the names in alphabetical order keeps the name
		MS-DOS cuts it to.

		@param path			Directory to rename the content of
		@param longPath		The directory relative to the game directory with the long names, in lowercase
		@param shortPath	The directory relative to the game directory with the names in the tree
		@param longNames	Long names that don't lead to their files without the list
		@param separateTree	A directory of the top level that is left alone, a tree of its own (MS-DOS keeps its name)
	*/
	void ShortenNames(StringView path, StringView longPath, StringView shortPath, SmallVector<LongNameEntry, 0>& longNames, StringView separateTree = {})
	{
		struct Item {
			String Path;
			String ShortName;
			bool IsDirectory;
			bool NeedsAlias;
		};
		SmallVector<Item, 0> items;
		for (auto item : fs::Directory(path)) {
			if (!separateTree.empty() && fs::GetFileName(item) == separateTree) {
				continue;
			}
			items.push_back({ String(item), {}, fs::DirectoryExists(item), false });
		}
		std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
			return StringView(a.Path) < StringView(b.Path);
		});

		// The names MS-DOS cuts them to first, so that an alias never takes the name another file is found by
		SmallVector<String, 0> takenNames;
		if (!separateTree.empty()) {
			takenNames.emplace_back(StringUtils::lowercase(separateTree));
		}
		const auto isTaken = [&takenNames](StringView shortName) {
			String shortNameLower = StringUtils::lowercase(shortName);
			for (const String& takenName : takenNames) {
				if (takenName == shortNameLower) {
					return true;
				}
			}
			return false;
		};
		for (Item& item : items) {
			StringView name = fs::GetFileName(item.Path);

			// Up to 8 characters before the first dot and up to 3 after it, a directory has no extension
			StringView baseName = name, extension;
			StringView dot = name.find('.');
			if (!dot.empty()) {
				baseName = name.prefix(dot.begin());
				extension = name.suffix(dot.end());
			}
			item.ShortName = baseName.prefix(std::min<std::size_t>(baseName.size(), 8));
			if (!item.IsDirectory && !extension.empty()) {
				item.ShortName = item.ShortName + "."_s + extension.prefix(std::min<std::size_t>(extension.size(), 3));
			}

			bool usable = !baseName.empty() && !extension.contains('.') && !(item.IsDirectory && !extension.empty());
			for (char c : name) {
				if (c != '.' && !IsDosNameCharacter(c)) {
					usable = false;
				}
			}
			if (!usable || isTaken(item.ShortName)) {
				item.NeedsAlias = true;
			} else {
				takenNames.emplace_back(StringUtils::lowercase(item.ShortName));
			}
		}

		for (Item& item : items) {
			StringView name = fs::GetFileName(item.Path);
			if (item.NeedsAlias) {
				// The first characters of the name and a number after a tilde, the extension cut as usual
				StringView baseName = name, extension;
				if (!item.IsDirectory) {
					StringView dot = name.findLast('.');
					if (!dot.empty() && dot.begin() != name.begin()) {
						baseName = name.prefix(dot.begin());
						extension = name.suffix(dot.end());
					}
				}
				String base = ToDosNameCharacters(baseName);
				String extensionPart = (extension.empty() ? String() : String("."_s + ToDosNameCharacters(extension.prefix(std::min<std::size_t>(extension.size(), 3)))));
				String alias;
				for (std::int32_t number = 1; number < 10000; number++) {
					String suffix = String("~"_s + String(std::to_string(number).c_str()));
					alias = StringView(base).prefix(std::min<std::size_t>(base.size(), 8 - suffix.size())) + suffix + extensionPart;
					if (!isTaken(alias)) {
						break;
					}
				}
				takenNames.emplace_back(StringUtils::lowercase(alias));
				item.ShortName = Death::move(alias);
				LOGI("\"{}\" is named \"{}\", within 8.3 it would be another file", item.Path, item.ShortName);
			}
		}

		// Windows gives a long name a short one of its own, which may be the very name another item gets here, so the
		// items to rename take a temporary name first, there's no long name left in the directory then
		SmallVector<String, 0> currentPaths;
		currentPaths.reserve(items.size());
		for (Item& item : items) {
			String& currentPath = currentPaths.emplace_back(item.Path);
			if (item.ShortName == fs::GetFileName(item.Path)) {
				continue;
			}
			for (std::int32_t number = 1; number < 100000; number++) {
				String temporary = fs::CombinePath(path, String("~ap"_s + String(std::to_string(number).c_str()) + ".tmp"_s));
				if (!fs::Exists(temporary)) {
					if (fs::Move(item.Path, temporary)) {
						currentPath = Death::move(temporary);
					}
					break;
				}
			}
		}

		for (std::size_t i = 0; i < items.size(); i++) {
			Item& item = items[i];
			StringView name = fs::GetFileName(item.Path);
			String longItemPath = (longPath.empty() ? StringUtils::lowercase(name) : String(longPath + "/"_s + StringUtils::lowercase(name)));
			String shortItemPath = (shortPath.empty() ? item.ShortName : String(shortPath + "/"_s + item.ShortName));
			if (item.NeedsAlias) {
				longNames.push_back({ longItemPath, shortItemPath });
			}

			String shortItem = fs::CombinePath(path, item.ShortName);
			if (item.ShortName != name && !fs::Move(currentPaths[i], shortItem)) {
				LOGW("Cannot rename \"{}\" to \"{}\"", item.Path, shortItem);
				continue;
			}
			if (item.IsDirectory) {
				ShortenNames(shortItem, longItemPath, shortItemPath, longNames);
			}
		}
	}

	/** @brief Returns `true` if a file a level script names is one the game reads from the original files on MS-DOS */
	bool IsScriptSourceFile(StringView name)
	{
		// Not the music formats the MS-DOS build has no decoder for (OGG, MP3), nor the cinematics, nor tile sets, which the
		// scripts take from the converted ones (see Scripting::GetTileSetName())
		static constexpr StringView Extensions[] = {
			"asc"_s, "j2as"_s, "j2a"_s, "j2l"_s, "j2b"_s, "j2d"_s, "wav"_s, "it"_s, "xm"_s, "s3m"_s, "mod"_s, "png"_s, "bmp"_s, "txt"_s
		};
		StringView dot = name.findLast('.');
		if (dot.empty() || name.contains(".."_s) || name.contains(':') || name.hasPrefix('/') || name.hasPrefix('\\')) {
			return false;
		}
		String extension = StringUtils::lowercase(name.suffix(dot.end()));
		for (StringView knownExtension : Extensions) {
			if (extension == knownExtension) {
				return true;
			}
		}
		return false;
	}

	/** @brief Adds the files with an extension in a directory tree to a list */
	void CollectFiles(StringView path, StringView extension, SmallVector<String, 0>& files)
	{
		for (auto item : fs::Directory(path)) {
			if (fs::DirectoryExists(item)) {
				CollectFiles(item, extension, files);
			} else if (StringUtils::lowercase(fs::GetFileName(item)).hasSuffix(extension)) {
				files.emplace_back(item);
			}
		}
	}

	/**
		@brief Copies the original files the level scripts of a tree read into its `Source`

		The game takes what a script includes, the layers of other levels and the animations it loads from the files of
		the original game, which a tree for a target without them has to carry (see @ref ProfileBundlesScriptSources()).
		Every name of such a file in quotes in a script, or in a file it includes, is looked up among the original files,
		and so are the animation files of the original game, which `jjAnimSets[].load()` reads. A name in a comment is
		copied too, which costs only the space.
	*/
	void BundleScriptSources(StringView originalsPath, StringView outputPath)
	{
		SmallVector<String, 0> pending;
		CollectFiles(outputPath, ".j2as"_s, pending);
		if (pending.empty()) {
			return;
		}

		const String sourcePath = fs::CombinePath(outputPath, "Source"_s);
		SmallVector<String, 0> bundled;
		std::uint64_t bundledSize = 0;
		// Returns the original file if it has just been copied
		const auto bundle = [&](StringView name) -> String {
			String key = StringUtils::lowercase(name);
			for (const String& bundledName : bundled) {
				if (bundledName == key) {
					return {};
				}
			}
			String originalPath = fs::FindPathCaseInsensitive(fs::CombinePath(originalsPath, name));
			if (!fs::IsReadableFile(originalPath)) {
				return {};
			}
			// Music a level plays already is in the content, where the game looks first
			if (fs::IsReadableFile(fs::FindPathCaseInsensitive(fs::CombinePath({ outputPath, "Music"_s, fs::GetFileName(name) })))) {
				return {};
			}
			bundled.emplace_back(Death::move(key));
			String targetPath = fs::CombinePath(sourcePath, name);
			fs::CreateDirectories(fs::GetDirectoryName(targetPath));
			if (!fs::Copy(originalPath, targetPath)) {
				LOGW("Cannot copy \"{}\" to \"{}\"", originalPath, targetPath);
				return {};
			}
			bundledSize += std::uint64_t(fs::GetFileSize(originalPath));
			return originalPath;
		};

		LOGI("Copying the original files the level scripts read...");
		for (StringView name : { "Anims.j2a"_s, "AnimsSw.j2a"_s, "plus.j2a"_s, "Plus.j2d"_s }) {
			bundle(name);
		}
		while (!pending.empty()) {
			String scriptPath = pending.pop_back_val();
			auto s = fs::Open(scriptPath, FileAccess::Read);
			const std::int64_t size = s->GetSize();
			if (!s->IsValid() || size <= 0 || size > 16 * 1024 * 1024) {
				continue;
			}
			String text{NoInit, std::size_t(size)};
			if (s->Read(text.data(), size) != size) {
				continue;
			}

			// Every string in quotes on one line that names a file of a known kind
			for (std::size_t i = 0; i < text.size(); i++) {
				const char quote = text[i];
				if (quote != '"' && quote != '\'') {
					continue;
				}
				std::size_t end = i + 1;
				while (end < text.size() && text[end] != quote && text[end] != '\n' && end - i < 260) {
					end++;
				}
				if (end >= text.size() || text[end] != quote) {
					continue;
				}
				StringView name = StringView(text).slice(i + 1, end);
				i = end;
				if (!IsScriptSourceFile(name)) {
					continue;
				}
				String originalPath = bundle(name);
				String lowercaseName = StringUtils::lowercase(name);
				if (!originalPath.empty() && (lowercaseName.hasSuffix(".asc"_s) || lowercaseName.hasSuffix(".j2as"_s))) {
					// What it includes and names is needed too
					pending.push_back(Death::move(originalPath));
				}
			}
		}
		LOGI("{} original files the level scripts read are in \"{}\", {:.1f} MB", bundled.size(), sourcePath, bundledSize / (1024.0 * 1024.0));
	}

	/** @brief Writes the long names into @ref LongNameMapFile in a directory, a line each with the two paths separated by a colon */
	bool WriteLongNameMap(StringView path, SmallVectorImpl<LongNameEntry>& longNames)
	{
		if (longNames.empty()) {
			return true;
		}

		std::sort(longNames.begin(), longNames.end(), [](const LongNameEntry& a, const LongNameEntry& b) {
			return StringView(a.LongPath) < StringView(b.LongPath);
		});
		String mapPath = fs::CombinePath(path, LongNameMapFile);
		auto s = fs::Open(mapPath, FileAccess::Write);
		if (!s->IsValid()) {
			LOGE("Cannot create \"{}\"", mapPath);
			return false;
		}
		for (const LongNameEntry& entry : longNames) {
			// The game splits the line at the last colon, the short path never has one
			String line = entry.LongPath + ":"_s + entry.ShortPath + "\n"_s;
			s->Write(line.data(), std::int64_t(line.size()));
		}
		LOGI("{} names are listed in \"{}\"", longNames.size(), mapPath);
		return true;
	}

	/**
		@brief Renames everything in a tree to 8.3, and lists the long names that need it in @ref LongNameMapFile at its root

		The tree is the `Content` of the game directory, its `Source` (see @ref BundleScriptSources()) goes next to it there,
		and so does the list, which has the paths of both relative to the game directory.
	*/
	bool ShortenNames(StringView path)
	{
		SmallVector<LongNameEntry, 0> longNames;
		ShortenNames(path, "content"_s, "Content"_s, longNames, "Source"_s);
		String sourcePath = fs::CombinePath(path, "Source"_s);
		if (fs::DirectoryExists(sourcePath)) {
			ShortenNames(sourcePath, "source"_s, "Source"_s, longNames);
		}
		return WriteLongNameMap(path, longNames);
	}
	
	/** @brief Leaves the texts of the level editor out of the translations of a tree whose target has no editor */
	void RemoveEditorTranslations(StringView contentPath)
	{
		String translationsPath = fs::FindPathCaseInsensitive(fs::CombinePath(contentPath, "Translations"_s));
		if (!fs::DirectoryExists(translationsPath)) {
			return;
		}

		std::int32_t totalRemoved = 0, fileCount = 0;
		for (auto item : fs::Directory(translationsPath)) {
			if (StringUtils::lowercase(fs::GetExtension(item)) != "mo"_s) {
				continue;
			}
			std::int32_t removed = AssetPacker::TranslationFilter::RemoveContext(item, "editor"_s);
			if (removed < 0) {
				LOGW("Cannot read \"{}\" as a translation, it is kept as it is", item);
			} else if (removed > 0) {
				totalRemoved += removed;
				fileCount++;
			}
		}
		if (totalRemoved > 0) {
			LOGI("Left {} texts of the level editor out of {} translations", totalRemoved, fileCount);
		}
	}

	/**
		@brief Adds a directory tree to a package under the specified path

		A file the package already carries is left out --- the conversion runs first, so what the original data
		provides is what a path present in both resolves to, exactly as it does when the two are separate. A
		hand-made sprite sheet that a platform would have to split into pages is re-laid out on the way in (see
		@ref AssetPacker::SpriteRepacker).
	*/
	bool AddDirectoryToPak(PakWriter& pakWriter, StringView sourcePath, StringView targetPath)
	{
		bool success = true;
		for (auto item : fs::Directory(sourcePath)) {
			String targetItem = fs::CombinePath(targetPath, fs::GetFileName(item));
			if (fs::DirectoryExists(item)) {
				success &= AddDirectoryToPak(pakWriter, item, targetItem);
				continue;
			}

			if (pakWriter.FileExists(targetItem)) {
				continue;
			}

			auto s = fs::Open(item, FileAccess::Read);
			if (s->IsValid() && fs::GetExtension(item) == "aura"_s) {
				// A sheet in LZ4 is stored as it is, compressing it again would only put an inflate in front of
				// the decoder it was chosen for (see JJ2Anims::ImageCompression)
				const bool lz4 = (Compatibility::JJ2Anims::PreferredImageCompression == Compatibility::JJ2Anims::ImageCompression::Lz4);
				const PakPreferredCompression sheetCompression = (lz4 ? PakPreferredCompression::None : PakPreferredCompression::Deflate);
				MemoryStream repacked(16384);
				bool rewritten = AssetPacker::SpriteRepacker::TryRepack(*s, repacked, item);
				if (!rewritten && lz4) {
					s->Seek(0, SeekOrigin::Begin);
					rewritten = AssetPacker::SpriteRepacker::TryConvertToLz4(*s, repacked, item);
				}
				if (rewritten) {
					repacked.Seek(0, SeekOrigin::Begin);
					if (!pakWriter.AddFile(repacked, targetItem, sheetCompression)) {
						LOGW("Cannot add \"{}\" to the package", item);
						success = false;
					}
					continue;
				}
				s->Seek(0, SeekOrigin::Begin);
			}
			if (!s->IsValid() || !pakWriter.AddFile(*s, targetItem, PakPreferredCompression::Deflate)) {
				LOGW("Cannot add \"{}\" to the package", item);
				success = false;
			}
		}
		return success;
	}

	/**
		@brief Writes the index the desktop game checks before deciding to reconvert

		Deliberately not written for the other profiles: the consoles and the web build never rewrite their
		data, and an index there would only invite the game to try.
	*/
	void WriteCacheDescriptor(StringView path, std::int64_t animsModified)
	{
		// Must stay identical to GameEventHandler::WriteCacheDescriptor - the game compares every field and
		// reconverts everything if any of them disagrees, including the event count and the build version
		constexpr std::uint64_t currentVersion = nCine::parseVersion(NCINE_VERSION_s);

		auto so = fs::Open(path, FileAccess::Write);
		so->WriteValueAsLE<std::uint64_t>(0x2095A59FF0BFBBEF);	// Signature
		so->WriteValue<std::uint8_t>(ContentFileType::CacheIndex);
		so->WriteValueAsLE<std::uint16_t>(Compatibility::JJ2Anims::CacheVersion);
		so->WriteValue<std::uint8_t>(0x00);	// Flags
		so->WriteValueAsLE<std::int64_t>(animsModified);
		so->WriteValueAsLE<std::uint16_t>(std::uint16_t(EventType::Count));
		so->WriteValueAsLE<std::uint64_t>(currentVersion);
	}
}

namespace
{
	/** @brief Converts the original game data the options name, which is what the tool exists for */
	bool ConvertGameData(const Options& options)
	{
		// `--source=` and the positional argument name the same thing, so both go through the same resolution
		// and a whole game installation is recognized either way
		StringView sourcePath = (options.SourceOverride.empty()
			? StringView(options.SourcePath)
			: StringView(options.SourceOverride));
		if (!fs::DirectoryExists(sourcePath)) {
			LOGE("Source directory \"{}\" does not exist", sourcePath);
			return false;
		}

		SourceLayout layout = ResolveSourceLayout(sourcePath);
		String animsPath = FindAnimsFile(layout.OriginalsPath);
		if (!fs::IsReadableFile(animsPath)) {
			LOGE("Cannot find \"Anims.j2a\" in \"{}\" or in its \"Source\" subdirectory. Make sure a supported Jazz Jackrabbit 2 version is present there.", sourcePath);
			return false;
		}

		// An explicit content directory wins over one found beside the originals, which is what allows the two
		// halves to be kept where they already are - a checkout's "Content" beside a copy of the original game
		if (!options.ContentOverride.empty()) {
			if (!fs::DirectoryExists(options.ContentOverride)) {
				LOGE("Content directory \"{}\" does not exist", options.ContentOverride);
				return false;
			}
			layout.ContentPath = options.ContentOverride;
		}

		// Producing a tree that is loaded as it is and has none of the game's own content is not an error
		// anywhere downstream - it converts, it writes, and the result cannot draw so much as a menu - so it is
		// worth saying out loud here, which is the only place that knows both halves were expected
		if (layout.ContentPath.empty() && options.Profile != TargetProfile::Desktop) {
			LOGW("No game content directory was found beside the original files, so the output will have no fonts, "
				"no \"Metadata\" and no translations. Pass \"--content=<dir>\" to point at the game's own \"Content\".");
		}

		// The desktop game keeps the converted data in a "Cache" subdirectory and looks for it there; the other
		// profiles are consumed as a prepared content tree, so they are written directly into the target
		String outputPath = (options.Profile == TargetProfile::Desktop
			? String(fs::CombinePath(options.TargetPath, "Cache"_s))
			: options.TargetPath);
		fs::CreateDirectories(outputPath);

		LOGI("Converting \"{}\" to \"{}\"...", layout.OriginalsPath, outputPath);

		// The two directories the game reads through the package layer go inside the package instead of next to
		// it, which is one file to open rather than a few hundred - the difference a console actually pays for.
		// Everything else the tree carries is read as a loose file and has to stay one.
		static const StringView PackedContentDirectories[] = { "Animations"_s, "Metadata"_s };

		// The game's own content (fonts, animations, metadata, translations) is not derived from anything in the
		// original data, so a target that has to be self-contained needs it carried over alongside
		const bool selfContained = (!layout.ContentPath.empty() && options.Profile != TargetProfile::Desktop);
		if (selfContained) {
			LOGI("Copying \"{}\"...", layout.ContentPath);
			CopyContentDirectory(layout.ContentPath, outputPath, PackedContentDirectories, options.HasEditor);
			if (!options.HasEditor) {
				RemoveEditorTranslations(outputPath);
			}
		}

		// A tree that is loaded as it is gets the package name the game recognizes as "already converted", so it
		// never tries to rebuild a cache of its own from original files that are not deployed with it
		StringView packageName = (options.Profile == TargetProfile::Desktop
			? Compatibility::AssetConverter::SourcePackage
			: Compatibility::AssetConverter::PrebakedPackage);

		if (options.Lz4Images) {
#if defined(WITH_LZ4)
			Compatibility::JJ2Anims::PreferredImageCompression = Compatibility::JJ2Anims::ImageCompression::Lz4;
			LOGI("Sprite sheets and tilesets are written in LZ4");
#else
			LOGW("This build of the tool has no LZ4, so the sprite sheets and tilesets are written in the game's own format");
#endif
		}

		// The Nintendo 64 keeps its sound effects out of the package (see AssetPacker::N64Content), and a package
		// with a hash index cannot be listed afterwards - so for that console everything is written into a
		// temporary one with a name index first and split into the real one at the end
		AssetPacker::N64Content::Tools n64Tools;
		String n64TempPath, n64TempPak;
		if (options.N64) {
			if (!AssetPacker::N64Content::FindTools(options.N64Tools, n64Tools)) {
				LOGE("The n64 profile needs libdragon's audioconv64 - pass \"--n64-tools=<dir>\" or set N64_INST");
				return false;
			}
			if (!n64Tools.CanEncodeVideo) {
				LOGW("videoconv64, ffmpeg or ffprobe is missing, so the cinematics will not be encoded as video");
			} else if (!n64Tools.BuiltIn && n64Tools.VideoConv.empty()) {
				LOGI("videoconv64, ffmpeg or ffprobe is missing, so the cinematics are encoded by the tool itself");
			}
			n64TempPath = fs::CombinePath(outputPath, AssetPacker::ContentFilter::N64TempDirectory);
			fs::RemoveDirectoryRecursive(n64TempPath);
			fs::CreateDirectories(n64TempPath);
			n64TempPak = fs::CombinePath(n64TempPath, "Content.pak"_s);
		}
		const String pakPath = (options.N64 ? n64TempPak : String(fs::CombinePath(outputPath, packageName)));

		PakWriter pakWriter(pakPath, !options.N64);
		if (!pakWriter.IsValid()) {
			LOGE("Cannot open \"{}\" for writing", pakPath);
			return false;
		}

		Compatibility::JJ2Version version;
		if (Compatibility::AssetConverter::ConvertSourceAssets(animsPath, layout.OriginalsPath, pakWriter, version) ==
				Compatibility::AssetConverter::Result::UnsupportedVersion) {
			LOGE("Provided Jazz Jackrabbit 2 version is not supported");
			return false;
		}

		// Added after the conversion, so a path both of them have resolves to what the original data provided,
		// which is what it does when the two are kept apart
		if (selfContained) {
			for (StringView packedDirectory : PackedContentDirectories) {
				String packedPath = fs::CombinePath(layout.ContentPath, packedDirectory);
				if (fs::DirectoryExists(packedPath)) {
					LOGI("Packing \"{}\"...", packedPath);
					AddDirectoryToPak(pakWriter, packedPath, packedDirectory);
				}
			}
		}

		pakWriter.Finalize();

		if (options.N64) {
			PakWriter finalPak(fs::CombinePath(outputPath, packageName), true);
			if (!finalPak.IsValid() || !AssetPacker::N64Content::SplitPackage(n64TempPak, finalPak, outputPath, n64TempPath, n64Tools)) {
				LOGE("Cannot prepare the sound effects for the Nintendo 64");
				return false;
			}
			finalPak.Finalize();
		}

		SmallVector<String, 0> skippedLevels;
		Compatibility::AssetConverter::ConversionOptions conversionOptions;
		conversionOptions.OriginalsOnly = options.OriginalsOnly;
		conversionOptions.SharewareOnly = options.SharewareOnly;
		conversionOptions.SkipNonEpisodeLevels = options.SkipNonEpisodeLevels;
		// The desktop game reads music from its own content directory, not from the cache this writes
		conversionOptions.CopyUsedMusic = (options.Profile != TargetProfile::Desktop);
		conversionOptions.SkippedLevels = &skippedLevels;
		Compatibility::AssetConverter::ConvertLevels(layout.OriginalsPath, outputPath, true, conversionOptions);

		if (!skippedLevels.empty()) {
			// Listed rather than only counted, because the list of levels the original game shipped is maintained
			// by hand and this is how a name missing from it shows up
			LOGI("{} levels were skipped:", skippedLevels.size());
			for (String& levelName : skippedLevels) {
				LOGI("  {}", levelName);
			}
		}

		if (options.Videos != VideoHandling::None) {
			// Only the first two are ever played (see the Cinematics handlers in Main.cpp); "Logo" is in the
			// original data but nothing asks for it, so it is left out unless everything was asked for
			static const StringView everyVideo[] = { "Intro"_s, "Ending"_s, "Logo"_s };
			const ArrayView<const StringView> videoNames = ArrayView<const StringView>(everyVideo)
				.prefix(options.AllVideos ? arraySize(everyVideo) : 2);

			String cinematicsPath = fs::CombinePath(outputPath, "Cinematics"_s);
			fs::CreateDirectories(cinematicsPath);

			if (options.Videos == VideoHandling::FullMotionVideo) {
				LOGI("Encoding cinematics as full-motion video...");
			} else if (options.Videos == VideoHandling::Recompress) {
				LOGI("Recompressing cinematics...");
			} else {
				LOGI("Copying cinematics...");
			}

			for (StringView name : videoNames) {
				String videoPath = fs::FindPathCaseInsensitive(fs::CombinePath(layout.OriginalsPath, String(name + ".j2v"_s)));
				if (!fs::IsReadableFile(videoPath)) {
					continue;
				}

				// The player looks the files up in lower case
				String targetVideoPath = fs::CombinePath(cinematicsPath, StringUtils::lowercase(name + ".j2v"_s));
				if (options.Videos == VideoHandling::FullMotionVideo) {
					if (AssetPacker::N64Content::ConvertCinematic(name, layout.OriginalsPath, outputPath, n64TempPak,
							fs::CombinePath(outputPath, "Music"_s), n64TempPath, n64Tools)) {
						continue;
					}
					// The engine's own container is the fallback, at the size the console shows it
					LOGW("Deploying \"{}\" in the engine's own format instead", name);
					if (!Compatibility::J2vRecompressor::Recompress(videoPath, targetVideoPath, options.VideoDownscale)) {
						LOGW("Cannot recompress \"{}\", skipping it", videoPath);
					}
				} else if (options.Videos == VideoHandling::Recompress) {
					if (!Compatibility::J2vRecompressor::Recompress(videoPath, targetVideoPath, options.VideoDownscale, options.Lz4Videos)) {
						LOGW("Cannot recompress \"{}\", skipping it", videoPath);
					}
				} else if (!fs::Copy(videoPath, targetVideoPath)) {
					LOGW("Cannot copy \"{}\", skipping it", videoPath);
				}
			}
		}

		if (options.N64) {
			// After the cinematics, which mix the original music into their soundtracks
			AssetPacker::N64Content::ConvertMusic(fs::CombinePath(outputPath, "Music"_s), n64TempPath, n64Tools);
			fs::RemoveDirectoryRecursive(n64TempPath);
		}

		if (options.Profile == TargetProfile::Desktop) {
			WriteCacheDescriptor(fs::CombinePath(outputPath, "Source.idx"_s),
				fs::GetLastModificationTime(animsPath).ToUnixMilliseconds());
		}

		if (options.ScriptSources) {
			BundleScriptSources(layout.OriginalsPath, outputPath);
		}

		if (options.ShortNames) {
			LOGI("Cutting names to 8.3...");
			if (!ShortenNames(outputPath)) {
				return false;
			}
		}

		return true;
	}

	/** @brief Replaces the content of a cartridge, a disc image or a ZIP archive of the MS-DOS build, whichever it is */
	bool SwapContentOfImage(StringView sourcePath, StringView targetPath, StringView contentPath, bool dosArchive)
	{
		if (dosArchive) {
			return AssetPacker::DosArchive::SwapContent(sourcePath, targetPath, contentPath);
		}
		if (AssetPacker::DosArchive::IsZipArchive(sourcePath)) {
			LOGE("\"{}\" is a ZIP archive, but it does not contain the MS-DOS build of the game", fs::GetFileName(sourcePath));
			return false;
		}
		if (AssetPacker::CartridgeImage::IsCartridgeImage(sourcePath)) {
			return AssetPacker::CartridgeImage::SwapContent(sourcePath, targetPath, contentPath);
		}
		if (AssetPacker::XboxDiscImage::IsXboxImage(sourcePath)) {
			return AssetPacker::XboxDiscImage::SwapContent(sourcePath, targetPath, contentPath);
		}
		return AssetPacker::DiscImage::SwapContent(sourcePath, targetPath, contentPath);
	}

	/**
		@brief Converts the original game data for the console an image is for, and puts it into the image

		What the web build of the tool does in one go: the profile is the one the image calls for (unless
		`--target=` names another), the tree is converted into a temporary directory, and that directory becomes
		the content of the image.
	*/
	bool SwapContentFromSource(const Options& options)
	{
		if (!fs::IsReadableFile(options.SourcePath)) {
			LOGE("Cannot open \"{}\"", options.SourcePath);
			return false;
		}

		Options conversion;
		conversion.SourceOverride = options.SourceOverride;
		conversion.ContentOverride = options.ContentOverride;
		conversion.ProfileName = options.ProfileName;
		conversion.VideoDownscale = options.VideoDownscale;
		conversion.VideoDownscaleSet = options.VideoDownscaleSet;
		conversion.AllVideos = options.AllVideos;
		conversion.OriginalsOnly = options.OriginalsOnly;
		conversion.SharewareOnly = options.SharewareOnly;
		conversion.SkipNonEpisodeLevels = options.SkipNonEpisodeLevels;
		conversion.N64Tools = options.N64Tools;
		const bool gameCube = AssetPacker::DiscImage::IsGameCubeImage(options.SourcePath);
		// Told by the executable in it, an archive that doesn't hold the MS-DOS build isn't taken for a disc image either
		const bool dosArchive = AssetPacker::DosArchive::IsDosArchive(options.SourcePath);
		if (!dosArchive && AssetPacker::DosArchive::IsZipArchive(options.SourcePath)) {
			LOGE("\"{}\" is a ZIP archive, but it does not contain the MS-DOS build of the game", fs::GetFileName(options.SourcePath));
			return false;
		}
		if (conversion.ProfileName.empty()) {
			conversion.ProfileName = (AssetPacker::CartridgeImage::IsCartridgeImage(options.SourcePath) ? "n64"_s
				: AssetPacker::DiscImage::IsDiscJugglerImage(options.SourcePath) ? "dreamcast"_s
				: gameCube ? "gamecube"_s
				: dosArchive ? "dos"_s
				: AssetPacker::XboxDiscImage::IsXboxImage(options.SourcePath) ? "xbox"_s
				: "ps2"_s);
			LOGI("\"{}\" is an image for the \"{}\" profile", fs::GetFileName(options.SourcePath), conversion.ProfileName);
		}
		if (!ResolveProfile(conversion)) {
			return false;
		}

		// A build of the game older than the LZ4 sprite sheets and tilesets draws garbage from them, while every build
		// reads the game's own format - so a disc gets them only if the content already on it has them. A cartridge
		// always does: a build that plays the profile's sound and music (which are newer) reads them as well. So does
		// a GameCube disc, which no build older than them could be made into.
		if (conversion.Lz4Images && !AssetPacker::CartridgeImage::IsCartridgeImage(options.SourcePath) && !gameCube &&
			!AssetPacker::DiscImage::CarriesLz4Images(options.SourcePath)) {
			LOGI("The content on the disc keeps its sprite sheets and tilesets in the game's own format, which an older build "
				"of the game needs, so the new content keeps to it too");
			conversion.Lz4Images = false;
		}
		// The same goes for the frames of the cinematics, on a GameCube disc as well: a build older than them refuses
		// to play them, and skips the cinematic altogether
		if (conversion.Lz4Videos && !AssetPacker::CartridgeImage::IsCartridgeImage(options.SourcePath) &&
			!AssetPacker::DiscImage::CarriesLz4Videos(options.SourcePath)) {
			LOGI("The cinematics on the disc are not in LZ4, which an older build of the game needs, so the new ones are "
				"not either");
			conversion.Lz4Videos = false;
		}

		// Unique enough for two runs not to meet, the directory is removed again either way
		conversion.TargetPath = fs::CombinePath(fs::GetTempDirectory(),
			String("jazz2-content-"_s + String(std::to_string(DateTime::UtcNow().ToUnixMilliseconds()).c_str())));
		if (!fs::CreateDirectories(conversion.TargetPath)) {
			LOGE("Cannot create \"{}\"", conversion.TargetPath);
			return false;
		}

		bool success = ConvertGameData(conversion);
		if (success) {
			success = SwapContentOfImage(options.SourcePath, options.TargetPath, conversion.TargetPath, dosArchive);
		}
		fs::RemoveDirectoryRecursive(conversion.TargetPath);
		return success;
	}

	/** Runs the tool over the already-decoded UTF-8 command line */
	int RunAssetPacker(ArrayView<const StringView> args)
	{
		ConsoleSink consoleSink;
		Trace::AttachSink(&consoleSink);

		Options options;
		if (!ParseOptions(args, options)) {
			PrintUsage();
			return 1;
		}

		// The asset-level commands work on single files and share nothing with the conversion below
		if (options.Action != Command::Convert) {
			bool success;
			switch (options.Action) {
				case Command::PackFont: success = AssetPacker::FontPacker::Pack(options.SourcePath, options.TargetPath); break;
				case Command::UnpackFont: success = AssetPacker::FontPacker::Unpack(options.SourcePath, options.TargetPath); break;
				case Command::ApplyPalette: success = AssetPacker::FontPacker::ApplyPalette(options.SourcePath, options.TargetPath); break;
				case Command::RecompressVideo:
					success = Compatibility::J2vRecompressor::Recompress(options.SourcePath, options.TargetPath, options.VideoDownscale,
						options.Lz4Videos);
					if (success) {
						LOGI("\"{}\" re-encoded to \"{}\" at 1/{} scale, {} bytes", options.SourcePath, options.TargetPath,
							options.VideoDownscale, fs::GetFileSize(options.TargetPath));
					}
					break;
				case Command::CreateImage: {
					AssetPacker::DiscImage::GameCubeImageDescription description;
					description.ExecutablePath = options.SourcePath;
					description.ApploaderPath = options.ApploaderPath;
					description.ContentPath = options.ContentOverride;
					description.GameId = (options.GameId.empty() ? DefaultGameCubeGameId : StringView(options.GameId));
					description.Title = (options.Title.empty() ? DefaultGameCubeTitle : StringView(options.Title));
					success = AssetPacker::DiscImage::CreateGameCubeImage(description, options.TargetPath);
					break;
				}
				case Command::SwapDiscContent:
					if (!options.SourceOverride.empty()) {
						success = SwapContentFromSource(options);
					} else {
						success = SwapContentOfImage(options.SourcePath, options.TargetPath, options.ContentOverride,
							AssetPacker::DosArchive::IsDosArchive(options.SourcePath));
					}
					break;
				case Command::VerifyFormats:
					success = AssetPacker::FormatVerifier::VerifyDirectory(options.SourcePath, options.SweepTruncated);
					break;
				case Command::FuzzFormats:
					success = AssetPacker::FormatVerifier::FuzzDirectory(options.SourcePath, options.TargetPath, options.Fuzz);
					break;
				case Command::LevelToText:
					success = AssetPacker::LevelText::LevelToText(options.SourcePath, options.TargetPath);
					break;
				case Command::TextToLevel:
					success = AssetPacker::LevelText::TextToLevel(options.SourcePath, options.TargetPath);
					break;
				case Command::ConvertMusic:
					success = AssetPacker::ModuleConverter::ConvertJ2bToXm(options.SourcePath, options.TargetPath);
					if (success) {
						LOGI("\"{}\" converted to \"{}\", {} bytes", options.SourcePath, options.TargetPath, fs::GetFileSize(options.TargetPath));
					}
					break;
				default: success = AssetPacker::FontPacker::ConvertToIndices(options.SourcePath, options.TargetPath); break;
			}
			if (!success) {
				return 1;
			}
			LOGI("Done");
			return 0;
		}

		if (!ConvertGameData(options)) {
			return 1;
		}
		LOGI("Done");
		return 0;
	}
}

#if defined(DEATH_TARGET_WINDOWS)
/**
	Windows transcodes the narrow argv through the active code page, mangling every path it cannot
	represent, so the wide entry point is taken and the arguments are decoded to UTF-8 up front. The
	views are only taken once the strings are all in place, as String stores short ones inline.
*/
int wmain(std::int32_t argc, wchar_t** argv)
{
	SmallVector<String, 8> decoded;
	decoded.reserve(argc);
	for (std::int32_t i = 0; i < argc; i++) {
		decoded.push_back(Death::Utf8::FromUtf16(argv[i]));
	}

	SmallVector<StringView, 8> args;
	args.reserve(decoded.size());
	for (const String& arg : decoded) {
		args.push_back(arg);
	}
	return RunAssetPacker(args);
}
#else
int main(std::int32_t argc, char** argv)
{
	SmallVector<StringView, 8> args;
	args.reserve(argc);
	for (std::int32_t i = 0; i < argc; i++) {
		args.push_back(argv[i]);
	}
	return RunAssetPacker(args);
}
#endif
