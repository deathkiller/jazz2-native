#if defined(WITH_ANGELSCRIPT)

#include "RegularExpression.h"

#include <algorithm>

#include <Environment.h>
#include <Base/Format.h>
#include <Containers/SmallVector.h>
#include <Containers/StringConcatenable.h>

#define PCRE2_CODE_UNIT_WIDTH 8
#define PCRE2_STATIC
#include <pcre2/src/pcre2.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::Scripting
{
	namespace
	{
		constexpr std::size_t MaxExpressionLength = 1024;
		// The library goes through nested groups and through every repetition of a group recursively
		constexpr std::size_t MaxOpenGroups = 32;
		constexpr std::uint32_t MaxGroupRepetitions = 100;
		constexpr std::size_t MaxTextLength = 16 * 1024;
		constexpr std::size_t MaxOutputLength = 1024 * 1024;
		// Some expressions would try all possibilities for years. This is divided by sizes of the text and the expression to get
		// the number of steps, because a single step can go through all of both
		constexpr std::size_t MaxWork = 256 * 1024 * 1024;
		constexpr std::uint32_t MaxMemoryKB = 8 * 1024;
		// Steps are counted from zero for every place where a match can begin, so there is also a limit for the whole operation
		constexpr std::uint64_t MaxTimeMs = 500;

		bool IsDigit(char c)
		{
			return (c >= '0' && c <= '9');
		}

		bool IsLetter(char c)
		{
			return ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
		}

		// Checks an expression of the ECMAScript grammar and writes it in the syntax of PCRE2
		class ExpressionTranslator
		{
		public:
			ExpressionTranslator(StringView expression)
				: _expression(expression), _position(0)
			{
			}

			StringView GetOutput() const {
				return { _output.data(), _output.size() };
			}
			StringView GetError() const {
				return _error;
			}
			std::size_t GetPosition() const {
				return _position;
			}

			bool Translate()
			{
				// Whether a quantifier can follow
				bool canRepeat = false;
				bool isAfterGroup = false;
				while (_position < _expression.size()) {
					std::size_t first = _position;
					char c = _expression[_position++];
					bool isGroupRepeated = isAfterGroup;
					isAfterGroup = false;
					switch (c) {
						case '\\':
							if (!TranslateEscape(canRepeat)) {
								return false;
							}
							break;
						case '[':
							if (!TranslateClass()) {
								return false;
							}
							canRepeat = true;
							break;
						case '(': {
							Group group = { 0, true };
							if (Accept('?')) {
								char kind = (_position < _expression.size() ? _expression[_position++] : '\0');
								if (kind != ':' && kind != '=' && kind != '!') {
									return Fail("Unknown type of a group"_s);
								}
								group.CanRepeat = (kind == ':');
							} else {
								_closedGroups.push_back(false);
								group.Number = std::uint32_t(_closedGroups.size());
							}
							if (_openGroups.size() >= MaxOpenGroups) {
								return Fail("Too many nested groups"_s);
							}
							_openGroups.push_back(group);
							Write(_expression.slice(first, _position));
							canRepeat = false;
							break;
						}
						case ')': {
							if (_openGroups.empty()) {
								return Fail("Unexpected end of a group"_s);
							}
							Group group = _openGroups.pop_back_val();
							if (group.Number != 0) {
								_closedGroups[group.Number - 1] = true;
							}
							_output.push_back(c);
							canRepeat = group.CanRepeat;
							isAfterGroup = true;
							break;
						}
						case '*': case '+': case '?': case '{': {
							if (!canRepeat) {
								return Fail("Nothing to repeat"_s);
							}
							if (c == '{') {
								std::uint32_t min, max;
								bool isValid = ReadNumber(min);
								max = min;
								if (isValid && Accept(',') && ReadNumber(max)) {
									isValid = (min <= max);
								}
								if (!isValid || !Accept('}')) {
									return Fail("Invalid number of repetitions"_s);
								}
								if (isGroupRepeated && std::max(min, max) > MaxGroupRepetitions) {
									return Fail("Too many repetitions of a group"_s);
								}
							}
							Accept('?');
							Write(_expression.slice(first, _position));
							canRepeat = false;
							break;
						}
						case '^': case '$': case '|':
							_output.push_back(c);
							canRepeat = false;
							break;
						case '.':
							// Neither character of "\r\n" matches, although only "\n" separates lines for the two above
							Write("[^\\n\\r]"_s);
							canRepeat = true;
							break;
						case ']': case '}':
							return Fail("Unexpected bracket"_s);
						default:
							WriteCharacter(c);
							canRepeat = true;
							break;
					}
				}

				return (_openGroups.empty() || Fail("Missing end of a group"_s));
			}

		private:
			struct Group
			{
				// Zero if it isn't captured
				std::uint32_t Number;
				bool CanRepeat;
			};

			enum class Item
			{
				Invalid,
				Character,
				Class
			};

			StringView _expression;
			std::size_t _position;
			SmallVector<char, 256> _output;
			SmallVector<Group, 8> _openGroups;
			// Whether the end of each captured group was already reached
			SmallVector<bool, 16> _closedGroups;
			StringView _error;

			bool Fail(StringView error)
			{
				_error = error;
				return false;
			}

			bool Accept(char c)
			{
				if (_position >= _expression.size() || _expression[_position] != c) {
					return false;
				}
				_position++;
				return true;
			}

			bool ReadNumber(std::uint32_t& value)
			{
				constexpr std::uint32_t MaxValue = 1000000;

				std::size_t first = _position;
				value = 0;
				while (_position < _expression.size() && IsDigit(_expression[_position])) {
					value = std::min(value * 10 + std::uint32_t(_expression[_position++] - '0'), MaxValue);
				}
				return (_position > first);
			}

			void Write(StringView text)
			{
				_output.append(text.begin(), text.end());
			}

			void WriteCharacter(char c)
			{
				// Only letters and digits get another meaning by a backslash, everything else loses it
				if (!IsLetter(c) && !IsDigit(c)) {
					_output.push_back('\\');
				}
				_output.push_back(c);
			}

			bool TranslateEscape(bool& canRepeat)
			{
				if (Accept('b') || Accept('B')) {
					Write(_expression.slice(_position - 2, _position));
					canRepeat = false;
					return true;
				}

				canRepeat = true;
				char character = '\0';
				std::size_t first = _position;
				std::uint32_t number;
				if (ReadNumber(number)) {
					if (number != 0) {
						if (number > _closedGroups.size() || !_closedGroups[number - 1]) {
							return Fail("Reference to an unknown group"_s);
						}
						Write("\\g{"_s);
						Write(_expression.slice(first, _position));
						Write("}"_s);
						return true;
					}
				} else {
					Item item = ReadEscape(character);
					if (item != Item::Character) {
						return (item == Item::Class);
					}
				}
				WriteCharacter(character);
				return true;
			}

			bool TranslateClass()
			{
				_output.push_back('[');
				if (Accept('^')) {
					_output.push_back('^');
				}
				while (!Accept(']')) {
					char from, to;
					Item item = ReadClassItem(from);
					if (item == Item::Invalid) {
						return false;
					}
					if (item == Item::Class) {
						continue;
					}
					if (Accept('-')) {
						if (_position < _expression.size() && _expression[_position] == ']') {
							// It isn't a range at the end
							WriteCharacter(from);
							from = '-';
						} else {
							item = ReadClassItem(to);
							if (item == Item::Invalid) {
								return false;
							}
							if (item == Item::Class || std::uint8_t(to) < std::uint8_t(from)) {
								return Fail("Invalid range of characters"_s);
							}
							WriteCharacter(from);
							_output.push_back('-');
							from = to;
						}
					}
					WriteCharacter(from);
				}
				_output.push_back(']');
				return true;
			}

			// Class of characters is written right away, a single character is only returned
			Item ReadClassItem(char& character)
			{
				if (_position >= _expression.size()) {
					Fail("Missing end of a class"_s);
					return Item::Invalid;
				}

				character = _expression[_position++];
				if (character == '\\') {
					std::uint32_t number;
					if (ReadNumber(number)) {
						if (number != 0) {
							Fail("Reference to a group in a class"_s);
							return Item::Invalid;
						}
						character = '\0';
					} else if (Accept('b')) {
						character = '\b';
					} else {
						return ReadEscape(character);
					}
				} else if (character == '[' && _position < _expression.size()) {
					char kind = _expression[_position];
					if (kind == ':' || kind == '.' || kind == '=') {
						constexpr StringView Names[] = { "alnum"_s, "alpha"_s, "blank"_s, "cntrl"_s, "digit"_s, "graph"_s, "lower"_s,
							"print"_s, "punct"_s, "space"_s, "upper"_s, "xdigit"_s };

						StringView rest = _expression.exceptPrefix(_position + 1);
						for (StringView name : Names) {
							if (kind == ':' && rest.hasPrefix(name) && rest.exceptPrefix(name.size()).hasPrefix(":]"_s)) {
								std::size_t length = name.size() + 3;
								Write(_expression.slice(_position - 1, _position + length));
								_position += length;
								return Item::Class;
							}
						}
						Fail("Unknown class"_s);
						return Item::Invalid;
					}
				}
				return Item::Character;
			}

			Item ReadEscape(char& character)
			{
				if (_position >= _expression.size()) {
					Fail("Nothing after a backslash"_s);
					return Item::Invalid;
				}

				character = _expression[_position++];
				switch (character) {
					case 'd': case 'D': case 's': case 'S': case 'w': case 'W':
						_output.push_back('\\');
						_output.push_back(character);
						return Item::Class;
					case 'f': character = '\f'; break;
					case 'n': character = '\n'; break;
					case 'r': character = '\r'; break;
					case 't': character = '\t'; break;
					case 'v': character = '\v'; break;
					case 'c':
						if (_position >= _expression.size() || !IsLetter(_expression[_position])) {
							Fail("Invalid control character"_s);
							return Item::Invalid;
						}
						character = char(_expression[_position++] % 32);
						break;
					case 'x': case 'u': {
						std::uint32_t value = 0;
						for (std::int32_t left = (character == 'x' ? 2 : 4); left > 0; left--) {
							char c = (_position < _expression.size() ? _expression[_position++] : '\0');
							char lower = char(c | 0x20);
							if (!IsDigit(c) && (lower < 'a' || lower > 'f')) {
								Fail("Invalid hexadecimal number"_s);
								return Item::Invalid;
							}
							value = value * 16 + std::uint32_t(IsDigit(c) ? c - '0' : lower - 'a' + 10);
						}
						if (value > 0xFF) {
							Fail("Character out of range"_s);
							return Item::Invalid;
						}
						character = char(value);
						break;
					}
				}
				return Item::Character;
			}
		};
	}

	RegularExpression::RegularExpression(StringView expression, bool ignoreCase)
		: _code(nullptr), _codeSize(0), _matchContext(nullptr), _matchData(nullptr), _isMatched(false), _endTimeMs(0)
	{
		if (expression.size() > MaxExpressionLength) {
			_error = "Expression is too long"_s;
			return;
		}

		ExpressionTranslator translator(expression);
		if (!translator.Translate()) {
			_error = format("{} at position {}", translator.GetError(), translator.GetPosition());
			return;
		}

		pcre2_compile_context* compileContext = pcre2_compile_context_create(nullptr);
		pcre2_set_newline(compileContext, PCRE2_NEWLINE_LF);

		// The callout is reached first at every place where a match can begin
		String translated = "(?C)"_s + translator.GetOutput();
		std::uint32_t options = PCRE2_MULTILINE | PCRE2_ALT_CIRCUMFLEX | PCRE2_ALLOW_EMPTY_CLASS | PCRE2_MATCH_UNSET_BACKREF;
		if (ignoreCase) {
			options |= PCRE2_CASELESS;
		}
		int errorCode;
		PCRE2_SIZE errorOffset;
		_code = pcre2_compile(PCRE2_SPTR(translated.data()), translated.size(), options, &errorCode, &errorOffset, compileContext);
		pcre2_compile_context_free(compileContext);
		if (_code == nullptr) {
			SetError(errorCode);
			return;
		}

		pcre2_pattern_info(_code, PCRE2_INFO_SIZE, &_codeSize);
		_matchData = pcre2_match_data_create_from_pattern(_code, nullptr);
		_matchContext = pcre2_match_context_create(nullptr);
		pcre2_set_heap_limit(_matchContext, MaxMemoryKB);
		pcre2_set_callout(_matchContext, [](pcre2_callout_block*, void* param) -> int {
			bool isTimeLeft = (Environment::QueryCoarseInterruptTimeAsMs() < static_cast<RegularExpression*>(param)->_endTimeMs);
			return (isTimeLeft ? 0 : PCRE2_ERROR_MATCHLIMIT);
		}, this);
	}

	RegularExpression::~RegularExpression()
	{
		pcre2_match_context_free(_matchContext);
		pcre2_match_data_free(_matchData);
		pcre2_code_free(_code);
	}

	bool RegularExpression::Match(StringView text)
	{
		_endTimeMs = Environment::QueryCoarseInterruptTimeAsMs() + MaxTimeMs;
		return Run(text, 0, PCRE2_ANCHORED | PCRE2_ENDANCHORED);
	}

	bool RegularExpression::Search(StringView text)
	{
		_endTimeMs = Environment::QueryCoarseInterruptTimeAsMs() + MaxTimeMs;
		return Run(text, 0, 0);
	}

	String RegularExpression::Replace(StringView text, StringView replacement)
	{
		_endTimeMs = Environment::QueryCoarseInterruptTimeAsMs() + MaxTimeMs;
		SmallVector<char, 0> output;
		std::size_t copiedTo = 0;
		PCRE2_SIZE offset = 0;
		std::uint32_t options = 0;
		while (Run(text, offset, options)) {
			StringView match = GetGroup(0);
			StringView prefix = text.slice(text.begin() + copiedTo, match.begin());
			StringView suffix = text.suffix(match.end());
			output.append(prefix.begin(), prefix.end());

			for (std::size_t i = 0; i < replacement.size() && output.size() <= MaxOutputLength; i++) {
				StringView part = replacement.slice(i, i + 1);
				if (part[0] == '$' && i + 1 < replacement.size()) {
					char next = replacement[++i];
					switch (next) {
						case '$': break;
						case '&': part = match; break;
						case '`': part = prefix; break;
						case '\'': part = suffix; break;
						default: {
							std::size_t first = i - 1;
							std::uint32_t group = 0;
							if (IsDigit(next)) {
								group = std::uint32_t(next - '0');
								if (i + 1 < replacement.size() && IsDigit(replacement[i + 1])) {
									group = group * 10 + std::uint32_t(replacement[++i] - '0');
								}
							}
							part = (group == 0 ? replacement.slice(first, i + 1) : (group < GetGroupCount() ? GetGroup(group) : StringView()));
							break;
						}
					}
				}
				output.append(part.begin(), part.end());
			}

			copiedTo = std::size_t(match.end() - text.begin());
			if (output.size() > MaxOutputLength) {
				_error = "Replaced text is too long"_s;
				break;
			}
			// As in JJ2+, there is no other empty match after one that reached the end of the text
			if (copiedTo == text.size() || !pcre2_next_match(_matchData, &offset, &options)) {
				break;
			}
		}

		if (!_error.empty()) {
			return text;
		}
		output.append(text.begin() + copiedTo, text.end());
		return String(output.data(), output.size());
	}

	std::uint32_t RegularExpression::GetGroupCount() const
	{
		return (_isMatched ? pcre2_get_ovector_count(_matchData) : 0);
	}

	StringView RegularExpression::GetGroup(std::uint32_t index) const
	{
		if (index >= GetGroupCount()) {
			return {};
		}
		const PCRE2_SIZE* range = pcre2_get_ovector_pointer(_matchData) + index * 2;
		return (range[0] != PCRE2_UNSET ? _text.slice(range[0], range[1]) : StringView());
	}

	void RegularExpression::SetError(std::int32_t errorCode)
	{
		PCRE2_UCHAR message[256];
		std::int32_t length = pcre2_get_error_message(errorCode, message, sizeof(message));
		_error = String(reinterpret_cast<const char*>(message), std::size_t(std::max<std::int32_t>(length, 0)));
	}

	bool RegularExpression::Run(StringView text, std::size_t offset, std::uint32_t options)
	{
		_text = text;
		_isMatched = false;
		if (_code == nullptr) {
			return false;
		}
		if (text.size() > MaxTextLength) {
			_error = "Text is too long"_s;
			return false;
		}

		pcre2_set_match_limit(_matchContext, std::uint32_t(MaxWork / (text.size() + _codeSize)));
		std::int32_t result = pcre2_match(_code, PCRE2_SPTR(text.data()), text.size(), offset, options, _matchData, _matchContext);
		_isMatched = (result > 0);
		if (result < 0 && result != PCRE2_ERROR_NOMATCH) {
			SetError(result);
		}
		return _isMatched;
	}
}

#endif
