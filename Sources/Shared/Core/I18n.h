#pragma once

/** @file
	@brief Class @ref Death::I18n and the translation functions @ref Death::_() and friends
*/

#include "../Common.h"
#include "../Base/Format.h"
#include "../Containers/Array.h"
#include "../Containers/ArrayView.h"
#include "../Containers/String.h"
#include "../Containers/StringView.h"

#include <memory>

namespace Death {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	namespace IO
	{
		class Stream;
	}

	/**
		@brief Translation catalog in `gettext` MO format

		Looks up singular and plural translations, with or without a context. The primary catalog is
		returned by @ref Get() and used by the @ref _() family of free functions, other instances can be
		created to read other catalogs.

		Lookups don't allocate and are safe to run from several threads at once, but not while a catalog
		is being loaded or unloaded. The returned views point into the catalog: they stay valid until the
		catalog is unloaded or replaced, so copy them to keep them across a language switch. All returned
		translations are null-terminated.

		A file is memory-mapped where the platform allows it, see @ref LoadMode::MapIfPossible.
	*/
	class I18n
	{
#ifndef DOXYGEN_GENERATING_OUTPUT
		struct PluralOp
		{
			std::uint32_t Value;
			std::uint8_t Type;
		};
#endif

	public:
#ifndef DOXYGEN_GENERATING_OUTPUT
		static constexpr char ContextSeparator = 0x04;
#endif

		/** @brief How @ref LoadFromFile() gets the file into memory */
		enum class LoadMode
		{
			/**
				Memory-map the file and use it in place --- no allocation and no copy, the pages are shared
				and don't count as private memory. Reads the file into memory instead where mapping isn't
				available (@ref DEATH_TARGET_EMSCRIPTEN "Emscripten", @ref DEATH_TARGET_SWITCH "Nintendo Switch",
				@ref DEATH_TARGET_WINDOWS_RT "Windows RT", consoles), where it fails (Android assets) or when
				the file has the opposite byte order.

				While a file is mapped, it can't be overwritten on @ref DEATH_TARGET_WINDOWS "Windows", and
				rewriting it in place on other systems changes the catalog under the application. Use
				@ref LoadMode::ReadIntoMemory for files that are edited while the application runs.
			*/
			MapIfPossible,
			/** Read the file into memory, the file isn't kept open */
			ReadIntoMemory
		};

		/**
			@brief Plural rule of a catalog --- the `Plural-Forms` header field compiled into a program

			A default-constructed rule is the one of English, `nplurals=2; plural=(n != 1);`.
		*/
		class PluralRule
		{
		public:
			PluralRule() noexcept;
			~PluralRule();

			PluralRule(const PluralRule&) = delete;
			PluralRule& operator=(const PluralRule&) = delete;
			PluralRule(PluralRule&& other) noexcept;
			PluralRule& operator=(PluralRule&& other) noexcept;

			/**
				@brief Compiles `nplurals=N; plural=EXPRESSION;`, the value of the `Plural-Forms` header field

				Fails if either part is missing, @p N isn't between 1 and 999, or the expression isn't a valid C
				expression of `n` (or is too complex). The rule is replaced only if it succeeds.
			*/
			bool TryParse(Containers::StringView pluralForms);

			/** @brief Returns the number of plural forms */
			std::uint32_t GetFormCount() const noexcept {
				return _formCount;
			}

			/**
				@brief Returns the index of the plural form for count @p n

				Negative counts select the same form as their absolute value. The index may be out of range for
				a rule that doesn't fit its number of forms.
			*/
			std::uint32_t Evaluate(std::int32_t n) const noexcept;

		private:
			std::unique_ptr<PluralOp[]> _ops;
			std::uint32_t _opCount;
			std::uint32_t _formCount;
		};

		I18n() noexcept;
		~I18n();

		I18n(const I18n&) = delete;
		I18n& operator=(const I18n&) = delete;

		/**
			@brief Loads a catalog from a file in `gettext` MO format

			The current catalog is replaced only if the new one is valid, otherwise it stays loaded.
			A file that doesn't exist fails silently, a damaged file is logged.
		*/
		bool LoadFromFile(Containers::StringView path, LoadMode mode = LoadMode::MapIfPossible);
		/**
			@brief Loads a catalog from a stream in `gettext` MO format

			Reads the stream from its current position to the end. The current catalog is replaced only
			if the new one is valid. The @p displayPath is used only in log messages.
		*/
		bool LoadFromStream(IO::Stream& stream, Containers::StringView displayPath = {});
		/**
			@brief Loads a catalog from memory in `gettext` MO format, copying the data

			The current catalog is replaced only if the new one is valid.
		*/
		bool LoadFromMemory(Containers::ArrayView<const void> data);
		/**
			@brief Loads a catalog from memory in `gettext` MO format, using the data in place

			The @p data must stay valid and unchanged while the catalog is loaded, e.g. a catalog embedded in
			the executable. They're copied only if they're not 4-byte aligned or have the opposite byte order.
			The current catalog is replaced only if the new one is valid.
		*/
		bool LoadFromStaticMemory(Containers::ArrayView<const void> data);
		/** @brief Unloads the catalog */
		void Unload() noexcept;
		/** @brief Whether a catalog is loaded */
		bool IsLoaded() const noexcept {
			return (_stringCount != 0);
		}

		/** @brief Looks up the raw translation of @p msgid, returns an empty view if there's none */
		Containers::StringView LookupTranslation(const char* msgid) const noexcept;
		/** @overload */
		Containers::StringView LookupTranslation(Containers::StringView msgid) const noexcept;
		/**
			@brief Looks up the raw translation of @p msgid in the specified @p context, returns an empty view if there's none

			Doesn't allocate, the context and the message are hashed and compared in parts.
		*/
		Containers::StringView LookupTranslation(Containers::StringView context, Containers::StringView msgid) const noexcept;
		/**
			@brief Returns the plural form for count @p n of a @p translation returned by @ref LookupTranslation()

			Returns an empty view if the catalog has no such form, then the source text should be used.
			Negative counts select the same form as their absolute value.
		*/
		Containers::StringView LookupPlural(std::int32_t n, Containers::StringView translation) const noexcept;

		/** @brief Returns the value of a field of the catalog header, such as `Language`, or an empty view */
		Containers::StringView GetHeaderField(Containers::StringView name) const noexcept;
		/** @brief Returns the description of the catalog, which is its `Language-Team` header field */
		Containers::StringView GetTranslationDescription() const noexcept;

		/** @brief Returns the primary translation catalog */
		static I18n& Get() noexcept;

		/**
			@brief Returns the user's preferred languages, most preferred first

			The language IDs are lowercase BCP 47 tags with `-` as the separator, e.g. `cs-cz` or `pt-br`.
			On @ref DEATH_TARGET_ANDROID "Android", the asset manager must be initialized first, see
			@relativeref{Death,IO::AndroidAssetStream::InitializeAssetManager()}.
		*/
		static Containers::Array<Containers::String> GetPreferredLanguages();
		/**
			@brief Finds the best of the @p available languages for the user's preferred languages

			For each preferred language in order, looks for an exact match, then for its shorter forms
			(`zh-hant-tw`, `zh-hant`, `zh`). Letter case and `-` versus `_` are ignored, so `pt-br` matches
			`pt_BR`. Returns the index into @p available, or @cpp -1 @ce if none matches.
		*/
		static std::int32_t FindBestLanguage(Containers::ArrayView<const Containers::StringView> available);
		/** @overload */
		static std::int32_t FindBestLanguage(Containers::ArrayView<const Containers::String> preferred, Containers::ArrayView<const Containers::StringView> available);
		/**
			@brief Returns the native name of a language by its ID (ISO 639-1, optionally with a region or a script)

			Looks for the full tag first (`pt-br` is "Português (Brasil)"), then for its shorter forms.
			Letter case and `-` versus `_` are ignored. Returns an empty view for an unknown language.
		*/
		static Containers::StringView GetLanguageName(Containers::StringView langId);
		/** @brief Returns the language ID without any regional or other specifiers (`pt-br` is `pt`) */
		static Containers::StringView TryRemoveLanguageSpecifiers(Containers::StringView langId);

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		struct StringDesc;
		struct Storage;
		class PluralCompiler;

		static constexpr std::size_t MaxPluralOps = 256;
		static constexpr std::size_t MaxPluralStack = 32;
#endif

		const char* _data;
		std::uint32_t _stringCount;
		std::uint32_t _hashSize;
		const StringDesc* _origTable;
		const StringDesc* _transTable;
		const std::uint32_t* _hashTable;
		std::unique_ptr<Storage> _storage;
		PluralRule _plural;

		bool LoadCopy(const void* data, std::size_t size, Containers::StringView displayPath);
		bool LoadOwned(std::unique_ptr<char[]> buffer, std::size_t size, Containers::StringView displayPath);
		bool LoadInPlace(const char* data, std::size_t size, std::unique_ptr<Storage> storage, Containers::StringView displayPath);
		std::int32_t FindString(std::uint32_t hashValue, Containers::ArrayView<const Containers::StringView> parts, std::size_t keyLength) const noexcept;
		Containers::StringView GetTranslationAt(std::int32_t index) const noexcept;
		void SwapWith(I18n& other) noexcept;
	};

	/**
		@relates I18n
		@brief Translates text in singular form using the primary translation catalog
	*/
	inline Containers::StringView _(const char* text) noexcept
	{
		Containers::StringView result = I18n::Get().LookupTranslation(text);
		return (result ? result : Containers::StringView(text));
	}

	/**
		@relates I18n
		@brief Translates text in singular form using the primary translation catalog and the specified @p context
	*/
	inline Containers::StringView _x(Containers::StringView context, const char* text) noexcept
	{
		Containers::StringView textView = text;
		Containers::StringView result = I18n::Get().LookupTranslation(context, textView);
		return (result ? result : textView);
	}

	/**
		@relates I18n
		@brief Translates text in singular or plural form (selected by count @p n) using the primary translation catalog
	*/
	inline Containers::StringView _n(const char* singular, const char* plural, std::int32_t n) noexcept
	{
		I18n& i18n = I18n::Get();
		if (Containers::StringView translation = i18n.LookupTranslation(singular)) {
			if (Containers::StringView result = i18n.LookupPlural(n, translation)) {
				return result;
			}
		}
		return (n == 1 ? singular : plural);
	}

	/**
		@relates I18n
		@brief Translates text in singular or plural form (selected by count @p n) using the primary translation catalog and the specified @p context
	*/
	inline Containers::StringView _nx(Containers::StringView context, const char* singular, const char* plural, std::int32_t n) noexcept
	{
		I18n& i18n = I18n::Get();
		if (Containers::StringView translation = i18n.LookupTranslation(context, singular)) {
			if (Containers::StringView result = i18n.LookupPlural(n, translation)) {
				return result;
			}
		}
		return (n == 1 ? singular : plural);
	}

	/**
		@relates I18n
		@brief Translates and formats text in singular form using the primary translation catalog
	*/
	template<class ...Args>
	Containers::String _f(const char* text, const Args&... args)
	{
		Containers::StringView translated = I18n::Get().LookupTranslation(text);
		return Death::format(translated ? translated.data() : text, args...);
	}

	/**
		@relates I18n
		@brief Translates and formats text in singular or plural form (selected by count @p n) using the primary translation catalog
	*/
	template<class ...Args>
	Containers::String _fn(const char* textSingular, const char* textPlural, std::int32_t n, const Args&... args)
	{
		I18n& i18n = I18n::Get();
		const char* fmt = (n == 1 ? textSingular : textPlural);
		if (Containers::StringView translation = i18n.LookupTranslation(textSingular)) {
			if (Containers::StringView result = i18n.LookupPlural(n, translation)) {
				fmt = result.data();
			}
		}
		return Death::format(fmt, args...);
	}

	/**
		@relates I18n
		@brief Translates and formats text in singular form using the primary translation catalog and the specified @p context
	*/
	template<class ...Args>
	Containers::String _fx(Containers::StringView context, const char* text, const Args&... args)
	{
		Containers::StringView translated = I18n::Get().LookupTranslation(context, text);
		return Death::format(translated ? translated.data() : text, args...);
	}

	/**
		@relates I18n
		@brief Translates and formats text in singular or plural form (selected by count @p n) using the primary translation catalog and the specified @p context
	*/
	template<class ...Args>
	Containers::String _fnx(Containers::StringView context, const char* textSingular, const char* textPlural, std::int32_t n, const Args&... args)
	{
		I18n& i18n = I18n::Get();
		const char* fmt = (n == 1 ? textSingular : textPlural);
		if (Containers::StringView translation = i18n.LookupTranslation(context, textSingular)) {
			if (Containers::StringView result = i18n.LookupPlural(n, translation)) {
				fmt = result.data();
			}
		}
		return Death::format(fmt, args...);
	}
}
