#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <Containers/ArrayView.h>
#include <Containers/DateTime.h>
#include <Containers/SmallVector.h>
#include <Containers/String.h>

#include <Core/Json/Json.h>

using namespace Death::Containers;

namespace Jazz2::Multiplayer
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Json::JsonValue;
#endif

	/**
		@brief Message a server shows to its players by itself

		Either repeated after a given time, or shown at a time of day, on all days, on some days of the week, or on a single date.
	*/
	struct Announcement
	{
		/** @brief Shortest time between two repetitions in seconds */
		static constexpr std::int64_t MinIntervalSecs = 30;
		/** @brief Longest message in bytes */
		static constexpr std::size_t MaxMessageLength = 500;

		/** @brief Message, can contain `{ServerName}` and `{PlayerCount}` */
		String Message;
		/** @brief Time between two repetitions, zero if it's shown at a time of day */
		TimeSpan Interval;
		/** @brief Minutes since midnight in the time zone of the server, only without @ref Interval */
		std::int32_t MinuteOfDay;
		/** @brief Days of the week it's shown on, the lowest bit is Sunday, zero for all of them */
		std::uint8_t Days;
		/** @brief The only date it's shown on, the year is zero if there's none */
		std::int32_t Year;
		/** @brief Month of the date, from 1 */
		std::int32_t Month;
		/** @brief Day of the date, from 1 */
		std::int32_t Day;
		/** @brief Whether it's shown in the middle of the screen, otherwise in the chat */
		bool IsAlert;

		/** @brief Creates an empty announcement */
		Announcement();

		/** @brief Reads the announcement from the configuration, returns `false` and why if it's not valid */
		static bool TryRead(const JsonValue& value, Announcement& announcement, String& error);
		/** @brief Writes the announcement into the configuration */
		void Write(JsonValue& value) const;

		/** @brief Returns when it should be shown for the first time after the given time, invalid if never */
		DateTime GetNextTime(DateTime after) const;

		/** @brief Equality operator */
		bool operator==(const Announcement& other) const;
	};

	/**
		@brief Decides when announcements are shown

		It's asked in every frame, but only the real time matters. Something that should have been shown while it wasn't asked
		(e.g., a level was loading) comes the next time, but only once.
	*/
	class AnnouncementScheduler
	{
	public:
		/** @brief Most messages shown only once that can wait at the same time */
		static constexpr std::size_t MaxWaitingCount = 100;

		/** @brief Announcement waiting to be shown */
		struct Item
		{
			/** @brief What is shown */
			Announcement Content;
			/** @brief When it's shown the next time, invalid if never */
			DateTime NextTime;
			/** @brief Number it can be cancelled by, zero if it comes from the configuration */
			std::uint32_t Number;
		};

		/** @brief Creates a new instance */
		AnnouncementScheduler();

		/** @brief Sets announcements of the configuration, the ones that were there already keep their time */
		void SetAnnouncements(ArrayView<const Announcement> announcements, DateTime now);
		/** @brief Adds a message shown only once, returns the number it can be cancelled by, zero if too many of them are waiting already */
		std::uint32_t AddOnce(StringView message, bool isAlert, DateTime time);
		/** @brief Cancels a message shown only once, returns `false` if there's none with the number */
		bool Cancel(std::uint32_t number);
		/** @brief Returns everything that is waiting */
		ArrayView<const Item> GetItems() const;

		/** @brief Adds what should be shown now to the list and plans the next time */
		void TakeDue(DateTime now, SmallVectorImpl<Announcement>& due);

	private:
		SmallVector<Item, 0> _items;
		std::uint32_t _lastNumber;
	};
}

#endif
