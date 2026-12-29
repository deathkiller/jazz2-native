#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AddressRange.h"

#include <Containers/DateTime.h>
#include <Containers/String.h>
#include <Containers/StringView.h>

#include <Core/Json/Json.h>

using namespace Death::Containers;

namespace Jazz2::Multiplayer
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Json::JsonValue;
#endif

	/**
		@brief Ban or mute of a player or an address

		Written in the configuration as a text, which is the reason, or as an object with @cpp "Name" @ce, @cpp "Reason" @ce,
		@cpp "By" @ce and @cpp "Until" @ce, of which only those that are known are there.
	*/
	struct AccessEntry
	{
		/** @brief Name the player had */
		String Name;
		/** @brief Reason or another comment */
		String Reason;
		/** @brief Name of the admin who added it */
		String By;
		/** @brief When it ends, invalid if never */
		DateTime Until;

		/** @brief Returns `true` if it already ended */
		bool IsExpired(DateTime now) const {
			return (Until.IsValid() && Until <= now);
		}

		/** @brief Reads the entry from the configuration, a value of a wrong type is as if it wasn't there */
		static AccessEntry Read(const JsonValue& value);
		/** @brief Writes the entry into the configuration, as a text if there's only a reason */
		void Write(JsonValue& value) const;
	};

	/** @brief Banned range of addresses */
	struct BannedAddress
	{
		/** @brief Range as it's written in the configuration */
		String Key;
		/** @brief Parsed range */
		AddressRange Range;
		/** @brief Whether @ref Key is a range of addresses, nobody is banned by it otherwise */
		bool IsValid;
		/** @brief Why it's banned */
		AccessEntry Entry;
	};

	/**
	 * @brief Parses a length of time
	 *
	 * A number with a unit --- `s`, `m`, `h`, `d` or `w`, also more of them together, as `1d12h`. Returns `false` if it isn't one.
	 */
	bool TryParseDuration(StringView value, TimeSpan& duration);
	/** @brief Returns when something that starts now ends, in whole seconds as it's written, never sooner than it should */
	DateTime GetEndTime(DateTime now, TimeSpan duration);
	/** @brief Converts a length of time to the string representation, with at most two units */
	String DurationToString(TimeSpan duration);
	/**
	 * @brief Parses a date and time
	 *
	 * As `2026-12-24T18:00:00Z`, or in the time zone of the server without the last letter. The letter in the middle can be a
	 * space and seconds can be left out. Returns `false` if it isn't one.
	 */
	bool TryParseTime(StringView value, DateTime& time);
	/** @brief Returns number of days in a month from 1 to 12 */
	std::int32_t GetDaysInMonth(std::int32_t year, std::int32_t month);
	/** @brief Converts a date and time to the string representation in UTC */
	String TimeToString(DateTime time);
}

#endif
