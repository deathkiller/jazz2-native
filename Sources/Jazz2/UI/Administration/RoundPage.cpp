#include "OptionForm.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/AccessEntry.h"
#include "../../Multiplayer/MpLevelHandler.h"
#include "../../Utils/JsonFile.h"

#include <Containers/StringConcatenable.h>
#include <Containers/StringStlView.h>
#include <Core/I18n.h>

#include <jsoncpp/json.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		class RoundPage : public IPanelPage
		{
		public:
			explicit RoundPage(IPanelContext& context)
				: _context(context), _options(Json::objectValue), _savedOptions(Json::objectValue), _changes(Json::objectValue), _showsAll(false), _hasData(false)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Round;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel with the running round
				return _x("admin", "Round");
			}

			void Create(Stack& content) override
			{
				auto* form = content.Add<Form>();
				form->LabelGap = 16.0f;
				auto* levelRow = form->AddRow(_x("admin", "Level"));
				auto* level = levelRow->Add<Label>();
				level->Flex = 1.0f;
				level->TextFunc = [this]() { return (_newLevel.empty() ? (_hasData ? _round.LevelName : String("..."_s)) : _newLevel); };
				levelRow->Add<Button>(_x("admin", "Change..."), StockIcon::None, [this]() {
					PanelParts::ShowLevelPicker(_context, false, [this](ArrayView<const String> levels, MpGameMode gameMode) {
						if (!levels.empty()) {
							_newLevel = levels[0];
						}
					}, false, {}, _newLevel.empty() ? _round.LevelName : _newLevel);
				});
				auto* state = form->AddRow(_x("admin", "State"))->Add<Label>();
				state->Flex = 1.0f;
				state->TextFunc = [this]() { return (_hasData ? PanelParts::DescribeRound(_round.State, _round.SecsLeft) : String("..."_s)); };

				auto* buttons = content.Add<WrapStack>(Theme::Spacing);
				// TRANSLATORS: Buttons that control the running round
				AddAction(*buttons, _x("admin", "Restart"), AdminActionType::RestartRound, _x("admin", "The round was restarted"));
				AddAction(*buttons, _x("admin", "Next Round"), AdminActionType::NextRound, _x("admin", "The next round begins"));
				auto* start = AddAction(*buttons, _x("admin", "Start Now"), AdminActionType::SkipCountdown, _x("admin", "The round begins"));
				start->IsEnabledFunc = [this]() { return (_round.State == std::uint8_t(MpLevelHandler::LevelState::PreGame)); };
				auto* cancelPoll = AddAction(*buttons, _x("admin", "End the Vote"), AdminActionType::CancelPoll, _x("admin", "The vote was ended"));
				cancelPoll->IsVisibleFunc = [this]() { return _round.HasPoll; };

				auto* notice = content.Add<WrappedLabel>(_x("admin", "The configuration was changed, the new rules are used from the next round."), Theme::TextWarning);
				notice->IsVisibleFunc = [this]() { return _round.HasNextOptions; };

				auto* top = content.Add<Stack>(Orientation::Horizontal, Theme::Spacing);
				auto* hint = top->Add<Label>(_x("admin", "Changes made here aren't saved"), Theme::TextDim);
				hint->Flex = 1.0f;
				hint->Tooltip = _x("admin", "They're used until the playlist moves on, change the options or the playlist to keep them");
				// TRANSLATORS: Shows also options the current game mode doesn't use
				top->Add<CheckBox>(_x("admin", "Show all"), [this]() { return _showsAll; }, [this](bool value) { _showsAll = value; });

				auto* scroll = content.Add<ScrollView>();
				scroll->Flex = 1.0f;
				auto* list = scroll->SetContent<Stack>(Orientation::Vertical, Theme::Spacing);
				list->IsVisibleFunc = [this]() { return _hasData; };

				auto source = std::make_shared<OptionForm::Source>();
				source->IsRoundOnly = true;
				source->GetValue = [this](const ServerOption& option, Json::Value& value) { value = GetCurrent(option); };
				source->SetValue = [this](const ServerOption& option, const Json::Value& value) { Change(option, value); };
				source->IsOwn = [this](const ServerOption& option) { return (GetCurrent(option) != GetMember(_savedOptions, option)); };
				source->ResetValue = [this](const ServerOption& option) { Change(option, GetMember(_savedOptions, option)); };
				source->UnsetValue = [this](const ServerOption& option) { Change(option, Json::Value()); };
				source->GetNote = [this](const ServerOption& option) {
					const Json::Value& saved = GetMember(_savedOptions, option);
					// TRANSLATORS: Value of an option in the configuration, if it differs from the one in the running round
					return (GetCurrent(option) != saved ? _fx("admin", "Saved: {}", OptionForm::DescribeValue(option, saved)) : String());
				};
				source->IsVisible = [this](const ServerOption& option) {
					return (_showsAll || option.IsUsedBy(GetGameMode()));
				};
				source->ResetTooltip = _x("admin", "Use the saved value");
				OptionForm::Create(_context, *list, source);

				auto* bar = content.Add<Stack>(Orientation::Horizontal, Theme::Spacing);
				bar->IsVisibleFunc = [this]() { return HasChanges(); };
				auto* barText = bar->Add<Label>(StringView(), Theme::TextWarning);
				barText->Flex = 1.0f;
				barText->TextFunc = [this]() { return String(NeedsRestart() ? _x("admin", "The round will be restarted") : _x("admin", "The round goes on")); };
				auto* apply = bar->Add<Button>(_x("admin", "Apply"), StockIcon::Check, [this]() { Apply(); });
				apply->Style = ButtonStyle::Accent;
				bar->Add<Button>(_x("admin", "Discard"), StockIcon::None, [this]() { Discard(); });

				// Reading them takes a while, so they're ready once a level is chosen
				_context.GetLevels();

				if (_context.GetClient().GetSnapshot().Page == GetPage()) {
					OnSnapshot(_context.GetClient().GetSnapshot());
				}
			}

			void OnSnapshot(const AdminSnapshot& snapshot) override
			{
				_round = snapshot.Round;
				Json::Value options, savedOptions;
				if (Utils::JsonFile::Parse(_round.Options, options) && options.isObject() && Utils::JsonFile::Parse(_round.SavedOptions, savedOptions) && savedOptions.isObject()) {
					_options = Death::move(options);
					_savedOptions = Death::move(savedOptions);
					_hasData = true;
				}
			}

		private:
			IPanelContext& _context;
			AdminRound _round;
			Json::Value _options;
			Json::Value _savedOptions;
			// What isn't used yet, null lets the game mode decide
			Json::Value _changes;
			String _newLevel;
			bool _showsAll;
			bool _hasData;

			static const Json::Value& GetMember(const Json::Value& values, const ServerOption& option) {
				return values[std::string_view(option.Name)];
			}

			const Json::Value& GetCurrent(const ServerOption& option) const {
				return GetMember(_changes.isMember(std::string_view(option.Name)) ? _changes : _options, option);
			}

			MpGameMode GetGameMode() const
			{
				std::string_view name;
				return (GetCurrent(*ServerOption::Find("GameMode"_s)).get(name) == Json::SUCCESS ? ServerOption::NameToGameMode(name) : MpGameMode::Unknown);
			}

			void Change(const ServerOption& option, const Json::Value& value)
			{
				std::string name(option.Name.data(), option.Name.size());
				if (value == GetMember(_options, option)) {
					_changes.removeMember(name);
				} else {
					_changes[name] = value;
				}
			}

			bool HasChanges() const {
				return (!_changes.empty() || !_newLevel.empty());
			}

			bool NeedsRestart() const
			{
				if (!_newLevel.empty()) {
					return true;
				}
				for (auto it = _changes.begin(); it != _changes.end(); ++it) {
					const ServerOption* option = ServerOption::Find(std::string_view(it.name()));
					if (option != nullptr && !option->HasFlag(ServerOptionFlags::Live)) {
						return true;
					}
				}
				return false;
			}

			void Discard()
			{
				_changes = Json::Value(Json::objectValue);
				_newLevel = {};
			}

			void Apply()
			{
				std::string text = Utils::JsonFile::ToString(_changes, true, true);
				_context.Execute(AdminAction(AdminActionType::ChangeRound, _newLevel, StringView(text.data(), text.size())), _x("admin", "The round was changed"), [this, changes = _changes, newLevel = _newLevel](StringView) {
					// What was changed again after it was sent isn't used yet
					for (auto it = changes.begin(); it != changes.end(); ++it) {
						std::string name(std::string_view(it.name()));
						if (!_changes.isMember(name)) {
							_changes[name] = static_cast<const Json::Value&>(_options)[name];
						} else if (_changes[name] == *it) {
							_changes.removeMember(name);
						}
					}
					if (_newLevel == newLevel) {
						_newLevel = {};
					}
				});
			}

			Button* AddAction(Stack& buttons, StringView text, AdminActionType type, StringView message)
			{
				return buttons.Add<Button>(text, StockIcon::None, [this, type, message = String(message)]() {
					_context.Execute(AdminAction(type, {}), message);
				});
			}
		};
	}

	std::unique_ptr<IPanelPage> CreateRoundPage(IPanelContext& context)
	{
		return std::make_unique<RoundPage>(context);
	}
}

#endif
