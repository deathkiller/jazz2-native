#include "IPanelPage.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/AccessEntry.h"

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>
#include <IO/FileSystem.h>

using namespace Death;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::UI::Administration
{
	namespace
	{
		class OverviewPage : public IPanelPage
		{
		public:
			explicit OverviewPage(IPanelContext& context)
				: _context(context), _hasData(false), _configRow(nullptr)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Overview;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel with the state of the server
				return _x("admin", "Overview");
			}

			void Create(Stack& content) override
			{
				auto* scroll = content.Add<ScrollView>();
				scroll->Flex = 1.0f;
				auto* list = scroll->SetContent<Stack>(Orientation::Vertical, Theme::Spacing);

				auto* warnings = list->Add<WrappedLabel>(StringView(), Theme::TextWarning);
				warnings->TextFunc = [this]() { return DescribeWarnings(); };
				warnings->IsVisibleFunc = [this]() { return !_overview.Warnings.empty(); };

				auto* form = list->Add<Form>();
				form->LabelGap = 16.0f;
				// TRANSLATORS: Labels of the state of the server in the administration panel
				AddRow(*form, _x("admin", "Server"), [this]() {
					return (_overview.IsPrivate ? _fx("admin", "{} (private)", _overview.ServerName) : _overview.ServerName);
				});
				AddRow(*form, _x("admin", "Level"), [this]() {
					return (_overview.GameMode.empty() ? _overview.LevelName : format("{} - {}", _overview.LevelName, _overview.GameMode));
				});
				AddRow(*form, _x("admin", "Round"), [this]() { return PanelParts::DescribeRound(_overview.RoundState, _overview.RoundSecsLeft); });
				AddRow(*form, _x("admin", "Players"), [this]() { return format("{} / {}", _overview.PlayerCount, _overview.MaxPlayerCount); });
				AddRow(*form, _x("admin", "Playlist"), [this]() {
					// TRANSLATORS: State of the playlist if the level was chosen without it
					return (_overview.PlaylistPosition != 0 ? format("{} / {}", _overview.PlaylistPosition, _overview.PlaylistCount) : String(_x("admin", "Not used")));
				});
				AddRow(*form, _x("admin", "Running for"), [this]() { return DurationToString(TimeSpan::FromSeconds(std::int64_t(_overview.UptimeSecs))); });
				AddRow(*form, _x("admin", "Load"), [this]() {
					// TRANSLATORS: Load of the server, {} is time in milliseconds
					return _fx("admin", "{:.1f} ms per frame", _overview.FrameTimeUs * 0.001f);
				});
				AddRow(*form, _x("admin", "Traffic"), [this]() {
					// TRANSLATORS: Traffic of the server since it was started, {} are numbers of megabytes
					return _fx("admin", "{:.1f} MB received, {:.1f} MB sent", _overview.ReceivedBytes / (1024.0 * 1024.0), _overview.SentBytes / (1024.0 * 1024.0));
				});
				AddRow(*form, _x("admin", "Version"), [this]() { return _overview.Version; });
				auto* addressRow = AddRow<WrappedLabel>(*form, _x("admin", "Addresses"), [this]() { return DescribeEndpoints(); });
				addressRow->GetParent()->IsVisibleFunc = [this]() { return !_overview.Endpoints.empty(); };
				// The whole path is usually too long, and the name is at its end
				auto* configRow = AddRow(*form, _x("admin", "Configuration"), [this]() { return String(fs::GetFileName(_overview.ConfigPath)); });
				_configRow = configRow;
				configRow->GetParent()->IsVisibleFunc = [this]() { return !_overview.ConfigPath.empty(); };

				auto* buttons = content.Add<WrapStack>(Theme::Spacing);
				// TRANSLATORS: Button, the admin watches the others then
				buttons->Add<Button>(_x("admin", "Spectate"), StockIcon::None, [this]() {
					if (!_context.StartSpectating()) {
						_context.GetSurface().ShowToast(_x("admin", "This isn't possible right now"), StockIcon::Warning);
					}
				});
				auto* logOut = buttons->Add<Button>(_x("admin", "Log Out"), StockIcon::None, [this]() {
					PanelParts::Confirm(_context.GetSurface(), _x("admin", "Log Out"),
						_x("admin", "You'll stay in the game as an ordinary player.\nType /admin in the console to log in again."), _x("admin", "Log Out"), [this]() {
							_context.LogOut();
						});
				});
				// The player who runs the server is always its admin
				logOut->IsVisibleFunc = [this]() { return !_context.GetClient().IsLocal(); };

				if (_context.GetClient().GetSnapshot().Page == GetPage()) {
					OnSnapshot(_context.GetClient().GetSnapshot());
				}
			}

			void OnSnapshot(const AdminSnapshot& snapshot) override
			{
				_overview = snapshot.Overview;
				_hasData = true;
				if (_configRow != nullptr) {
					_configRow->GetChild(0)->Tooltip = _overview.ConfigPath;
				}
			}

		private:
			IPanelContext& _context;
			AdminOverview _overview;
			bool _hasData;
			Stack* _configRow;

			template<class TLabel = Label>
			Stack* AddRow(Form& form, StringView label, Function<String()>&& value)
			{
				auto* row = form.AddRow(label);
				auto* text = row->Add<TLabel>();
				text->Flex = 1.0f;
				text->TextFunc = [this, value = Death::move(value)]() mutable { return (_hasData ? value() : String("..."_s)); };
				return row;
			}

			String DescribeEndpoints() const
			{
				String result;
				for (const String& endpoint : _overview.Endpoints) {
					result = (result.empty() ? endpoint : String(result + ", "_s + endpoint));
				}
				return result;
			}

			String DescribeWarnings() const
			{
				constexpr std::uint32_t MaxMissingLevels = 5;

				String result;
				std::uint32_t missingLevels = 0;
				for (const AdminWarning& warning : _overview.Warnings) {
					String text;
					switch (warning.Type) {
						case AdminWarningType::IncompleteConfig:
							// TRANSLATORS: Warning in the administration panel, keep $include as it is
							text = _x("admin", "A file loaded by $include can't be read, what it holds is missing.");
							break;
						case AdminWarningType::UnreadableConfig:
							// TRANSLATORS: Warning in the administration panel
							text = _x("admin", "The configuration file can't be read, nothing can be saved until it's repaired.");
							break;
						case AdminWarningType::InvalidAddress:
							// TRANSLATORS: Warning in the administration panel, {} is what is in the list of banned addresses
							text = _fx("admin", "\"{}\" isn't a valid address, nobody is banned by it.", warning.Text);
							break;
						case AdminWarningType::MissingLevel:
							if (++missingLevels > MaxMissingLevels) {
								continue;
							}
							// TRANSLATORS: Warning in the administration panel, {} is name of a level
							text = _fx("admin", "Level \"{}\" from the playlist doesn't exist.", warning.Text);
							break;
						default:
							continue;
					}
					result = (result.empty() ? text : String(result + " "_s + text));
				}
				if (missingLevels > MaxMissingLevels) {
					// TRANSLATORS: Warning in the administration panel after a few names of levels, {} is how many more there are
					result = String(result + " "_s + _fnx("admin", "{} more level doesn't exist.", "{} more levels don't exist.", missingLevels - MaxMissingLevels, missingLevels - MaxMissingLevels));
				}
				return result;
			}
		};
	}

	std::unique_ptr<IPanelPage> CreateOverviewPage(IPanelContext& context)
	{
		return std::make_unique<OverviewPage>(context);
	}
}

#endif
