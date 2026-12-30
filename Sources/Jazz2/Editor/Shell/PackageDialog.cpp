#include "PackageDialog.h"

#if defined(WITH_EDITOR)

#include "ProgressDialog.h"
#include "TextPrompt.h"
#include "../Tools/EditorContext.h"
#include "../Document/Commands.h"
#include "../../Utils/AtomicFile.h"
#include "../Files/ContentTileSetLibrary.h"
#include "../Files/EpisodeFile.h"
#include "../../Utils/ZipWriter.h"
#include "../Imaging/LevelThumbnail.h"
#include "../Imaging/PngCodec.h"
#include "../../UI/Windows/Dialogs.h"
#include "../../UI/Windows/Surface.h"
#include "../../UI/Windows/VirtualList.h"
#include "../UI/EditorUi.h"
#include "../../ContentResolver.h"
#if defined(WITH_LEVEL_PACKS)
#	include "../../LevelPacks/LevelPackLibrary.h"
#endif

#include <Containers/StaticArray.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/I18n.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonWriter.h>
#include <IO/FileSystem.h>
#include <IO/MemoryStream.h>

#include <cstring>
#include <memory>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::Editor
{
	namespace
	{
		// Editor-only chunk with what the package says of itself: u8 version (1), then a JSON object
		constexpr std::uint32_t PackageInfoChunk = Formats::LevelFile::MakeChunkTag('p', 'k', 'g', 'i');
		constexpr std::uint8_t PackageInfoVersion = 1;

		struct PackageItem
		{
			// Path in the archive, with "/" between directories
			String ArchivePath;
			// File it's read from, empty for the level being edited
			String SourcePath;
			// Text it has instead of the one of the file, if it isn't saved yet
			String Text;
			// Why it can't be in the package, if it can't
			String Problem;
		};

		struct PackageState
		{
			String Name;
			String Author;
			String Version;
			String Description;
			String Tags;
			bool WholeEpisode = false;
			bool EditorData = false;
			SmallVector<PackageItem, 0> Items;
			SmallVector<String, 0> Levels;
		};

		String GetEpisodeName(IEditorContext& session)
		{
			return String(session.GetLevelName().partition('/')[0]);
		}

		// "unknown" isn't an episode, only where the levels of no episode are, it has nothing of an episode to pack
		bool HasEpisode(IEditorContext& session)
		{
			return (!session.GetFilePath().empty() && GetEpisodeName(session) != "unknown"_s);
		}

		void ReadPackageInfo(const LevelDocument& document, PackageState& state)
		{
			const Formats::ChunkRecord* chunk = document.FindChunk(PackageInfoChunk);
			if (chunk == nullptr || chunk->Data.size() < 2 || chunk->Data[0] == 0) {
				return;
			}
			JsonDocument json;
			StringView text(reinterpret_cast<const char*>(chunk->Data.data()) + 1, chunk->Data.size() - 1);
			if (!json.Parse(text, JsonReadFlags::Relaxed)) {
				return;
			}
			JsonElement info = json;
			info.TryGet("name"_s, state.Name);
			info.TryGet("author"_s, state.Author);
			info.TryGet("version"_s, state.Version);
			info.TryGet("description"_s, state.Description);
			info.TryGet("tags"_s, state.Tags);
			info.TryGet("wholeEpisode"_s, state.WholeEpisode);
			info.TryGet("editorData"_s, state.EditorData);
		}

		void StorePackageInfo(IEditorContext& session, const PackageState& state)
		{
			JsonWriter writer;
			writer.BeginObject();
			writer.Write("name"_s, state.Name);
			writer.Write("author"_s, state.Author);
			writer.Write("version"_s, state.Version);
			writer.Write("description"_s, state.Description);
			writer.Write("tags"_s, state.Tags);
			writer.Write("wholeEpisode"_s, state.WholeEpisode);
			writer.Write("editorData"_s, state.EditorData);
			writer.EndObject();
			StringView text = writer.GetText();

			SmallVector<std::uint8_t, 0> data;
			data.push_back(PackageInfoVersion);
			data.append(reinterpret_cast<const std::uint8_t*>(text.data()), reinterpret_cast<const std::uint8_t*>(text.data()) + text.size());
			const Formats::ChunkRecord* chunk = session.GetDocument().FindChunk(PackageInfoChunk);
			if (chunk == nullptr || chunk->Data.size() != data.size() || std::memcmp(chunk->Data.data(), data.data(), data.size()) != 0) {
				// TRANSLATORS: Name of an undo step in the history, the details of the package changed in the Export Package dialog
				session.Execute(std::make_unique<SetChunkCommand>(session.GetDocument(), PackageInfoChunk, data, String(_x("editor", "Package details"))));
			}
		}

		// Whether a file is one of the game itself, which every player has already
		bool IsOfGame(StringView path)
		{
			auto& resolver = ContentResolver::Get();
			StringView userContent = resolver.GetUserContentPath();
			if (IsPathInside(path, userContent)) {
				return false;
			}
			return (IsPathInside(path, resolver.GetContentPath()) || IsPathInside(path, resolver.GetCachePath()) || IsPathInside(path, resolver.GetSourcePath()));
		}

		void AddItem(PackageState& state, const String& archivePath, StringView sourcePath, StringView problem = {})
		{
			for (const PackageItem& item : state.Items) {
				if (StringUtils::equalsIgnoreCase(item.ArchivePath, archivePath)) {
					return;
				}
			}
			PackageItem& item = state.Items.emplace_back();
			item.ArchivePath = archivePath;
			item.SourcePath = sourcePath;
			item.Problem = problem;
			// The names come from the levels, an entry must stay inside the archive where it's unpacked
			if (!Formats::LevelFile::IsSafeTileSetPath(archivePath)) {
				item.SourcePath = {};
				// TRANSLATORS: In parentheses after a file in the list of files of the Export Package dialog, the package can't have it
				item.Problem = _x("editor", "not a valid name");
			}
		}

		void AddTileSet(PackageState& state, StringView name)
		{
			if (name.empty()) {
				return;
			}
			String archivePath = "Tilesets/"_s + fs::FromNativeSeparators(String(name)) + ".j2t"_s;
			if (!Formats::LevelFile::IsSafeTileSetPath(name)) {
				AddItem(state, archivePath, {}, _x("editor", "not a valid name"));
				return;
			}
			String path = ContentTileSetLibrary::FindTileSetFile(name);
			if (path.empty()) {
				// TRANSLATORS: In parentheses after a file in the list of files of the Export Package dialog, the file wasn't found
				AddItem(state, archivePath, {}, _x("editor", "not found"));
			} else if (!IsOfGame(path)) {
				AddItem(state, archivePath, path);
			}
		}

		void AddMusic(PackageState& state, StringView music)
		{
			if (music.empty()) {
				return;
			}
			auto& resolver = ContentResolver::Get();
			String archivePath = "Music/"_s + fs::FromNativeSeparators(String(music));
			if (!Formats::LevelFile::IsSafeTileSetPath(music)) {
				AddItem(state, archivePath, {}, _x("editor", "not a valid name"));
				return;
			}
			for (StringView root : { resolver.GetUserContentPath(), resolver.GetContentPath() }) {
				if (root.empty()) {
					continue;
				}
				String path = fs::FindPathCaseInsensitive(fs::CombinePath({ root, "Music"_s, String(fs::ToNativeSeparators(music)) }));
				if (fs::IsReadableFile(path)) {
					if (!IsOfGame(path)) {
						AddItem(state, archivePath, path);
					}
					return;
				}
			}
			// The original game has its music elsewhere, a music the package doesn't need to have
			StringView source = resolver.GetSourcePath();
			if (!source.empty() && fs::IsReadableFile(fs::FindPathCaseInsensitive(fs::CombinePath(source, String(fs::ToNativeSeparators(music)))))) {
				return;
			}
			AddItem(state, archivePath, {}, _x("editor", "not found"));
		}

		String ReadScript(StringView path)
		{
			auto s = fs::Open(path, FileAccess::Read);
			std::int64_t size = (s->IsValid() ? s->GetSize() : 0);
			if (size <= 0 || size > 16 * 1024 * 1024) {
				return {};
			}
			String text{NoInit, std::size_t(size)};
			return (s->Read(text.data(), size) == size ? text : String());
		}

		// Finds a file a script loads the same way as the game does
		String FindScriptFile(StringView name, StringView scriptPath, StringView levelName)
		{
			String path = fs::FindPathCaseInsensitive(fs::CombinePath(fs::GetDirectoryName(scriptPath), name));
			if (fs::IsReadableFile(path)) {
				return path;
			}
			auto& resolver = ContentResolver::Get();
#if defined(WITH_LEVEL_PACKS)
			path = LevelPacks::LevelPackLibrary::Get().FindOriginalFile(levelName, name);
			if (!path.empty() && fs::IsReadableFile(path)) {
				return path;
			}
#endif
			path = resolver.FindContentFile(name);
			if (path.empty()) {
				path = fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), name));
			}
			return (fs::IsReadableFile(path) ? path : String());
		}

		// Adds the files a script includes or requires (`#include`, `#pragma require` and `#pragma offer`), and theirs
		void AddScriptFiles(PackageState& state, StringView episode, StringView text, StringView scriptPath, StringView levelName)
		{
			// Files of the original game, the others among them came with other levels
			static constexpr StringView GameFiles[] = { "anims.j2a"_s, "animssw.j2a"_s, "plus.j2a"_s, "data.j2d"_s, "plus.j2d"_s };
			static constexpr StringView MusicExtensions[] = { "j2b"_s, "it"_s, "s3m"_s, "xm"_s, "mod"_s, "mo3"_s, "mptm"_s, "umx"_s, "mp3"_s, "ogg"_s };

			for (StringView line : text.split('\n')) {
				line = line.trimmed();
				bool isInclude = line.hasPrefix("#include"_s), isOptional = false;
				if (!isInclude) {
					if (!line.hasPrefix("#pragma"_s)) {
						continue;
					}
					line = line.exceptPrefix("#pragma"_s).trimmed();
					isOptional = line.hasPrefix("offer"_s);
					if (!isOptional && !line.hasPrefix("require"_s)) {
						continue;
					}
				}
				StringView start = line.findAny("\"'"_s);
				StringView end = (start != nullptr ? line.suffix(start.end()).find(start[0]) : StringView());
				if (end == nullptr || start.end() == end.begin()) {
					continue;
				}
				String name = line.slice(start.end(), end.begin());
				if (!isInclude && line.suffix(end.end()).contains("MLLE-Generated"_s)) {
					// Already in the level
					continue;
				}
				if (isInclude && name.hasPrefix("MLLE-Include-"_s) && name.hasSuffix(".asc"_s)) {
					// Built in, only the one with weapons needs a library that isn't
					if (!name.hasSuffix("w.asc"_s)) {
						continue;
					}
					name = "SEweapon.asc"_s;
				}

				String extension = fs::GetExtension(name);
				if (extension == "j2t"_s) {
					AddTileSet(state, StringUtils::lowercase(StringView(name.exceptSuffix(4))));
					continue;
				}
				String path = (Formats::LevelFile::IsSafeTileSetPath(name) ? FindScriptFile(name, scriptPath, levelName) : String());
				bool isMusic = false;
				for (StringView musicExtension : MusicExtensions) {
					isMusic |= (extension == musicExtension);
				}
				if (isMusic) {
					if (!path.empty() && !IsOfGame(path)) {
						AddItem(state, "Music/"_s + fs::FromNativeSeparators(name), path);
					} else {
						AddMusic(state, name);
					}
					continue;
				}
				bool isGameFile = false;
				for (StringView gameFile : GameFiles) {
					isGameFile |= StringUtils::equalsIgnoreCase(fs::GetFileName(name), gameFile);
				}
				if (isGameFile) {
					continue;
				}

				std::size_t count = state.Items.size();
				String archivePath = "Episodes/"_s + episode + "/"_s + fs::FromNativeSeparators(name);
				if (!path.empty()) {
					AddItem(state, archivePath, path);
				} else if (!isOptional) {
					AddItem(state, archivePath, {}, _x("editor", "not found"));
				}
				if (state.Items.size() > count && !path.empty() && (isInclude || extension == "asc"_s || extension == "j2as"_s)) {
					AddScriptFiles(state, episode, ReadScript(path), path, levelName);
				}
			}
		}

		void AddScript(PackageState& state, StringView episode, StringView levelPath, StringView unsavedText = {})
		{
			if (levelPath.empty()) {
				return;
			}
			String stem = fs::GetFileNameWithoutExtension(levelPath);
			String script = fs::CombinePath(fs::GetDirectoryName(levelPath), String(stem + ".j2as"_s));
			if (!unsavedText.empty() || fs::IsReadableFile(script)) {
				AddItem(state, "Episodes/"_s + episode + "/"_s + stem + ".j2as"_s, script);
				if (!unsavedText.empty()) {
					state.Items.back().Text = unsavedText;
				}
				String text = (!unsavedText.empty() ? String(unsavedText) : ReadScript(script));
				AddScriptFiles(state, episode, text, script, String(episode + "/"_s + stem));
			}
		}

		void CollectItems(IEditorContext& session, PackageState& state)
		{
			state.Items.clear();
			state.Levels.clear();
			const LevelDocument& document = session.GetDocument();
			StringView filePath = session.GetFilePath();
			String episode = GetEpisodeName(session);
			String levelStem = String(session.GetLevelName().partition('/')[2]);
			if (levelStem.empty()) {
				levelStem = "level"_s;
			}

			// The level being edited, as it is now
			AddItem(state, "Episodes/"_s + episode + "/"_s + levelStem + ".j2l"_s, {});
			state.Levels.push_back(episode + "/"_s + levelStem);
			AddScript(state, episode, filePath, session.GetUnsavedScript());
			AddTileSet(state, document.Properties.DefaultTileSet);
			for (const Formats::ExtraTileSetRecord& tileSet : document.ExtraTileSets) {
				if ((tileSet.Flags & Formats::ExtraTileSetRecord::Embedded) == 0) {
					AddTileSet(state, tileSet.Name);
				}
			}
			AddMusic(state, document.Properties.Music);

			if (state.WholeEpisode && HasEpisode(session)) {
				String directory = fs::GetDirectoryName(filePath);
				String episodeFile = fs::CombinePath(fs::GetDirectoryName(directory), String(fs::GetFileName(directory) + ".j2e"_s));
				if (fs::IsReadableFile(episodeFile)) {
					AddItem(state, "Episodes/"_s + episode + ".j2e"_s, episodeFile);
				}
				SmallVector<EpisodeLevelInfo, 0> levels;
				EpisodeLevelInfo::ReadDirectory(directory, levels);
				for (const EpisodeLevelInfo& level : levels) {
					if (level.Name == StringUtils::lowercase(levelStem)) {
						continue;
					}
					String stem = fs::GetFileNameWithoutExtension(level.Path);
					AddItem(state, "Episodes/"_s + episode + "/"_s + stem + ".j2l"_s, level.Path);
					state.Levels.push_back(episode + "/"_s + level.Name);
					AddScript(state, episode, level.Path);
					AddTileSet(state, level.DefaultTileSet);
					for (const String& tileSet : level.ExtraTileSets) {
						AddTileSet(state, tileSet);
					}
					AddMusic(state, level.Music);
				}
			}

			// The descriptions of events of the user content, the scripts may need them
			StringView userContent = ContentResolver::Get().GetUserContentPath();
			if (!userContent.empty()) {
				String directory = fs::CombinePath({ userContent, "Editor"_s, "Events"_s });
				if (fs::DirectoryExists(directory)) {
					for (auto item : fs::Directory(directory, fs::EnumerationOptions::SkipDirectories)) {
						if (StringUtils::lowercase(item).hasSuffix(".json"_s)) {
							AddItem(state, "Editor/Events/"_s + fs::GetFileName(item), item);
						}
					}
				}
			}
		}

		bool ReadWholeFile(StringView path, SmallVectorImpl<std::uint8_t>& data)
		{
			auto s = fs::Open(path, FileAccess::Read);
			std::int64_t size = (s->IsValid() ? s->GetSize() : -1);
			if (size < 0 || size >= std::int64_t(UINT32_MAX)) {
				return false;
			}
			data.resize_for_overwrite(std::size_t(size));
			return (s->Read(data.data(), size) == size);
		}

		// The preview of the level as an image, from the chunk the list of levels shows
		bool MakePreviewImage(ArrayView<const std::uint8_t> preview, SmallVectorImpl<std::uint8_t>& png)
		{
			SmallVector<std::uint8_t, 0> rgba;
			Vector2i size;
			if (!Formats::LevelPreview::Decode(preview, rgba, size)) {
				return false;
			}
			PngImage image;
			image.Create(size.X, size.Y, false);
			std::memcpy(image.Pixels.data(), rgba.data(), rgba.size());
			MemoryStream stream(std::int64_t(size.X) * size.Y * 3 + 1024);
			if (!PngCodec::Encode(stream, image)) {
				return false;
			}
			png.assign(stream.GetBuffer(), stream.GetBuffer() + stream.GetSize());
			return true;
		}

		bool WritePackage(IEditorContext& session, PackageState& state, StringView path, String& problem)
		{
			// A fresh preview, it goes into the packaged level and into the package as an image, the level being edited
			// stays as it is, it gets its preview when it's saved
			SmallVector<std::uint8_t, 0> preview;
			LevelThumbnail::MakePreview(session.GetDocument(), session.GetTileMap(), session.GetTileSetDataCache(), preview);
			LevelDocument packaged = session.GetDocument();
			packaged.SetChunk(Formats::LevelFile::PreviewChunk, preview);

			MemoryStream level(1024 * 1024);
			if (!packaged.Save(level, !state.EditorData)) {
				problem = _x("editor", "The level couldn't be written");
				return false;
			}

			JsonWriter manifest{JsonWriteFlags::Indented};
			manifest.BeginObject();
			manifest.Write("format"_s, 1);
			manifest.Write("game"_s, "Jazz\xC2\xB2 Resurrection"_s);
			manifest.Write("name"_s, state.Name);
			manifest.Write("author"_s, state.Author);
			manifest.Write("version"_s, state.Version);
			manifest.Write("description"_s, state.Description);
			manifest.BeginArray("tags"_s);
			for (StringView tag : state.Tags.split(',')) {
				tag = tag.trimmed();
				if (!tag.empty()) {
					manifest.Write(tag);
				}
			}
			manifest.EndArray();
			manifest.BeginArray("levels"_s);
			for (const String& name : state.Levels) {
				manifest.Write(name);
			}
			manifest.EndArray();
			if (state.WholeEpisode && HasEpisode(session)) {
				manifest.Write("episode"_s, GetEpisodeName(session));
			}
			manifest.BeginArray("files"_s);
			for (const PackageItem& item : state.Items) {
				if (item.Problem.empty()) {
					manifest.Write(item.ArchivePath);
				}
			}
			manifest.EndArray();
			manifest.EndObject();
			StringView manifestText = manifest.GetText();

			bool missing = false;
			bool written = Utils::AtomicFile::Write(path, [&](Stream& s) {
				Utils::ZipWriter zip(s);
				if (!zip.AddFile("manifest.json"_s, ArrayView<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(manifestText.data()), manifestText.size()))) {
					return false;
				}
				SmallVector<std::uint8_t, 0> png;
				if (MakePreviewImage(preview, png) && !zip.AddFile("preview.png"_s, png)) {
					return false;
				}
				SmallVector<std::uint8_t, 0> data;
				for (const PackageItem& item : state.Items) {
					if (!item.Problem.empty()) {
						continue;
					}
					if (item.SourcePath.empty()) {
						if (!zip.AddFile(item.ArchivePath, ArrayView<const std::uint8_t>(level.GetBuffer(), std::size_t(level.GetSize())))) {
							return false;
						}
						continue;
					}
					if (!item.Text.empty()) {
						if (!zip.AddFile(item.ArchivePath, ArrayView<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(item.Text.data()), item.Text.size()))) {
							return false;
						}
						continue;
					}
					if (!ReadWholeFile(item.SourcePath, data)) {
						missing = true;
						continue;
					}
					if (!zip.AddFile(item.ArchivePath, data)) {
						return false;
					}
				}
				return zip.Finish();
			});
			if (!written) {
				problem = _x("editor", "The package couldn't be written");
				return false;
			}
			if (missing) {
				problem = _x("editor", "Some of the files couldn't be read, the package lacks them");
			}
			return true;
		}

		/** The files of the package as they're collected now, only to be read, only the rows seen are drawn, a whole episode has many */
		class PackageFileList : public VirtualList
		{
		public:
			explicit PackageFileList(std::shared_ptr<PackageState> state)
				: _state(Death::move(state))
			{
				// As high as a label and the space between labels in a stack
				RowHeight = Theme::RowHeight + 1.0f;
				Selectable = false;
				// The manifest and the preview first, every package has them
				CountFunc = [this]() { return std::int32_t(_state->Items.size()) + 2; };
				DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& rect, bool, float) {
					// Kept off the scroll bar a little, as a label is high
					Rectf textRect(rect.X, rect.Y, std::max(rect.W - painter.Px(3.0f), 0.0f), painter.Px(Theme::RowHeight));
					painter.PushClip(textRect);
					if (index < 2) {
						painter.TextInRect(index == 0 ? "manifest.json"_s : "preview.png"_s, textRect, Theme::TextDim);
					} else {
						const PackageItem& item = _state->Items[index - 2];
						if (item.Problem.empty()) {
							painter.TextInRect(item.ArchivePath, textRect, Theme::Text);
						} else {
							painter.TextInRect(String(item.ArchivePath + " ("_s + item.Problem + ")"_s), textRect, Theme::TextDanger);
						}
					}
					painter.PopClip();
				};
			}

		private:
			std::shared_ptr<PackageState> _state;
		};

		TextBox* AddTextRow(Form* form, StringView label, String PackageState::* member, const std::shared_ptr<PackageState>& state, std::int32_t maxLength)
		{
			auto* row = form->AddRow(label);
			auto* box = row->Add<TextBox>(state.get()->*member);
			box->Width = 220.0f;
			box->MaxLength = maxLength;
			box->OnChanged = [state, member](StringView text) { (*state).*member = text; };
			box->OnCommit = [state, member](StringView text) { (*state).*member = text.trimmed(); };
			return box;
		}
	}

	void ShowExportPackageDialog(IEditorContext& session)
	{
		Surface* surface = session.GetSurface();
		if (surface == nullptr) {
			return;
		}

		auto state = std::make_shared<PackageState>();
		const LevelDocument& document = session.GetDocument();
		state->Name = (document.Properties.DisplayName.empty() ? String(session.GetLevelName()) : document.Properties.DisplayName);
		state->Author = document.Properties.Author;
		state->Version = "1.0"_s;
		ReadPackageInfo(document, *state);
		CollectItems(session, *state);

		IEditorContext* s = &session;
		// TRANSLATORS: Title of the dialog that saves the level with the files it needs as a ZIP archive to publish
		auto dialog = std::make_unique<Dialog>(_x("editor", "Export Package"));
		Dialog* dialogPtr = dialog.get();
		Stack* content = dialog->GetContent();
		content->Add<Label>(_x("editor", "A ZIP archive to publish, laid out as the content of the game"), Theme::TextDim);

		Form* form = content->Add<Form>(Theme::Spacing);
		// TRANSLATORS: Labels of the details of the package in the Export Package dialog
		AddTextRow(form, _x("editor", "Name"), &PackageState::Name, state, 255);
		AddTextRow(form, _x("editor", "Author"), &PackageState::Author, state, 255);
		AddTextRow(form, _x("editor", "Version"), &PackageState::Version, state, 32);
		auto* description = AddTextRow(form, _x("editor", "Description"), &PackageState::Description, state, 4096);
		description->Multiline = true;
		// TRANSLATORS: Label of the tags of the package in the Export Package dialog, and the placeholder of its empty box
		AddTextRow(form, _x("editor", "Tags"), &PackageState::Tags, state, 255)->Placeholder = _x("editor", "separated by commas");

		auto* episode = content->Add<CheckBox>(_x("editor", "All levels of the episode"), [s, state]() { return (state->WholeEpisode && HasEpisode(*s)); }, [s, state](bool value) {
			state->WholeEpisode = value;
			CollectItems(*s, *state);
		});
		episode->Tooltip = _x("editor", "The other levels of the episode as they are saved, the episode file and what they need");
		episode->IsEnabledFunc = [s]() { return HasEpisode(*s); };
		auto* editorData = content->Add<CheckBox>(_x("editor", "Keep what only the editor uses"), [state]() { return state->EditorData; }, [state](bool value) {
			state->EditorData = value;
		});
		editorData->Tooltip = _x("editor", "Layer names, notes and outlines of terrain stay in the level, so it can be edited further as it was");

		// TRANSLATORS: Header of the list of files the package will have in the Export Package dialog
		content->Add<Label>(_x("editor", "Files"), Theme::TextHeader);
		auto* scroll = content->Add<ScrollView>();
		scroll->Width = 340.0f;
		scroll->Height = 110.0f;
		scroll->SetContent<PackageFileList>(state);

		// TRANSLATORS: Button in the Export Package dialog, verb
		dialog->AddButton(_x("editor", "Export"), [s, state, dialogPtr]() {
			Surface* surface = s->GetSurface();
			if (surface == nullptr) {
				return;
			}
			SmallVector<FileRoot, 4> roots;
			s->GetImageRoots(true, roots);
			if (roots.empty()) {
				s->ShowMessage(_x("editor", "There is no place to save files to"));
				return;
			}
			// Collected again, the files may have changed since the dialog was opened
			CollectItems(*s, *state);
			String name = String(s->GetLevelName().partition('/')[2]);
			if (name.empty()) {
				name = "level"_s;
			}
			FileDialog::Show(*surface, _x("editor", "Export Package"), FileDialogMode::Save, Death::move(roots), ".zip"_s, {}, String(name + ".zip"_s),
				[s, state, dialogPtr](StringView path) {
				StorePackageInfo(*s, *state);
				String problem;
				bool success = WritePackage(*s, *state, path, problem);
				if (!success) {
					s->ShowMessage(problem);
					return;
				}
				s->ShowMessage(problem.empty() ? String(_x("editor", "The package was exported")) : problem);
				dialogPtr->Close();
			});
		}, true);
		// Closed by its cross or Escape, exporting isn't what they do
		dialog->OnCancel = [dialogPtr]() { dialogPtr->Close(); };

		ShowModal(*surface, Death::move(dialog));
	}
}

#endif
