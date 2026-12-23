#include "AccessEntry.h"

#if defined(WITH_MULTIPLAYER)

#include <string>

#include <Base/Format.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringStlView.h>

#include <jsoncpp/json.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr std::int64_t SecsPerMinute = 60;
		constexpr std::int64_t SecsPerHour = 60 * SecsPerMinute;
		constexpr std::int64_t SecsPerDay = 24 * SecsPerHour;
		constexpr std::int64_t SecsPerWeek = 7 * SecsPerDay;
		// Longer than anybody needs, and far from an overflow
		constexpr std::int64_t MaxDurationSecs = 100 * 366 * SecsPerDay;

		String ReadMember(const Json::Value& value, const char* name)
		{
			std::string_view text;
			return (value.isMember(name) && value[name].get(text) == Json::SUCCESS ? String(text) : String());
		}

		// Reads exactly the given number of digits
		bool TryReadDigits(StringView& value, std::size_t count, std::int32_t& number)
		{
			if (value.size() < count) {
				return false;
			}
			number = 0;
			for (std::size_t i = 0; i < count; i++) {
				if (value[i] < '0' || value[i] > '9') {
					return false;
				}
				number = number * 10 + (value[i] - '0');
			}
			value = value.exceptPrefix(count);
			return true;
		}

		bool TryReadCharacter(StringView& value, char character)
		{
			if (value.empty() || value[0] != character) {
				return false;
			}
			value = value.exceptPrefix(1);
			return true;
		}

		std::int32_t GetDaysInMonth(std::int32_t year, std::int32_t month)
		{
			constexpr std::int32_t Days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
			bool isLeapYear = ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0);
			return (month == 2 && isLeapYear ? 29 : Days[month - 1]);
		}
	}

	AccessEntry AccessEntry::Read(const Json::Value& value)
	{
		AccessEntry entry;
		std::string_view text;
		if (value.isObject()) {
			entry.Name = ReadMember(value, "Name");
			entry.Reason = ReadMember(value, "Reason");
			entry.By = ReadMember(value, "By");
			String until = ReadMember(value, "Until");
			if (!until.empty() && !TryParseTime(until, entry.Until)) {
				LOGW("\"{}\" is not a valid date and time, the entry never ends", until);
			}
		} else if (value.get(text) == Json::SUCCESS) {
			entry.Reason = text;
		}
		return entry;
	}

	void AccessEntry::Write(Json::Value& value) const
	{
		auto toString = [](StringView text) {
			return std::string(text.data(), text.size());
		};

		if (Name.empty() && By.empty() && !Until.IsValid()) {
			value = toString(Reason);
			return;
		}

		value = Json::Value(Json::objectValue);
		if (!Name.empty()) {
			value["Name"] = toString(Name);
		}
		if (!Reason.empty()) {
			value["Reason"] = toString(Reason);
		}
		if (!By.empty()) {
			value["By"] = toString(By);
		}
		if (Until.IsValid()) {
			value["Until"] = toString(TimeToString(Until));
		}
	}

	bool TryParseDuration(StringView value, TimeSpan& duration)
	{
		if (value.empty()) {
			return false;
		}

		std::int64_t totalSecs = 0;
		std::size_t i = 0;
		while (i < value.size()) {
			std::size_t start = i;
			std::int64_t number = 0;
			while (i < value.size() && value[i] >= '0' && value[i] <= '9') {
				number = number * 10 + (value[i] - '0');
				if (number > MaxDurationSecs) {
					return false;
				}
				i++;
			}
			if (i == start || i == value.size()) {
				return false;
			}

			std::int64_t unit;
			switch (value[i++]) {
				case 's': case 'S': unit = 1; break;
				case 'm': case 'M': unit = SecsPerMinute; break;
				case 'h': case 'H': unit = SecsPerHour; break;
				case 'd': case 'D': unit = SecsPerDay; break;
				case 'w': case 'W': unit = SecsPerWeek; break;
				default: return false;
			}
			if (number > (MaxDurationSecs - totalSecs) / unit) {
				return false;
			}
			totalSecs += number * unit;
		}

		if (totalSecs == 0) {
			return false;
		}
		duration = TimeSpan::FromSeconds(totalSecs);
		return true;
	}

	DateTime GetEndTime(DateTime now, TimeSpan duration)
	{
		std::int64_t endMs = (now + duration).ToUnixMilliseconds();
		return DateTime::FromUnixMilliseconds((endMs + 999) / 1000 * 1000);
	}

	String DurationToString(TimeSpan duration)
	{
		struct Unit {
			std::int64_t Secs;
			StringView Symbol;
		};
		constexpr Unit Units[] = { { SecsPerDay, "d"_s }, { SecsPerHour, "h"_s }, { SecsPerMinute, "m"_s }, { 1, "s"_s } };

		// What is left is rounded up, a mute with half a second left isn't over yet
		std::int64_t secs = (std::max<std::int64_t>(duration.GetValue(), 0) + 999) / 1000;
		for (std::size_t i = 0; i < 4; i++) {
			if (secs < Units[i].Secs) {
				continue;
			}
			String result = format("{}{}", secs / Units[i].Secs, Units[i].Symbol);
			std::int64_t rest = (i < 3 ? (secs % Units[i].Secs) / Units[i + 1].Secs : 0);
			return (rest > 0 ? format("{} {}{}", result, rest, Units[i + 1].Symbol) : result);
		}
		return "0s"_s;
	}

	bool TryParseTime(StringView value, DateTime& time)
	{
		value = value.trimmed();
		std::int32_t year, month, day, hour, minute, second = 0;
		if (!TryReadDigits(value, 4, year) || !TryReadCharacter(value, '-') || !TryReadDigits(value, 2, month) ||
			!TryReadCharacter(value, '-') || !TryReadDigits(value, 2, day)) {
			return false;
		}
		if ((!TryReadCharacter(value, 'T') && !TryReadCharacter(value, ' ')) || !TryReadDigits(value, 2, hour) ||
			!TryReadCharacter(value, ':') || !TryReadDigits(value, 2, minute)) {
			return false;
		}
		if (TryReadCharacter(value, ':') && !TryReadDigits(value, 2, second)) {
			return false;
		}
		bool isUtc = TryReadCharacter(value, 'Z');
		if (!value.empty() || year < 1970 || year > 9999 || month < 1 || month > 12 || day < 1 || day > GetDaysInMonth(year, month) ||
			hour > 23 || minute > 59 || second > 59) {
			return false;
		}

		time = (isUtc ? DateTime(year, month - 1, day, hour, minute, second, 0, DateTime::UTC) : DateTime(year, month - 1, day, hour, minute, second));
		return time.IsValid();
	}

	String TimeToString(DateTime time)
	{
		auto parts = time.Partitioned(DateTime::UTC);
		return format("{:.4}-{:.2}-{:.2}T{:.2}:{:.2}:{:.2}Z", parts.Year, parts.Month + 1, parts.Day, parts.Hour, parts.Minute, parts.Second);
	}
}

#endif
