#include "OptionForm.h"

#if defined(WITH_ADMIN_PANEL)

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>
#include <Core/Json/JsonValue.h>
#include <IO/FileSystem.h>

using namespace Death;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::UI::Administration
{
	namespace
	{
		class OptionsPage : public IPanelPage
		{
		public:
			explicit OptionsPage(IPanelContext& context)
				: _context(context), _onlyChanged(false)
			{
			}

			AdminPage GetPage() const override {
				return AdminPage::Options;
			}

			StringView GetTitle() const override {
				// TRANSLATORS: Page of the administration panel with options of the server
				return _x("admin", "Options");
			}

			void Create(Stack& content) override
			{
				PanelParts::AddIncludeNotice(_context, content);

				auto* top = content.Add<Stack>(Orientation::Horizontal, Theme::Spacing);
				auto* search = top->Add<TextBox>(_filter);
				search->Flex = 1.0f;
				search->Placeholder = _x("admin", "Search");
				search->OnChanged = [this](StringView text) { _filter = text; };
				// TRANSLATORS: Shows only options that are set in the configuration file, the rest has default values
				top->Add<CheckBox>(_x("admin", "Only set ones"), [this]() { return _onlyChanged; }, [this](bool value) { _onlyChanged = value; });

				auto* scroll = content.Add<ScrollView>();
				scroll->Flex = 1.0f;
				auto* list = scroll->SetContent<Stack>(Orientation::Vertical, Theme::Spacing);
				list->IsVisibleFunc = [this]() { return (_context.GetDraft().GetRevision() != 0); };

				auto source = std::make_shared<OptionForm::Source>();
				source->GetValue = [this](const ServerOption& option, JsonValue& value) { value = _context.GetDraft().GetValue(option.Name); };
				source->SetValue = [this](const ServerOption& option, const JsonValue& value) { _context.GetDraft().SetValue(option.Name, value); };
				source->IsOwn = [this](const ServerOption& option) {
					// One that is the same as without it has nothing to go back to
					const auto& draft = _context.GetDraft();
					return (draft.IsOwn(option.Name) && (option.HasFlag(ServerOptionFlags::Secret) || draft.GetValue(option.Name) != draft.GetInheritedValue(option.Name)));
				};
				source->ResetValue = [this](const ServerOption& option) { _context.GetDraft().ResetValue(option.Name); };
				source->UnsetValue = [this](const ServerOption& option) { _context.GetDraft().ResetValue(option.Name); };
				source->CanUnset = [this](const ServerOption& option) { return _context.GetDraft().GetInheritedValue(option.Name).IsNull(); };
				source->IsSecretSet = [this](const ServerOption& option) { return _context.GetDraft().IsSecretSet(option.Name); };
				source->GetNote = [this](const ServerOption& option) {
					const auto& draft = _context.GetDraft();
					StringView origin = (draft.IsOwn(option.Name) ? StringView() : draft.GetOrigin(option.Name));
					// TRANSLATORS: Where a value of an option comes from, {} is name of an included file
					return (origin.empty() ? String() : _fx("admin", "from {}", fs::GetFileName(origin)));
				};
				source->IsVisible = [this](const ServerOption& option) {
					if (_onlyChanged && !_context.GetDraft().IsOwn(option.Name) && _context.GetDraft().GetOrigin(option.Name).empty()) {
						return false;
					}
					return (_filter.empty() || PanelParts::MatchesFilter(String(OptionForm::GetLabel(option) + " "_s + option.Name + " "_s + OptionForm::GetDescription(option)), _filter));
				};
				source->IsReadOnly = [this]() { return !PanelParts::CanChangeConfig(_context); };
				source->ResetTooltip = _x("admin", "Use the default value");
				OptionForm::Create(_context, *list, source);
			}

			void OnSnapshot(const AdminSnapshot& snapshot) override
			{
				// Everything is in the draft
			}

		private:
			IPanelContext& _context;
			String _filter;
			bool _onlyChanged;
		};
	}

	std::unique_ptr<IPanelPage> CreateOptionsPage(IPanelContext& context)
	{
		return std::make_unique<OptionsPage>(context);
	}
}

#endif
