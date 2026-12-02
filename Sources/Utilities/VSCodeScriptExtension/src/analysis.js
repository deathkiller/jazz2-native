'use strict';

/**
 * Text analysis of a script without the compiler: the declarations of the document (classes, functions, variables,
 * parameters and locals with the range they're visible in), its includes, the expression before the cursor, and the
 * call the cursor is in.
 *
 * It's a tolerant scan, not a parser - a document being typed is rarely valid, so anything it doesn't understand is
 * skipped. No `vscode` import - the tests load this module in plain JS.
 */

var language = require('./language.js');

// Words that start a statement or an expression, never a type of a declaration
var NOT_A_TYPE = [
	'return', 'if', 'else', 'for', 'foreach', 'while', 'do', 'switch', 'case', 'default', 'break', 'continue', 'try',
	'catch', 'this', 'super', 'null', 'true', 'false', 'cast', 'not', 'and', 'or', 'xor', 'is', 'function', 'import',
	'typedef', 'funcdef', 'class', 'interface', 'enum', 'namespace', 'using', 'get', 'set', 'in', 'out', 'inout'
];

var DECLARATION_MODIFIERS = ['shared', 'external', 'abstract', 'final', 'mixin', 'private', 'protected'];
var METHOD_ATTRIBUTES = ['const', 'final', 'override', 'explicit', 'property', 'delete'];

function isIdentifierStart(c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c === '_';
}

function isIdentifierPart(c) {
	return isIdentifierStart(c) || (c >= '0' && c <= '9');
}

/**
 * The text with comments replaced by spaces and the content of string literals too, of the same length and with the
 * same line breaks, so offsets stay valid. The quotes of strings are kept, so a string still reads as one.
 */
function blankCommentsAndStrings(text) {
	var out = text.split('');
	var n = text.length;
	var i = 0;
	var blank = function (from, to) {
		for (var k = from; k < to; k++) {
			if (out[k] !== '\n' && out[k] !== '\r') {
				out[k] = ' ';
			}
		}
	};
	while (i < n) {
		var c = text.charAt(i);
		if (c === '/' && text.charAt(i + 1) === '/') {
			var lineEnd = text.indexOf('\n', i);
			if (lineEnd < 0) {
				lineEnd = n;
			}
			blank(i, lineEnd);
			i = lineEnd;
		} else if (c === '/' && text.charAt(i + 1) === '*') {
			var commentEnd = text.indexOf('*/', i + 2);
			commentEnd = (commentEnd < 0 ? n : commentEnd + 2);
			blank(i, commentEnd);
			i = commentEnd;
		} else if (c === '"' || c === '\'') {
			var end = skipString(text, i);
			blank(i + 1, end - 1);
			i = end;
		} else if (c >= '0' && c <= '9' && (i === 0 || !isIdentifierPart(text.charAt(i - 1)))) {
			i = skipNumber(text, i);
		} else {
			i++;
		}
	}
	return out.join('');
}

/** Index after the number starting at @p start, its digit separators (`1'000`) are no character literal */
function skipNumber(text, start) {
	var i = start + 1;
	while (i < text.length) {
		var c = text.charAt(i);
		if (!isIdentifierPart(c) && c !== '.' && !(c === '\'' && isIdentifierPart(text.charAt(i + 1)))) {
			break;
		}
		i++;
	}
	return i;
}

/** Index after the string literal starting at @p start (a quote), heredoc and format strings included */
function skipString(text, start) {
	var n = text.length;
	if (text.substr(start, 3) === '"""') {
		var heredocEnd = text.indexOf('"""', start + 3);
		return (heredocEnd < 0 ? n : heredocEnd + 3);
	}
	var quote = text.charAt(start);
	var isFormat = (start > 0 && text.charAt(start - 1) === 'f' && (start < 2 || !isIdentifierPart(text.charAt(start - 2))));
	var depth = 0;
	for (var i = start + 1; i < n; i++) {
		var c = text.charAt(i);
		if (depth === 0) {
			if (c === '\\') {
				i++;
			} else if (c === quote) {
				return i + 1;
			} else if (c === '\n' && quote === '\'') {
				return i;
			} else if (isFormat && c === '{') {
				if (text.charAt(i + 1) === '{') {
					i++;
				} else {
					depth = 1;
				}
			}
		} else if (c === '"' || c === '\'') {
			i = skipString(text, i) - 1;
		} else if (c === '{') {
			depth++;
		} else if (c === '}') {
			depth--;
		}
	}
	return n;
}

/** Tokens of a blanked text: identifiers, numbers, strings and single punctuation, `::` is one token */
function tokenize(blanked) {
	var tokens = [];
	var n = blanked.length;
	var i = 0;
	while (i < n) {
		var c = blanked.charAt(i);
		if (c === ' ' || c === '\t' || c === '\r' || c === '\n') {
			i++;
			continue;
		}
		var start = i;
		if (isIdentifierStart(c)) {
			while (i < n && isIdentifierPart(blanked.charAt(i))) {
				i++;
			}
			// f"..." is one string
			if (i - start === 1 && c === 'f' && blanked.charAt(i) === '"') {
				i = skipString(blanked, i);
				tokens.push({ type: 'str', value: blanked.substring(start, i), start: start, end: i });
				continue;
			}
			tokens.push({ type: 'id', value: blanked.substring(start, i), start: start, end: i });
		} else if (c >= '0' && c <= '9') {
			i = skipNumber(blanked, i);
			tokens.push({ type: 'num', value: blanked.substring(start, i), start: start, end: i });
		} else if (c === '"' || c === '\'') {
			i = skipString(blanked, i);
			tokens.push({ type: 'str', value: blanked.substring(start, i), start: start, end: i });
		} else if (c === '#') {
			// A directive takes the rest of its line
			var lineEnd = blanked.indexOf('\n', i);
			i = (lineEnd < 0 ? n : lineEnd);
			tokens.push({ type: 'directive', value: blanked.substring(start, i), start: start, end: i });
		} else if (c === ':' && blanked.charAt(i + 1) === ':') {
			i += 2;
			tokens.push({ type: 'punct', value: '::', start: start, end: i });
		} else {
			i++;
			tokens.push({ type: 'punct', value: c, start: start, end: i });
		}
	}
	return tokens;
}

/** `#include "file"` directives with the range of the file name, read from the original text */
function findIncludes(text, blanked) {
	var includes = [];
	var pattern = /^[ \t]*#[ \t]*include[ \t]+(["'])([^"'\r\n]+)\1/gm;
	var match;
	while ((match = pattern.exec(text)) !== null) {
		var hashOffset = match.index + match[0].indexOf('#');
		// A directive in a comment was blanked
		if (blanked.charAt(hashOffset) !== '#') {
			continue;
		}
		var nameStart = match.index + match[0].lastIndexOf(match[2]);
		includes.push({ path: match[2], start: nameStart, end: nameStart + match[2].length });
	}
	return includes;
}

// Source text of a declaration on one line, written the usual way: `const array<int>@ &in name`
function collapseSpaces(text) {
	return text.replace(/\s+/g, ' ')
		.replace(/\s*([@&\[\]>])/g, '$1')
		.replace(/([<\[])\s*/g, '$1')
		.replace(/\s*,\s*/g, ', ')
		.replace(/(\S)&(in|out|inout)?\b/g, '$1 &$2')
		.replace(/^\s+|\s+$/g, '');
}

/**
 * Scans the declarations of a document.
 * @returns {{context: string, includes: Array, symbols: Array}} a symbol is
 *   {kind, name, type, params, declaration, start, end, bodyStart, bodyEnd, visibleFrom, visibleTo, parent, namespace,
 *    bases, isMixin, isConst}, `parent` being the index of the symbol it's declared in (class, function) or -1
 */
function scanDocument(text) {
	var blanked = blankCommentsAndStrings(text);
	var tokens = tokenize(blanked);
	var symbols = [];
	var scopes = [{ kind: 'global', symbol: -1, locals: [], namespace: '' }];
	var n = tokens.length;
	var i = 0;
	var atStatementStart = true;

	var tok = function (k) {
		return (k < n ? tokens[k] : null);
	};
	var isValue = function (k, value) {
		return k < n && tokens[k].value === value && tokens[k].type !== 'str';
	};
	var current = function () {
		return scopes[scopes.length - 1];
	};
	var sourceText = function (from, to) {
		return collapseSpaces(text.substring(tokens[from].start, tokens[to - 1].end));
	};

	// Index of the token closing the bracket opened at @p k, or n
	var matching = function (k) {
		var open = tokens[k].value;
		var close = (open === '(' ? ')' : open === '[' ? ']' : open === '{' ? '}' : '>');
		var depth = 0;
		for (var m = k; m < n; m++) {
			if (tokens[m].type !== 'punct') {
				continue;
			}
			if (tokens[m].value === open) {
				depth++;
			} else if (tokens[m].value === close) {
				depth--;
				if (depth === 0) {
					return m;
				}
			} else if (open === '<' && (tokens[m].value === ';' || tokens[m].value === '{' || tokens[m].value === ')')) {
				return n;
			}
		}
		return n;
	};

	// A type at @p k: [const] [::] name [::name]* [<...>] [@ | [] | const]*, returns the index after it or -1
	var parseType = function (k) {
		var m = k;
		if (isValue(m, 'const')) {
			m++;
		}
		if (isValue(m, '::')) {
			m++;
		}
		var first = tok(m);
		if (first === null || first.type !== 'id' || NOT_A_TYPE.indexOf(first.value) >= 0) {
			return -1;
		}
		m++;
		while (isValue(m, '::') && tok(m + 1) !== null && tok(m + 1).type === 'id') {
			m += 2;
		}
		if (isValue(m, '<')) {
			var close = matching(m);
			if (close >= n) {
				return -1;
			}
			m = close + 1;
		}
		for (;;) {
			if (isValue(m, '@')) {
				m++;
			} else if (isValue(m, '[') && isValue(m + 1, ']')) {
				m += 2;
			} else if (isValue(m, 'const') && isValue(m - 1, '@')) {
				m++;
			} else {
				break;
			}
		}
		return m;
	};

	// Splits the parameters between the brackets at @p open and @p close into {type, name, text}
	var parseParams = function (open, close) {
		var params = [];
		var from = open + 1;
		var depth = 0;
		for (var m = open + 1; m <= close; m++) {
			var t = tokens[m];
			if (m < close && t.type === 'punct' && (t.value === '(' || t.value === '[' || t.value === '{' || t.value === '<')) {
				depth++;
			} else if (m < close && t.type === 'punct' && (t.value === ')' || t.value === ']' || t.value === '}' || t.value === '>')) {
				depth--;
			} else if (m === close || (depth === 0 && t.value === ',' && t.type === 'punct')) {
				if (m > from) {
					var end = m;
					for (var e = from; e < m; e++) {
						if (tokens[e].value === '=' && tokens[e].type === 'punct') {
							end = e;
							break;
						}
					}
					var last = tokens[end - 1];
					var hasName = (end - from >= 2 && last.type === 'id' && ['in', 'out', 'inout', 'const'].indexOf(last.value) < 0 &&
						tokens[end - 2].value !== '::');
					params.push({
						type: (hasName ? sourceText(from, end - 1) : sourceText(from, end)),
						name: (hasName ? last.value : ''),
						nameOffset: (hasName ? last.start : -1),
						text: sourceText(from, m)
					});
				}
				from = m + 1;
			}
		}
		return params;
	};

	var addSymbol = function (symbol) {
		var scope = current();
		symbol.parent = scope.symbol;
		symbol.namespace = scope.namespace;
		symbols.push(symbol);
		return symbols.length - 1;
	};

	// Skips an initializer up to the ',' or ';' that ends it, returns the index of that token
	var skipInitializer = function (k) {
		var depth = 0;
		for (var m = k; m < n; m++) {
			var t = tokens[m];
			if (t.type !== 'punct') {
				continue;
			}
			if (t.value === '(' || t.value === '[' || t.value === '{') {
				depth++;
			} else if (t.value === ')' || t.value === ']' || t.value === '}') {
				if (depth === 0) {
					return m;
				}
				depth--;
			} else if (depth === 0 && (t.value === ',' || t.value === ';')) {
				return m;
			}
		}
		return n;
	};

	// Variables after a type: name [= init] [, name [= init]]* ;
	var parseVariables = function (typeStart, typeEnd, kind) {
		var type = sourceText(typeStart, typeEnd);
		var m = typeEnd;
		var scope = current();
		for (;;) {
			var nameToken = tok(m);
			if (nameToken === null || nameToken.type !== 'id') {
				return m;
			}
			var index = addSymbol({
				kind: kind, name: nameToken.value, type: type, declaration: type + ' ' + nameToken.value,
				start: nameToken.start, end: nameToken.end, visibleFrom: nameToken.start, visibleTo: -1
			});
			scope.locals.push(index);
			m++;
			if (isValue(m, '[')) {
				m = matching(m) + 1;
			}
			if (isValue(m, '=') || isValue(m, '(')) {
				var initStart = m + 1;
				m = (isValue(m, '(') ? matching(m) + 1 : skipInitializer(m + 1));
				symbols[index].initializer = { start: (initStart < n ? tokens[initStart].start : 0), end: (m < n ? tokens[m].start : text.length) };
			}
			if (isValue(m, ',')) {
				m++;
				continue;
			}
			return (isValue(m, ';') ? m + 1 : m);
		}
	};

	var pushScope = function (kind, symbolIndex, openToken) {
		var outer = current();
		var namespace = outer.namespace;
		if (kind === 'namespace') {
			namespace = (namespace.length !== 0 ? namespace + '::' : '') + symbols[symbolIndex].name;
		}
		scopes.push({ kind: kind, symbol: symbolIndex, locals: [], namespace: namespace, open: openToken });
	};

	var popScope = function (closeToken) {
		if (scopes.length <= 1) {
			return;
		}
		var scope = scopes.pop();
		var endOffset = (closeToken !== null ? closeToken.end : text.length);
		for (var l = 0; l < scope.locals.length; l++) {
			if (symbols[scope.locals[l]].visibleTo < 0) {
				symbols[scope.locals[l]].visibleTo = endOffset;
			}
		}
		if (scope.symbol >= 0 && (scope.kind === 'class' || scope.kind === 'function' || scope.kind === 'namespace')) {
			symbols[scope.symbol].bodyEnd = endOffset;
		}
	};

	// A declaration in a global, namespace or class scope, returns the index after it or -1
	var parseDeclaration = function (k) {
		var m = k;
		var isMixin = false;
		var scope = current();
		while (tok(m) !== null && tok(m).type === 'id' && DECLARATION_MODIFIERS.indexOf(tok(m).value) >= 0) {
			isMixin = isMixin || tok(m).value === 'mixin';
			m++;
		}
		var t = tok(m);
		if (t === null) {
			return -1;
		}
		if (t.value === 'namespace' && tok(m + 1) !== null && tok(m + 1).type === 'id') {
			var nsEnd = m + 1;
			var nsName = tok(nsEnd).value;
			while (isValue(nsEnd + 1, '::') && tok(nsEnd + 2) !== null) {
				nsEnd += 2;
				nsName += '::' + tok(nsEnd).value;
			}
			if (!isValue(nsEnd + 1, '{')) {
				return -1;
			}
			var nsIndex = addSymbol({ kind: 'namespace', name: nsName, start: tok(m + 1).start, end: tok(nsEnd).end, bodyStart: tok(nsEnd + 1).start });
			pushScope('namespace', nsIndex, tok(nsEnd + 1));
			return nsEnd + 2;
		}
		if ((t.value === 'class' || t.value === 'interface') && tok(m + 1) !== null && tok(m + 1).type === 'id') {
			var nameToken = tok(m + 1);
			var bases = [];
			var p = m + 2;
			if (isValue(p, ':')) {
				p++;
				while (p < n && !isValue(p, '{') && !isValue(p, ';')) {
					if (tokens[p].type === 'id') {
						var baseName = tokens[p].value;
						while (isValue(p + 1, '::') && tok(p + 2) !== null) {
							p += 2;
							baseName += '::' + tokens[p].value;
						}
						bases.push(baseName);
					}
					p++;
				}
			}
			var classIndex = addSymbol({
				kind: t.value, name: nameToken.value, start: nameToken.start, end: nameToken.end, bases: bases,
				declaration: t.value + ' ' + nameToken.value + (bases.length !== 0 ? ' : ' + bases.join(', ') : ''),
				isMixin: isMixin
			});
			if (isValue(p, '{')) {
				symbols[classIndex].bodyStart = tokens[p].start;
				pushScope('class', classIndex, tokens[p]);
				return p + 1;
			}
			return p + 1;
		}
		if (t.value === 'enum' && tok(m + 1) !== null && tok(m + 1).type === 'id') {
			var enumToken = tok(m + 1);
			var enumIndex = addSymbol({ kind: 'enum', name: enumToken.value, declaration: 'enum ' + enumToken.value, start: enumToken.start, end: enumToken.end });
			var q = m + 2;
			if (!isValue(q, '{')) {
				return q;
			}
			var enumClose = matching(q);
			symbols[enumIndex].bodyStart = tokens[q].start;
			symbols[enumIndex].bodyEnd = (enumClose < n ? tokens[enumClose].end : text.length);
			var expectName = true;
			for (var e = q + 1; e < enumClose; e++) {
				if (expectName && tokens[e].type === 'id') {
					symbols.push({
						kind: 'enumValue', name: tokens[e].value, type: enumToken.value, declaration: enumToken.value + '::' + tokens[e].value,
						start: tokens[e].start, end: tokens[e].end, parent: enumIndex, namespace: scope.namespace
					});
					expectName = false;
				} else if (tokens[e].value === ',') {
					expectName = true;
				}
			}
			return (isValue(enumClose + 1, ';') ? enumClose + 2 : enumClose + 1);
		}
		if (t.value === 'funcdef') {
			var semicolon = m;
			while (semicolon < n && !isValue(semicolon, ';')) {
				semicolon++;
			}
			for (var f = m + 1; f < semicolon; f++) {
				if (tokens[f].type === 'id' && isValue(f + 1, '(')) {
					addSymbol({
						kind: 'funcdef', name: tokens[f].value, declaration: sourceText(m, semicolon),
						returnType: sourceText(m + 1, f), params: parseParams(f + 1, matching(f + 1)), start: tokens[f].start, end: tokens[f].end
					});
					break;
				}
			}
			return semicolon + 1;
		}
		if (t.value === 'typedef' || t.value === 'import' || t.value === 'using') {
			while (m < n && !isValue(m, ';')) {
				m++;
			}
			return m + 1;
		}

		// Constructor and destructor of a class
		var className = (scope.kind === 'class' ? symbols[scope.symbol].name : null);
		var typeStart = m;
		var typeEnd;
		var nameIndex;
		if (className !== null && isValue(m, '~') && isValue(m + 1, className)) {
			typeEnd = m;
			nameIndex = m + 1;
		} else if (className !== null && isValue(m, className) && isValue(m + 1, '(')) {
			typeEnd = m;
			nameIndex = m;
		} else {
			typeEnd = parseType(m);
			if (typeEnd < 0) {
				return -1;
			}
			if (isValue(typeEnd, '&')) {
				typeEnd++;
			}
			nameIndex = typeEnd;
		}
		var nameTok = tok(nameIndex);
		if (nameTok === null || nameTok.type !== 'id') {
			return -1;
		}

		if (isValue(nameIndex + 1, '(')) {
			var close = matching(nameIndex + 1);
			if (close >= n) {
				return -1;
			}
			var r = close + 1;
			var isConst = false;
			while (tok(r) !== null && tok(r).type === 'id' && METHOD_ATTRIBUTES.indexOf(tok(r).value) >= 0) {
				isConst = isConst || tok(r).value === 'const';
				r++;
			}
			var returnType = (typeEnd > typeStart ? sourceText(typeStart, typeEnd) : '');
			var params = parseParams(nameIndex + 1, close);
			var functionIndex = addSymbol({
				kind: (scope.kind === 'class' ? 'method' : 'function'), name: (isValue(nameIndex - 1, '~') ? '~' : '') + nameTok.value,
				returnType: returnType, params: params, isConst: isConst, isMixin: isMixin,
				declaration: (isMixin ? 'mixin ' : '') + (returnType.length !== 0 ? returnType + ' ' : '') + nameTok.value + '(' +
					params.map(function (p) { return p.text; }).join(', ') + ')' + (isConst ? ' const' : ''),
				start: nameTok.start, end: nameTok.end
			});
			if (isValue(r, '{')) {
				symbols[functionIndex].bodyStart = tokens[r].start;
				pushScope('function', functionIndex, tokens[r]);
				var body = current();
				for (var pi = 0; pi < params.length; pi++) {
					if (params[pi].name.length === 0) {
						continue;
					}
					body.locals.push(addSymbol({
						kind: 'parameter', name: params[pi].name, type: params[pi].type, declaration: params[pi].text,
						start: params[pi].nameOffset, end: params[pi].nameOffset + params[pi].name.length, visibleFrom: tokens[r].start, visibleTo: -1
					}));
				}
				return r + 1;
			}
			return (isValue(r, ';') ? r + 1 : r);
		}

		// A virtual property with get and set accessors
		if (isValue(nameIndex + 1, '{')) {
			var propertyClose = matching(nameIndex + 1);
			var propertyType = sourceText(typeStart, typeEnd);
			var accessorText = blanked.substring(tokens[nameIndex + 1].start, propertyClose < n ? tokens[propertyClose].end : text.length);
			addSymbol({
				kind: 'property', name: nameTok.value, type: propertyType, declaration: propertyType + ' ' + nameTok.value,
				readOnly: !/\bset\b/.test(accessorText), start: nameTok.start, end: nameTok.end
			});
			return propertyClose + 1;
		}

		if (isValue(nameIndex + 1, '=') || isValue(nameIndex + 1, ';') || isValue(nameIndex + 1, ',') || isValue(nameIndex + 1, '[')) {
			return parseVariables(typeStart, typeEnd, scope.kind === 'class' ? 'field' : 'variable');
		}
		return -1;
	};

	// A local declaration in a function, returns the index after its type and names, or -1
	var parseLocal = function (k) {
		var typeEnd = parseType(k);
		if (typeEnd < 0 || tok(typeEnd) === null || tok(typeEnd).type !== 'id' || language.isKeyword(tok(typeEnd).value) && tok(typeEnd).value !== 'auto') {
			return -1;
		}
		var after = tok(typeEnd + 1);
		if (after === null || (after.value !== '=' && after.value !== ';' && after.value !== ',' && after.value !== '(' && after.value !== ':' && after.value !== '[')) {
			return -1;
		}
		// `a * b;` and `a < b;` aren't declarations, `Type@ x;` and `array<T> x;` are
		if (typeEnd === k + 1 || tokens[typeEnd - 1].type === 'id' || tokens[typeEnd - 1].value === '@' || tokens[typeEnd - 1].value === ']' || tokens[typeEnd - 1].value === '>') {
			if (after.value === ':') {
				// foreach (Type value : collection)
				var index = addSymbol({
					kind: 'local', name: tok(typeEnd).value, type: sourceText(k, typeEnd), declaration: sourceText(k, typeEnd) + ' ' + tok(typeEnd).value,
					start: tok(typeEnd).start, end: tok(typeEnd).end, visibleFrom: tok(typeEnd).start, visibleTo: -1
				});
				current().locals.push(index);
				return typeEnd + 1;
			}
			return parseVariables(k, typeEnd, 'local');
		}
		return -1;
	};

	while (i < n) {
		var t = tokens[i];
		var scope = current();
		if (t.type === 'directive') {
			i++;
			atStatementStart = true;
			continue;
		}
		if (t.type === 'punct' && t.value === '}') {
			if (scope.kind !== 'global') {
				popScope(t);
			}
			i++;
			atStatementStart = true;
			continue;
		}
		if (t.type === 'punct' && t.value === '{') {
			pushScope('block', -1, t);
			i++;
			atStatementStart = true;
			continue;
		}
		if (t.type === 'punct' && t.value === ';') {
			i++;
			atStatementStart = true;
			continue;
		}
		if (atStatementStart) {
			var next = -1;
			if (scope.kind === 'global' || scope.kind === 'namespace' || scope.kind === 'class') {
				next = parseDeclaration(i);
			} else if (t.value === 'for' || t.value === 'foreach') {
				// The declaration in the brackets is visible in the loop
				if (isValue(i + 1, '(')) {
					var local = parseLocal(i + 2);
					next = (local >= 0 ? local : i + 2);
				}
			} else {
				next = parseLocal(i);
			}
			if (next > i) {
				i = next;
				atStatementStart = (i > 0 && i <= n && (tokens[i - 1].value === ';' || tokens[i - 1].value === '{' || tokens[i - 1].value === '}'));
				continue;
			}
		}
		atStatementStart = false;
		i++;
	}
	while (scopes.length > 1) {
		popScope(null);
	}

	return {
		context: language.detectContext(text),
		includes: findIncludes(text, blanked),
		symbols: symbols,
		blanked: blanked
	};
}

/**
 * The expression before @p offset that a `.` or `::` applies to, read backwards from the text: the word being typed,
 * the operator before it, and the parts of the chain, e.g. `jjObjects[i].creator.na` gives prefix `na`, operator `.`
 * and parts `jjObjects` (indexed) and `creator`.
 * @returns {{prefix: string, prefixStart: number, operator: (string|null), parts: Array<{name: string, call: boolean, index: number}>}}
 */
function chainBefore(text, offset) {
	var i = offset;
	while (i > 0 && isIdentifierPart(text.charAt(i - 1))) {
		i--;
	}
	var result = { prefix: text.substring(i, offset), prefixStart: i, operator: null, parts: [] };
	var skipSpaces = function (k) {
		while (k > 0 && /\s/.test(text.charAt(k - 1))) {
			k--;
		}
		return k;
	};
	// The operator before a name only on its line, a line ending with `x.` being typed doesn't continue on the next one
	var skipLineSpaces = function (k) {
		while (k > 0 && (text.charAt(k - 1) === ' ' || text.charAt(k - 1) === '\t')) {
			k--;
		}
		return k;
	};
	var k = skipLineSpaces(i);
	if (text.charAt(k - 1) === '.' && text.charAt(k - 2) !== '.') {
		result.operator = '.';
		k--;
	} else if (text.substr(k - 2, 2) === '::') {
		result.operator = '::';
		k -= 2;
	} else {
		return result;
	}

	for (;;) {
		k = skipSpaces(k);
		var suffixes = [];
		while (text.charAt(k - 1) === ')' || text.charAt(k - 1) === ']') {
			var close = text.charAt(k - 1);
			var open = (close === ')' ? '(' : '[');
			var depth = 0;
			var m = k - 1;
			for (; m >= 0; m--) {
				var c = text.charAt(m);
				if (c === close) {
					depth++;
				} else if (c === open) {
					depth--;
					if (depth === 0) {
						break;
					}
				} else if (c === '"' || c === '\'') {
					// A string in the brackets, back to its opening quote
					var q = m - 1;
					while (q >= 0 && !(text.charAt(q) === c && text.charAt(q - 1) !== '\\')) {
						q--;
					}
					m = q;
				}
			}
			if (m < 0) {
				return result;
			}
			suffixes.unshift(close === ')' ? 'call' : 'index');
			k = skipSpaces(m);
		}
		var end = k;
		while (k > 0 && isIdentifierPart(text.charAt(k - 1))) {
			k--;
		}
		var name = text.substring(k, end);
		if (name.length === 0 || !isIdentifierStart(name.charAt(0))) {
			// A bracketed expression or a literal, it can't be resolved
			result.parts.unshift({ name: '', call: false, index: 0, unresolved: true });
			return result;
		}
		var part = { name: name, call: suffixes.length !== 0 && suffixes[0] === 'call', index: suffixes.filter(function (s) { return s === 'index'; }).length };
		k = skipLineSpaces(k);
		// A qualified name, A::B::name
		while (text.substr(k - 2, 2) === '::') {
			var nsEnd = skipSpaces(k - 2);
			var nsStart = nsEnd;
			while (nsStart > 0 && isIdentifierPart(text.charAt(nsStart - 1))) {
				nsStart--;
			}
			if (nsStart === nsEnd) {
				break;
			}
			part.name = text.substring(nsStart, nsEnd) + '::' + part.name;
			k = skipSpaces(nsStart);
		}
		result.parts.unshift(part);
		if (text.charAt(k - 1) === '.' && text.charAt(k - 2) !== '.') {
			k--;
			continue;
		}
		return result;
	}
}

/**
 * The call @p offset is in: the offset of its opening bracket and the index of the argument, from the blanked text, so
 * brackets in strings and comments don't count.
 * @returns {{open: number, argument: number}|null}
 */
function callAt(blanked, offset) {
	var depth = 0;
	var argument = 0;
	for (var i = offset - 1; i >= 0; i--) {
		var c = blanked.charAt(i);
		if (c === ')' || c === ']' || c === '}') {
			depth++;
		} else if (c === '(' || c === '[' || c === '{') {
			if (depth === 0) {
				return (c === '(' ? { open: i, argument: argument } : null);
			}
			depth--;
		} else if (c === ';' && depth === 0) {
			return null;
		} else if (c === ',' && depth === 0) {
			argument++;
		}
	}
	return null;
}

/** The identifier around @p offset, or null */
function wordAt(text, offset) {
	var start = offset;
	var end = offset;
	while (start > 0 && isIdentifierPart(text.charAt(start - 1))) {
		start--;
	}
	while (end < text.length && isIdentifierPart(text.charAt(end))) {
		end++;
	}
	if (start === end || !isIdentifierStart(text.charAt(start))) {
		return null;
	}
	return { word: text.substring(start, end), start: start, end: end };
}

/** True if the cursor at @p offset is in a comment or in the text of a string (the fields of a format string are code) */
function isInCommentOrString(text, blanked, offset) {
	// The nearest character before the cursor on its line that isn't a space tells, it was blanked if it's in one
	var lineStart = text.lastIndexOf('\n', offset - 1) + 1;
	var k = offset - 1;
	while (k >= lineStart && /\s/.test(text.charAt(k))) {
		k--;
	}
	if (k < lineStart) {
		// Only spaces before it, a comment of more lines or a heredoc string still blanks them
		return (offset < blanked.length && blanked.charAt(offset) !== text.charAt(offset) && !/\s/.test(text.charAt(offset)));
	}
	if (blanked.charAt(k) === text.charAt(k)) {
		return false;
	}
	return !isInFormatField(text, blanked, offset);
}

// In a format string, between the braces of a field
function isInFormatField(text, blanked, offset) {
	var lineStart = text.lastIndexOf('\n', offset - 1) + 1;
	for (var i = offset - 1; i >= lineStart; i--) {
		if (blanked.charAt(i) === '"' && text.charAt(i - 1) === 'f') {
			var depth = 0;
			for (var k = i + 1; k < offset; k++) {
				var c = text.charAt(k);
				if (c === '{' && text.charAt(k + 1) === '{' && depth === 0) {
					k++;
				} else if (c === '{') {
					depth++;
				} else if (c === '}' && depth > 0) {
					depth--;
				}
			}
			return depth > 0;
		}
	}
	return false;
}

module.exports = {
	blankCommentsAndStrings: blankCommentsAndStrings,
	skipString: skipString,
	tokenize: tokenize,
	findIncludes: findIncludes,
	scanDocument: scanDocument,
	chainBefore: chainBefore,
	callAt: callAt,
	wordAt: wordAt,
	isInCommentOrString: isInCommentOrString,
	isInFormatField: isInFormatField
};
