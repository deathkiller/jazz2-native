#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <Containers/ArrayView.h>
#include <Containers/String.h>
#include <Containers/StringView.h>

#include <jsoncpp/forwards.h>

namespace Jazz2::Utils
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Containers::ArrayView;
	using Death::Containers::String;
	using Death::Containers::StringView;
#endif

	/**
		@brief Changes the text of a JSON file written by hand as little as possible

		Only the values that differ are replaced, so comments, the order of members and the formatting of everything else stay
		as they are, byte for byte. New members go to the end of the object they belong to.
	*/
	class JsonTextUpdater
	{
	public:
		JsonTextUpdater() = delete;

		/**
		 * @brief Changes a text so that it holds another value
		 *
		 * @param text		Text to change, has to hold a JSON object
		 * @param value		What the text should hold, usually the parsed text with some of its values changed
		 * @param keyOrder	Members written first if a whole object is added, in this order
		 * @param result	Receives the changed text
		 *
		 * The result is parsed again and compared with @p value, returns `false` if it doesn't match or if the text can't be read.
		 */
		static bool Update(StringView text, const Json::Value& value, ArrayView<const StringView> keyOrder, String& result);
	};
}

#endif
