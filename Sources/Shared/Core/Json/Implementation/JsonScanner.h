#pragma once

#include "JsonBuffer.h"
#include "../Json.h"
#include "../../../Cpu.h"

#include <cstring>

namespace Death { namespace IO {
	class Stream;
}}

namespace Death { namespace Json { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	// What has to be known about the preceding text to continue
	struct JsonScanState
	{
		std::uint64_t InString;			// All bits are set inside a string
		std::uint64_t Escaped;			// 1 if the next character is escaped by a backslash
		std::uint64_t Scalar;			// 1 if the last character belongs to a number or a literal
		std::uint64_t NonAsciiTail;		// Not zero if a multi-byte character may continue in the next block
		std::size_t ContextStart;		// Characters before it are unrelated, for example a comment
		std::size_t InvalidPosition;	// The first control character or invalid UTF-8 sequence
		JsonErrorCode InvalidCode;		// Whether there is any
		bool StoppedAtSlash;			// The scan ended at a slash outside of strings, which can be a comment

		// What is looked for, it doesn't change
		bool WithComments;
		bool WithLines;
		bool WithControlCharacters;
		bool WithInvalidUtf8;

		void Restart(std::size_t position) noexcept
		{
			InString = 0;
			Escaped = 0;
			Scalar = 0;
			NonAsciiTail = 0;
			ContextStart = position;
			InvalidPosition = 0;
			InvalidCode = JsonErrorCode::None;
			StoppedAtSlash = false;
		}
	};

	// Finds tokens between two positions and appends their positions to `positions`, up to 16 items after the last one can be overwritten.
	// Returns the position where it stopped, which is before `end` only if a slash was found, see `JsonScanState::StoppedAtSlash`.
	extern std::size_t DEATH_CPU_DISPATCHED_DECLARATION(scanJsonText)(JsonScanState& state, const char* text, std::size_t position, std::size_t end, std::uint32_t*& positions);
	DEATH_CPU_DISPATCHER_DECLARATION(scanJsonText)

	// Goes through nested values until `depth` levels are closed, which is much faster than to find
	// all tokens. Returns the position after the last bracket and `depth` is zero then, otherwise
	// where it stopped, the same as above. The text isn't checked.
	extern std::size_t DEATH_CPU_DISPATCHED_DECLARATION(skipJsonText)(JsonScanState& state, const char* text, std::size_t position, std::size_t end, std::int32_t& depth);
	DEATH_CPU_DISPATCHER_DECLARATION(skipJsonText)

	// Returns `true` if a whole text is valid UTF-8
	extern bool DEATH_CPU_DISPATCHED_DECLARATION(isJsonUtf8Valid)(const char* text, std::size_t size);
	DEATH_CPU_DISPATCHER_DECLARATION(isJsonUtf8Valid)

	// Returns position of the first invalid UTF-8 sequence, or `end` if there is none
	std::size_t FindInvalidUtf8(const char* text, std::size_t begin, std::size_t end) noexcept;

	// Finds positions of everything important in a text: brackets, colons, commas, the first character of each number and literal,
	// both quotes of each string, and backslashes that start an escape sequence. The text is processed in small parts, so that
	// the positions always stay in the cache and don't take much memory. Comments are left out here, nothing else knows about them.
	class JsonScanner
	{
	public:
		// Size of the part of the text that is processed at once, has to be a multiple of 64
#if defined(DEATH_TARGET_CONSTRAINED_MEMORY)
		static constexpr std::size_t WindowSize = 2048;
#else
		static constexpr std::size_t WindowSize = 16384;
#endif
		// Positions that fit into the scanner itself, so short texts don't need any allocation
#if defined(DEATH_TARGET_CONSTRAINED_MEMORY)
		static constexpr std::size_t LocalCapacity = 256 + 64 + 16;
#else
		static constexpr std::size_t LocalCapacity = 1024 + 64 + 16;
#endif

		JsonScanner(JsonReadFlags flags, bool withLines) noexcept;
		~JsonScanner();

		JsonScanner(const JsonScanner&) = delete;
		JsonScanner& operator=(const JsonScanner&) = delete;

		// Starts with a text that has to stay valid
		void Open(const char* text, std::size_t size) noexcept;
		// Starts with a stream, it's read by parts
		void Open(IO::Stream& stream) noexcept;

		// Beginning of the text that is in memory, it can be changed only by `Fill()`
		const char* GetText() const noexcept {
			return _text;
		}
		std::size_t GetSize() const noexcept {
			return _size;
		}
		// Offset of `GetText()` from the beginning of the whole text
		std::uint64_t GetBase() const noexcept {
			return _base;
		}

		// A number or a literal that starts before this position is followed by another character
		std::size_t GetTailStart() const noexcept {
			return _tailStart;
		}

		// Positions that were found and not used yet
		const std::uint32_t* GetCursor() const noexcept {
			return _cursor;
		}
		const std::uint32_t* GetLimit() const noexcept {
			return _limit;
		}
		void SetCursor(const std::uint32_t* cursor) noexcept {
			_cursor = cursor;
		}

		// Continues with the next part of the text, it can be called only if all positions were already used. The text is kept from
		// the position `keepFrom`, everything before it can be dropped - the number of dropped bytes is returned in `dropped`,
		// and all positions are lower by it from now on. Returns `false` at the end of the text and on failure.
		bool Fill(std::size_t keepFrom, std::size_t& dropped) noexcept;

		// Returns position of the next token
		DEATH_ALWAYS_INLINE bool Next(std::size_t& position, std::size_t keepFrom, std::size_t& dropped) noexcept
		{
			dropped = 0;
			if DEATH_UNLIKELY(_cursor == _limit) {
				if (!Fill(keepFrom, dropped)) {
					return false;
				}
			}
			position = *_cursor++;
			return true;
		}

		// Skips everything until `depth` brackets are closed, it can be called only if all positions
		// were already used. The text before isn't kept, `position` is where the last bracket is.
		// Returns `false` at the end of the text and on failure.
		bool SkipNested(std::int32_t depth, std::size_t& position) noexcept;

		// Continues from a position in the text that is outside of strings, everything after it is processed again
		void RestartFrom(std::size_t position) noexcept;
		// Continues after a line break if it was found as a token, so it isn't in a string and nothing
		// has to be processed again. Otherwise it returns `false` and `RestartFrom()` has to be used.
		bool ContinueAfterLineBreak(std::size_t position) noexcept;

		// Why `Fill()` failed, `JsonErrorCode::None` if the end was reached
		JsonErrorCode GetErrorCode() const noexcept {
			return _errorCode;
		}
		std::size_t GetErrorPosition() const noexcept {
			return _errorPosition;
		}
		// Whether there's a control character or invalid UTF-8 before the position
		bool HasInvalidBefore(std::size_t position) const noexcept {
			return (_state.InvalidCode != JsonErrorCode::None && _state.InvalidPosition < position);
		}
		// The same, but only for a part between two positions that is outside of strings at its beginning. Only the first invalid position
		// is known, so if it's before the part, which happens only if it was skipped, the part has to be checked again.
		bool HasInvalidBetween(std::size_t begin, std::size_t end) noexcept {
			return (HasInvalidBefore(end) && ((_state.InvalidPosition >= begin && !_isInvalidDropped) || FindInvalidBetween(begin, end)));
		}
		JsonErrorCode GetInvalidCode() const noexcept {
			return _state.InvalidCode;
		}
		std::size_t GetInvalidPosition() const noexcept {
			return _state.InvalidPosition;
		}

		JsonReadFlags GetFlags() const noexcept {
			return _flags;
		}
		bool IsLines() const noexcept {
			return _state.WithLines;
		}
		bool IsStream() const noexcept {
			return (_stream != nullptr);
		}

		// Returns position of the first line break at or after a position, or the end of the text. More text can be read from the stream,
		// but nothing is dropped.
		std::size_t FindLineBreak(std::size_t position) noexcept;

		// Finds line and column of a position that is still in memory, but not in JSON Lines, where the lines are already counted
		JsonError MakeError(JsonErrorCode code, std::size_t position) const noexcept;

		// Memory allocated by the scanner
		std::size_t GetMemorySize() const noexcept;

	private:
		enum class CommentType : std::uint8_t {
			None,
			Line,
			Block
		};

		const char* _text;
		std::size_t _size;
		std::size_t _position;		// Everything before it was already processed
		std::size_t _available;		// Everything before it can be processed
		std::size_t _tailStart;
		std::uint64_t _base;
		std::uint64_t _linesBefore;	// Line breaks in the text that was already dropped, and the number of bytes after the last one
		std::uint64_t _columnsBefore;
		const std::uint32_t* _first;	// Beginning of the positions that are relative to the current text, also those already used
		const std::uint32_t* _cursor;
		const std::uint32_t* _limit;
		IO::Stream* _stream;
		JsonScanState _state;
		std::size_t _errorPosition;
		JsonErrorCode _errorCode;
		JsonReadFlags _flags;
		CommentType _comment;
		bool _isEndOfStream;
		bool _isInvalidDropped;		// The invalid position is somewhere in the text that was already dropped
		JsonBuffer<std::uint32_t> _positions;
		JsonBuffer<char> _buffer;
		std::uint32_t _localPositions[LocalCapacity];

		void Reset() noexcept;
		void FindTail() noexcept;
		// Skips comments and reads more text until there's anything to process
		bool Prepare(std::size_t keepFrom, std::size_t& dropped) noexcept;
		bool FindInvalidBetween(std::size_t begin, std::size_t end) noexcept;
		// Has to be called after the scan stopped at a slash, returns `false` if it isn't a comment
		bool StartComment() noexcept;
		void SkipComment() noexcept;
		std::size_t Drop(std::size_t count) noexcept;
		bool ReadMore() noexcept;
		bool Fail(JsonErrorCode code, std::size_t position) noexcept;
	};

}}}
