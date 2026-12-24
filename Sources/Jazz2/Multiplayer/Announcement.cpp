#include "Announcement.h"

#if defined(WITH_MULTIPLAYER)

#include <string>

#include <Base/Format.h>
#include <Containers/StaticArray.h>
#include <Containers/StringStlView.h>
#include <Containers/StringUtils.h>

#include <jsoncpp/json.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr StringView DayNames[] = { "Sun"_s, "Mon"_s, "Tue"_s, "Wed"_s, "Thu"_s, "Fri"_s, "Sat"_s };

		// Reads numbers of one or two (the first one up to four) digits separated by the character
		bool TryReadNumbers(StringView value, char separator, ArrayView<std::int32_t> numbers)
		{
			for (std::size_t i = 0; i < numbers.size(); i++) {
				auto parts = value.partition(separator);
				StringView number = parts[0];
				if (number.empty() || number.size() > (i == 0 ? 4 : 2) || (i + 1 < numbers.size()) == parts[1].empty()) {
					return false;
				}
				numbers[i] = 0;
				for (char c : number) {
					if (c < '0' || c > '9') {
						return false;
					}
					numbers[i] = numbers[i] * 10 + (c - '0');
				}
				value = parts[2];
			}
			return true;
		}

		bool TryReadDay(StringView value, std::uint8_t& days)
		{
			String name = StringUtils::lowercase(value.trimmed());
			for (std::size_t i = 0; i < 7; i++) {
				// Also whole names, as they're usually written
				if (name.size() >= 3 && name.hasPrefix(StringUtils::lowercase(DayNames[i]))) {
					days |= std::uint8_t(1 << i);
					return true;
				}
			}
			return false;
		}
	}

	Announcement::Announcement()
		: Interval(TimeSpan::FromSeconds(0)), MinuteOfDay(0), Days(0), Year(0), Month(0), Day(0), IsAlert(false)
	{
	}

	bool Announcement::TryRead(const Json::Value& value, Announcement& announcement, String& error)
	{
		announcement = Announcement();
		if (!value.isObject()) {
			error = "it is not an object"_s;
			return false;
		}

		std::string_view text;
		if (!value.isMember("Message") || value["Message"].get(text) != Json::SUCCESS || StringView(text).trimmed().empty()) {
			error = "it has no message"_s;
			return false;
		}
		announcement.Message = StringView(text).trimmed();
		if (announcement.Message.size() > MaxMessageLength) {
			error = format("the message is longer than {} bytes", std::uint32_t(MaxMessageLength));
			return false;
		}

		if (value.isMember("Display")) {
			String display = (value["Display"].get(text) == Json::SUCCESS ? StringUtils::lowercase(StringView(text)) : String());
			if (display != "alert"_s && display != "chat"_s) {
				error = "\"Display\" has to be \"Chat\" or \"Alert\""_s;
				return false;
			}
			announcement.IsAlert = (display == "alert"_s);
		}

		std::int64_t intervalSecs;
		bool hasInterval = value.isMember("IntervalSecs");
		if (hasInterval == value.isMember("Time")) {
			error = "it needs either \"IntervalSecs\" or \"Time\""_s;
			return false;
		}
		if (hasInterval) {
			if (value["IntervalSecs"].get(intervalSecs) != Json::SUCCESS || intervalSecs < MinIntervalSecs || intervalSecs > INT32_MAX) {
				error = format("\"IntervalSecs\" has to be at least {}", MinIntervalSecs);
				return false;
			}
			announcement.Interval = TimeSpan::FromSeconds(intervalSecs);
			return true;
		}

		std::int32_t time[2];
		if (value["Time"].get(text) != Json::SUCCESS || !TryReadNumbers(StringView(text).trimmed(), ':', time) || time[0] > 23 || time[1] > 59) {
			error = "\"Time\" has to be a time of day like \"19:45\""_s;
			return false;
		}
		announcement.MinuteOfDay = time[0] * 60 + time[1];

		if (value.isMember("Date")) {
			std::int32_t date[3];
			if (value["Date"].get(text) != Json::SUCCESS || !TryReadNumbers(StringView(text).trimmed(), '-', date) || date[0] < 1970 ||
				date[1] < 1 || date[1] > 12 || date[2] < 1 || date[2] > 31) {
				error = "\"Date\" has to be a date like \"2026-12-24\""_s;
				return false;
			}
			announcement.Year = date[0];
			announcement.Month = date[1];
			announcement.Day = date[2];
		} else if (value.isMember("Days")) {
			const Json::Value& days = value["Days"];
			bool success = days.isArray();
			for (std::uint32_t i = 0; success && i < days.size(); i++) {
				success = (days[Json::ArrayIndex(i)].get(text) == Json::SUCCESS && TryReadDay(StringView(text), announcement.Days));
			}
			if (!success) {
				error = "\"Days\" has to be a list like [ \"Mon\", \"Fri\" ]"_s;
				return false;
			}
		}
		return true;
	}

	void Announcement::Write(Json::Value& value) const
	{
		auto toString = [](StringView text) {
			return std::string(text.data(), text.size());
		};

		value = Json::Value(Json::objectValue);
		value["Message"] = toString(Message);
		if (Interval.GetValue() > 0) {
			value["IntervalSecs"] = Json::Value::Int64(Interval.GetTotalSeconds());
		} else {
			value["Time"] = toString(format("{:.2}:{:.2}", MinuteOfDay / 60, MinuteOfDay % 60));
			if (Year != 0) {
				value["Date"] = toString(format("{:.4}-{:.2}-{:.2}", Year, Month, Day));
			} else if (Days != 0) {
				Json::Value days(Json::arrayValue);
				for (std::size_t i = 0; i < 7; i++) {
					if ((Days & (1 << i)) != 0) {
						days.append(toString(DayNames[i]));
					}
				}
				value["Days"] = days;
			}
		}
		if (IsAlert) {
			value["Display"] = "Alert";
		}
	}

	DateTime Announcement::GetNextTime(DateTime after) const
	{
		if (Interval.GetValue() > 0) {
			return after + Interval;
		}

		std::int32_t hour = MinuteOfDay / 60;
		std::int32_t minute = MinuteOfDay % 60;
		if (Year != 0) {
			DateTime time(Year, Month - 1, Day, hour, minute);
			return (time.IsValid() && time > after ? time : DateTime());
		}

		// Days are counted from noon, so a day with 23 or 25 hours doesn't skip or repeat one
		auto today = after.Partitioned();
		DateTime noon(today.Year, today.Month, today.Day, 12, 0);
		for (std::int32_t i = 0; i <= 7; i++) {
			DateTime day = noon + TimeSpan::FromSeconds(std::int64_t(i) * 24 * 60 * 60);
			auto parts = day.Partitioned();
			if (Days != 0 && (Days & (1 << parts.GetWeekDay())) == 0) {
				continue;
			}
			DateTime time(parts.Year, parts.Month, parts.Day, hour, minute);
			if (time > after) {
				return time;
			}
		}
		return {};
	}

	bool Announcement::operator==(const Announcement& other) const
	{
		return (Message == other.Message && Interval.GetValue() == other.Interval.GetValue() && MinuteOfDay == other.MinuteOfDay &&
			Days == other.Days && Year == other.Year && Month == other.Month && Day == other.Day && IsAlert == other.IsAlert);
	}

	AnnouncementScheduler::AnnouncementScheduler()
		: _lastNumber(0)
	{
	}

	void AnnouncementScheduler::SetAnnouncements(ArrayView<const Announcement> announcements, DateTime now)
	{
		SmallVector<Item, 0> items;
		for (const Announcement& announcement : announcements) {
			DateTime nextTime = announcement.GetNextTime(now);
			for (Item& item : _items) {
				if (item.Number == 0 && item.Content == announcement) {
					nextTime = item.NextTime;
					// Another one with the same content gets the time of another one of the previous ones
					item.Number = UINT32_MAX;
					break;
				}
			}
			items.push_back(Item{ announcement, nextTime, 0 });
		}
		for (Item& item : _items) {
			if (item.Number != 0 && item.Number != UINT32_MAX) {
				items.push_back(Death::move(item));
			}
		}
		_items = Death::move(items);
	}

	std::uint32_t AnnouncementScheduler::AddOnce(StringView message, bool isAlert, DateTime time)
	{
		Item item;
		item.Content.Message = message;
		item.Content.IsAlert = isAlert;
		item.NextTime = time;
		item.Number = ++_lastNumber;
		_items.push_back(Death::move(item));
		return _lastNumber;
	}

	bool AnnouncementScheduler::Cancel(std::uint32_t number)
	{
		for (std::size_t i = 0; i < _items.size(); i++) {
			if (number != 0 && _items[i].Number == number) {
				_items.erase(&_items[i]);
				return true;
			}
		}
		return false;
	}

	ArrayView<const AnnouncementScheduler::Item> AnnouncementScheduler::GetItems() const
	{
		return { _items.data(), _items.size() };
	}

	void AnnouncementScheduler::TakeDue(DateTime now, SmallVectorImpl<Announcement>& due)
	{
		for (std::size_t i = 0; i < _items.size(); ) {
			Item& item = _items[i];
			if (item.NextTime.IsValid() && item.NextTime <= now) {
				due.push_back(item.Content);
				if (item.Number != 0) {
					_items.erase(&item);
					continue;
				}
				item.NextTime = item.Content.GetNextTime(now);
			} else if (item.Content.Interval.GetValue() > 0 && item.NextTime > now + item.Content.Interval) {
				// The clock of the server was set back, it would be silent until it catches up
				item.NextTime = now + item.Content.Interval;
			}
			i++;
		}
	}
}

#endif
