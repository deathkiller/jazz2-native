#include "JsonLinesReader.h"
#include "Implementation/JsonParser.h"

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	using namespace Containers;
	using namespace Implementation;

	JsonLinesReader::JsonLinesReader(StringView text, JsonReadFlags flags)
		: JsonLinesReader(flags)
	{
		_scanner.Open(text.data(), text.size());
	}

	JsonLinesReader::JsonLinesReader(IO::Stream& stream, JsonReadFlags flags)
		: JsonLinesReader(flags)
	{
		_scanner.Open(stream);
	}

	// A line break can't be a part of a string, otherwise it wouldn't be possible to find the next line
	JsonLinesReader::JsonLinesReader(JsonReadFlags flags)
		: _scanner(flags & ~JsonReadFlags::AllowControlCharacters, true), _textBegin(0), _textEnd(0), _lineOffset(0), _nextLineOffset(0),
			_lineNumber(1), _hasLineBreak(false), _hasFailed(false)
	{
	}

	JsonLinesReader::~JsonLinesReader() = default;

	bool JsonLinesReader::Read()
	{
		_error = {};
		_document.Clear();
		_textBegin = 0;
		_textEnd = 0;
		if (_hasFailed) {
			return false;
		}
		if (_hasLineBreak) {
			_hasLineBreak = false;
			_lineNumber++;
			_lineOffset = _nextLineOffset;
		}

		// Text of the previous lines isn't needed anymore. All positions are valid only until something else is read,
		// but offsets from the beginning of the whole text don't change.
		std::size_t position, dropped;
		while (true) {
			if (!_scanner.Next(position, GetPosition(_lineOffset), dropped)) {
				if (_scanner.GetErrorCode() != JsonErrorCode::None) {
					SetError(_scanner.GetErrorCode(), _scanner.GetBase() + _scanner.GetErrorPosition());
					_hasFailed = true;
				}
				return false;
			}
			if (_scanner.GetText()[position] != '\n') {
				break;
			}
			_lineNumber++;
			_lineOffset = _scanner.GetBase() + position + 1;
		}

		std::uint64_t valueOffset = _scanner.GetBase() + position;
		if (JsonParser::ParseValue(_scanner, _document, position)) {
			// The value has to be followed by a line break or by the end of the text
			bool hasNext = _scanner.Next(position, GetPosition(valueOffset), dropped);
			if (hasNext ? _scanner.GetText()[position] == '\n' : _scanner.GetErrorCode() == JsonErrorCode::None) {
				_textBegin = GetPosition(valueOffset);
				_textEnd = _textBegin + _document._textSize;
				_document._text = _scanner.GetText() + _textBegin;	// The text could be moved in memory
				_hasLineBreak = hasNext;
				_nextLineOffset = _scanner.GetBase() + position + 1;
				return true;
			}
			_document.Clear();
			_error = JsonParser::MakeError(_scanner, JsonErrorCode::ExtraData, position, position);
		} else {
			_error = _document.GetError();
		}
		SetError(_error.Code, _error.Offset);

		// Nothing after the error is reliable, but the next line surely starts after the next line break
		_textBegin = GetPosition(valueOffset);
		_textEnd = _scanner.FindLineBreak(_textBegin);
		_hasLineBreak = (_textEnd < _scanner.GetSize());
		_nextLineOffset = _scanner.GetBase() + _textEnd + 1;
		if (!_hasLineBreak && _error.Code != JsonErrorCode::UnterminatedComment) {
			JsonErrorCode code = _scanner.GetErrorCode();
			_hasFailed = (code == JsonErrorCode::ReadFailed || code == JsonErrorCode::OutOfMemory);
		}
		if (!_hasLineBreak || !_scanner.ContinueAfterLineBreak(_textEnd)) {
			_scanner.RestartFrom(_hasLineBreak ? _textEnd + 1 : _textEnd);
		}

		StringView text = StringView{_scanner.GetText() + _textBegin, _textEnd - _textBegin}.trimmedSuffix();
		_textEnd = _textBegin + text.size();
		return true;
	}

	void JsonLinesReader::SetError(JsonErrorCode code, std::uint64_t offset)
	{
		_error.Code = code;
		_error.Offset = offset;
		_error.Line = std::uint32_t(_lineNumber);
		_error.Column = std::uint32_t(offset - _lineOffset + 1);
	}

	std::size_t JsonLinesReader::GetPosition(std::uint64_t offset) const noexcept
	{
		return std::size_t(offset - _scanner.GetBase());
	}

}}
