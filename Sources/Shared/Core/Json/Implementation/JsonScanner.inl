// Included by JsonScanner.cpp once for each instruction set, in a namespace that has Classify(),
// ClassifyBrackets(), HasInvalidUtf8() and WritePositions(). It can't be a template, because the
// target attribute has to be the same for everything that should be inlined together.

DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonStrings FindStrings(const JsonScanState& state, std::uint64_t quote, std::uint64_t backslash)
{
	constexpr std::uint64_t EvenBits = 0x5555555555555555u;

	JsonStrings strings;
	// Characters after an odd number of backslashes, a carry of the addition goes through each sequence of them
	strings.Escaped = state.Escaped;
	strings.NextEscaped = 0;
	if (backslash != 0) {
		backslash &= ~state.Escaped;
		std::uint64_t followsBackslash = (backslash << 1) | state.Escaped;
		std::uint64_t oddStarts = backslash & ~EvenBits & ~followsBackslash;
		std::uint64_t sum = oddStarts + backslash;
		strings.NextEscaped = (sum < backslash ? 1 : 0);
		strings.Escaped = (EvenBits ^ (sum << 1)) & followsBackslash;
	}

	strings.Quote = quote & ~strings.Escaped;
	std::uint64_t inString = strings.Quote;
	inString ^= inString << 1;
	inString ^= inString << 2;
	inString ^= inString << 4;
	inString ^= inString << 8;
	inString ^= inString << 16;
	inString ^= inString << 32;
	strings.InString = inString ^ state.InString;
	return strings;
}

DEATH_JSON_TARGET static std::size_t ScanText(JsonScanState& state, const char* text, std::size_t position, std::size_t end, std::uint32_t*& positions)
{
	std::uint32_t* output = positions;
	while (position < end) {
		const char* block = text + position;
		std::size_t length = end - position;
		char padded[32 + 64];
		if DEATH_LIKELY(length >= 64) {
			length = 64;
		} else {
			block = CopyBlock(padded, state, text, position, length);
		}

		JsonMasks masks = Classify(block, state.WithComments, state.WithLines);

		JsonStrings strings = FindStrings(state, masks.Quote, masks.Backslash);

		std::uint64_t slash = masks.Slash & ~strings.InString;
		if DEATH_UNLIKELY(slash != 0) {
			// Process this block again only up to the slash
			state.StoppedAtSlash = true;
			end = position + std::size_t(CountTrailingZeros(slash));
			continue;
		}

		if DEATH_UNLIKELY((masks.NonAscii | state.NonAsciiTail) != 0 && !state.WithInvalidUtf8) {
			// It needs also 3 preceding bytes, but only those that belong to the same text
			if DEATH_UNLIKELY(position - state.ContextStart < 3 && length == 64) {
				block = CopyBlock(padded, state, text, position, length);
			}
			if DEATH_UNLIKELY(HasInvalidUtf8(block)) {
				MarkInvalidUtf8(state, text, position, position + length);
			}
		}
		std::uint64_t control = masks.Control & strings.InString;
		if DEATH_UNLIKELY(control != 0 && !state.WithControlCharacters) {
			MarkInvalid(state, JsonErrorCode::ControlCharacter, position + std::size_t(CountTrailingZeros(control)));
		}

		std::uint64_t scalar = ~(masks.Operator | masks.Whitespace | strings.Quote);
		std::uint64_t scalarStart = scalar & ~((scalar << 1) | state.Scalar);
		std::uint64_t escapeStart = masks.Backslash & ~strings.Escaped;

		state.Escaped = strings.NextEscaped;
		state.InString = std::uint64_t(0) - (strings.InString >> 63);
		state.Scalar = scalar >> 63;
		state.NonAsciiTail = masks.NonAscii >> 61;

		std::uint64_t tokens = ((masks.Operator | scalarStart | masks.Newline) & ~strings.InString) | strings.Quote | (escapeStart & strings.InString);
		if (tokens != 0) {
			output = WritePositions(output, tokens, std::uint32_t(position));
		}
		position += length;
	}
	positions = output;
	return position;
}

DEATH_JSON_TARGET static std::size_t SkipText(JsonScanState& state, const char* text, std::size_t position, std::size_t end, std::int32_t& depth)
{
	while (position < end) {
		const char* block = text + position;
		std::size_t length = end - position;
		char padded[32 + 64];
		if DEATH_LIKELY(length >= 64) {
			length = 64;
		} else {
			block = CopyBlock(padded, state, text, position, length);
		}

		JsonBrackets masks = ClassifyBrackets(block, state.WithComments);
		JsonStrings strings = FindStrings(state, masks.Quote, masks.Backslash);

		std::uint64_t slash = masks.Slash & ~strings.InString;
		if DEATH_UNLIKELY(slash != 0) {
			state.StoppedAtSlash = true;
			end = position + std::size_t(CountTrailingZeros(slash));
			continue;
		}

		std::uint64_t opening = masks.Opening & ~strings.InString;
		std::uint64_t closing = masks.Closing & ~strings.InString;
		std::int32_t closingCount = CountBits(closing);
		if (depth <= closingCount) {
			// Any of them could be the last one, so the depth has to be known at each
			std::int32_t currentDepth = depth;
			for (std::uint64_t rest = closing; rest != 0; rest &= rest - 1) {
				currentDepth--;
				if (currentDepth + CountBits(opening & ((rest & (0 - rest)) - 1)) == 0) {
					depth = 0;
					state.StoppedAtSlash = false;	// It would be after the end
					return position + std::size_t(CountTrailingZeros(rest)) + 1;
				}
			}
		}
		depth += CountBits(opening) - closingCount;

		state.Escaped = strings.NextEscaped;
		state.InString = std::uint64_t(0) - (strings.InString >> 63);
		position += length;
	}
	return position;
}

DEATH_JSON_TARGET static bool CheckText(const char* text, std::size_t size)
{
	// Nothing precedes the first block
	char padded[32 + 64];
	std::memset(padded, ' ', sizeof(padded));
	std::memcpy(padded + 32, text, size < 64 ? size : 64);
	if (size >= 64) {
		if (HasInvalidUtf8(padded + 32)) {
			return false;
		}
		std::size_t i = 64;
		for (; size - i >= 64; i += 64) {
			if (HasInvalidUtf8(text + i)) {
				return false;
			}
		}
		// Even if there's nothing more, a character at the end could be incomplete, the spaces after it reveal it
		std::memset(padded, ' ', sizeof(padded));
		std::memcpy(padded + 32 - 3, text + i - 3, size - i + 3);
	}
	return !HasInvalidUtf8(padded + 32);
}
