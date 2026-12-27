#pragma once

#if defined(WITH_ANGELSCRIPT) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <Containers/String.h>
#include <Containers/StringView.h>

using namespace Death::Containers;

struct pcre2_real_code_8;
struct pcre2_real_match_context_8;
struct pcre2_real_match_data_8;

namespace Jazz2::Scripting
{
	/**
		@brief Regular expression of a level script

		Accepts the ECMAScript grammar with the same meaning as in JJ2+, where `^` and `$` also match at every line. PCRE2 does
		the matching, because it reports errors without exceptions and its time and memory can be limited. The rest of its syntax
		is refused, as an expression can come from a script of any server.
	*/
	class RegularExpression
	{
	public:
		/** @brief Compiles an expression, @ref IsValid() returns whether it succeeded */
		RegularExpression(StringView expression, bool ignoreCase);
		~RegularExpression();

		RegularExpression(const RegularExpression&) = delete;
		RegularExpression& operator=(const RegularExpression&) = delete;

		/** @brief Returns `true` if the expression can be used */
		bool IsValid() const {
			return (_code != nullptr);
		}
		/** @brief Returns the last error, empty if there was none */
		StringView GetError() const {
			return _error;
		}

		/** @brief Returns `true` if the expression matches the whole text */
		bool Match(StringView text);
		/** @brief Returns `true` if the expression matches any part of the text */
		bool Search(StringView text);
		/**
		 * @brief Returns the text with every match replaced, or the same text if it fails
		 *
		 * The replacement can contain `$1` to `$99` for captured groups, `$&` for the whole match, `` $` `` for the text between
		 * the previous match and this one, `$'` for the text after it and `$$` for a dollar sign.
		 */
		String Replace(StringView text, StringView replacement);

		/** @brief Returns number of groups of the last match including the whole match, zero if there was no match */
		std::uint32_t GetGroupCount() const;
		/** @brief Returns a group of the last match as a part of the original text, empty if it didn't take part in the match */
		StringView GetGroup(std::uint32_t index) const;

	private:
		pcre2_real_code_8* _code;
		std::size_t _codeSize;
		pcre2_real_match_context_8* _matchContext;
		pcre2_real_match_data_8* _matchData;
		StringView _text;
		bool _isMatched;
		std::uint64_t _endTimeMs;
		String _error;

		void SetError(std::int32_t errorCode);
		bool Run(StringView text, std::size_t offset, std::uint32_t options);
	};
}

#endif
