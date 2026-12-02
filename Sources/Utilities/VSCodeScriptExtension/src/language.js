'use strict';

/**
 * What the extension knows about the language itself, independent of the API the game registers: keywords, the
 * primitive types, the preprocessor of the game, and the extensions of the bundled AngelScript.
 *
 * No `vscode` import - the tests load this module in plain JS.
 */

var CONTEXT_LEGACY = 'legacy';
var CONTEXT_RESURRECTION = 'resurrection';

/** Keywords of the statements, offered by completion and painted by the grammar */
var KEYWORDS = [
	'if', 'else', 'for', 'foreach', 'while', 'do', 'switch', 'case', 'default', 'break', 'continue', 'return',
	'try', 'catch', 'class', 'interface', 'enum', 'namespace', 'funcdef', 'typedef', 'import', 'from', 'mixin',
	'shared', 'external', 'abstract', 'final', 'override', 'explicit', 'property', 'private', 'protected', 'const',
	'auto', 'cast', 'is', 'in', 'out', 'inout', 'get', 'set', 'this', 'super', 'function', 'using', 'and', 'or',
	'xor', 'not', 'true', 'false', 'null'
];

/** Primitive types, with a short description for hovers */
var PRIMITIVE_TYPES = {
	'void': 'No value',
	'bool': 'Boolean value, `true` or `false`',
	'int': 'Signed 32-bit integer, the same as `int32`',
	'int8': 'Signed 8-bit integer',
	'int16': 'Signed 16-bit integer',
	'int32': 'Signed 32-bit integer',
	'int64': 'Signed 64-bit integer',
	'uint': 'Unsigned 32-bit integer, the same as `uint32`',
	'uint8': 'Unsigned 8-bit integer',
	'uint16': 'Unsigned 16-bit integer',
	'uint32': 'Unsigned 32-bit integer',
	'uint64': 'Unsigned 64-bit integer',
	'float': '32-bit floating-point number',
	'double': '64-bit floating-point number'
};

/** Preprocessor directives of the game, see Docs/Scripting/Preprocessor.as */
var DIRECTIVES = [
	{
		name: 'include',
		insert: 'include "$1"',
		doc: 'Adds the code of another file to the script, as if it was written in the same file. The file is searched ' +
			'for next to the script first, then among the files of the original game. Include each file only once.'
	},
	{
		name: 'pragma',
		insert: 'pragma $1',
		doc: '`#pragma target Resurrection` switches the script to the native API of the game, `#pragma require "file"` ' +
			'and `#pragma offer "file"` name files the level needs in an online game.'
	},
	{
		name: 'if',
		insert: 'if ${1:Resurrection}\n$0\n#endif',
		doc: 'Code until the matching `#endif` is compiled only if the symbol is defined. Only a single symbol can ' +
			'follow, there are no expressions, `#else` or `#define`.'
	},
	{
		name: 'endif',
		insert: 'endif',
		doc: 'Ends a block started by `#if`.'
	}
];

var PRAGMAS = [
	{ name: 'target Resurrection', doc: 'Switches the script to the native API of the game. Without it, the script uses the JJ2+ API.' },
	{ name: 'require', insert: 'require "$1"', doc: 'Names a file the level needs, the server of an online game sends it to the players who don\'t have it, and warns when it can\'t find it.' },
	{ name: 'offer', insert: 'offer "$1"', doc: 'Names a file the level can use, the server sends it if it has it, the level is played without it too.' }
];

/** Symbols `#if` can test */
var DEFINED_SYMBOLS = {
	'Resurrection': 'Always defined, tells this game apart from others',
	'TARGET_WINDOWS': 'The game runs on Windows',
	'TARGET_WINDOWS_RT': 'The game runs on Windows RT, Xbox or the Universal Windows Platform',
	'TARGET_UNIX': 'The game runs on Linux or another Unix',
	'TARGET_APPLE': 'The game runs on macOS or iOS',
	'TARGET_IOS': 'The game runs on iOS',
	'TARGET_ANDROID': 'The game runs on Android',
	'TARGET_SWITCH': 'The game runs on Nintendo Switch',
	'TARGET_EMSCRIPTEN': 'The game runs in a web browser',
	'TARGET_BIG_ENDIAN': 'The platform is big-endian',
	'TARGET_CONSTRAINED_MEMORY': 'The platform has little memory',
	'WITH_AUDIO': 'The game can play audio',
	'WITH_VORBIS': 'The game can play Ogg Vorbis music',
	'WITH_OPENMPT': 'The game plays module music with libopenmpt',
	'WITH_XMP': 'The game plays module music with libxmp',
	'WITH_THREADS': 'The game can use more threads',
	'WITH_IMGUI': 'Debugging tools are included'
};

/** Hooks of the native API (`#pragma target Resurrection`), the JJ2+ ones come with the API data */
var RESURRECTION_HOOKS = [
	{ name: 'onLevelLoad', declaration: 'void onLevelLoad()', doc: 'Called once when the level is loaded, after the global variables are initialized.' },
	{ name: 'onLevelBegin', declaration: 'void onLevelBegin()', doc: 'Called once when the level begins, once the objects around the starting positions exist.' },
	{ name: 'onLevelReload', declaration: 'void onLevelReload()', doc: 'Called after the level returns to the last checkpoint.' },
	{ name: 'onLevelUpdate', declaration: 'void onLevelUpdate(float timeMult)', doc: 'Called every frame, `timeMult` is the length of the frame relative to 60 frames per second.' }
];

/** Docs of the extensions of the language the game adds, for hovers on `f"` and `mixin` */
var LANGUAGE_EXTENSIONS = {
	'formatString': 'Format string - the expressions between braces are evaluated and written into the string, `{expr=}` ' +
		'writes also the expression itself, `{expr:spec}` formats the value by a specification (see `format()`), `{{` and ' +
		'`}}` write single braces.',
	'mixin': 'A global function declared with `mixin` can be called as a method of the object it takes as its first ' +
		'parameter, e.g. `obj.f()` calls `f(obj)`. Only with `#pragma target Resurrection`, `mixin class` keeps its meaning everywhere.'
};

/** `#pragma target Resurrection` anywhere at the start of a line switches the context of the whole script */
function detectContext(text) {
	return (/^[ \t]*#[ \t]*pragma[ \t]+target[ \t]+Resurrection\b/m.test(text) ? CONTEXT_RESURRECTION : CONTEXT_LEGACY);
}

function isKeyword(word) {
	return KEYWORDS.indexOf(word) >= 0;
}

function isPrimitiveType(word) {
	return Object.prototype.hasOwnProperty.call(PRIMITIVE_TYPES, word);
}

module.exports = {
	CONTEXT_LEGACY: CONTEXT_LEGACY,
	CONTEXT_RESURRECTION: CONTEXT_RESURRECTION,
	KEYWORDS: KEYWORDS,
	PRIMITIVE_TYPES: PRIMITIVE_TYPES,
	DIRECTIVES: DIRECTIVES,
	PRAGMAS: PRAGMAS,
	DEFINED_SYMBOLS: DEFINED_SYMBOLS,
	RESURRECTION_HOOKS: RESURRECTION_HOOKS,
	LANGUAGE_EXTENSIONS: LANGUAGE_EXTENSIONS,
	detectContext: detectContext,
	isKeyword: isKeyword,
	isPrimitiveType: isPrimitiveType
};
