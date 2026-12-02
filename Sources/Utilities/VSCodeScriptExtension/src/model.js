'use strict';

/**
 * What a script knows at a place: the type of an expression, the members of a type, what a name refers to, and from
 * that the completion, hover, signature help and definition results, in a neutral form the extension maps onto the
 * `vscode` API. The documents a script includes are searched too.
 *
 * No `vscode` import - the tests load this module in plain JS.
 */

var analysis = require('./analysis.js');
var apiModule = require('./api.js');
var language = require('./language.js');

var GLOBAL_KINDS = ['function', 'variable', 'class', 'interface', 'enum', 'funcdef', 'namespace', 'property', 'enumValue'];

/**
 * @param {string} text the document
 * @param {object} scan analysis.scanDocument() of the document
 * @param {object|null} apiIndex the api.ApiIndex of the context of the document
 * @param {Array<{path: string, text: string, scan: object}>} [includes] the documents it includes
 */
function Model(text, scan, apiIndex, includes) {
	this.text = text;
	this.scan = scan;
	this.api = apiIndex;
	this.documents = [{ path: null, text: text, scan: scan }].concat(includes || []);
	this.inferDepth = 0;
}

// ------------------------------------------------------------------ symbols of the documents

/** The innermost symbol of the kinds whose body contains @p offset, as {symbol, index} or null */
Model.prototype.enclosing = function (offset, kinds) {
	var best = null;
	var symbols = this.scan.symbols;
	for (var i = 0; i < symbols.length; i++) {
		var s = symbols[i];
		if (kinds.indexOf(s.kind) < 0 || s.bodyStart === undefined || offset <= s.bodyStart) {
			continue;
		}
		if (s.bodyEnd !== undefined && offset >= s.bodyEnd) {
			continue;
		}
		if (best === null || s.bodyStart >= best.symbol.bodyStart) {
			best = { symbol: s, index: i };
		}
	}
	return best;
};

/** Parameters and locals visible at @p offset, the nearest declaration of each name */
Model.prototype.visibleLocals = function (offset) {
	var result = {};
	var func = this.enclosing(offset, ['function', 'method']);
	if (func === null) {
		return result;
	}
	var symbols = this.scan.symbols;
	for (var i = 0; i < symbols.length; i++) {
		var s = symbols[i];
		if ((s.kind !== 'local' && s.kind !== 'parameter') || s.visibleFrom > offset || (s.visibleTo >= 0 && offset > s.visibleTo)) {
			continue;
		}
		if (s.start < func.symbol.start || (func.symbol.bodyEnd !== undefined && s.start > func.symbol.bodyEnd)) {
			continue;
		}
		if (!result[s.name] || result[s.name].start < s.start) {
			result[s.name] = s;
		}
	}
	return result;
};

/** Symbols declared at the top level or in a namespace, of this document and of those it includes */
Model.prototype.globalSymbols = function () {
	var out = [];
	for (var d = 0; d < this.documents.length; d++) {
		var symbols = this.documents[d].scan.symbols;
		for (var i = 0; i < symbols.length; i++) {
			var s = symbols[i];
			if (GLOBAL_KINDS.indexOf(s.kind) < 0) {
				continue;
			}
			var parent = (s.parent >= 0 ? symbols[s.parent] : null);
			if (s.kind === 'enumValue' || parent === null || parent.kind === 'namespace') {
				out.push({ symbol: s, document: this.documents[d] });
			}
		}
	}
	return out;
};

Model.prototype.findGlobal = function (name, kinds) {
	var simple = name.split('::').pop();
	var globals = this.globalSymbols();
	var found = [];
	for (var i = 0; i < globals.length; i++) {
		var s = globals[i].symbol;
		if (s.name === simple && (!kinds || kinds.indexOf(s.kind) >= 0)) {
			found.push(globals[i]);
		}
	}
	return found;
};

/** A class or an interface of the documents by its name, as {symbol, index, document} or null */
Model.prototype.findClass = function (name) {
	var simple = apiModule.parseType(name).base.split('::').pop();
	for (var d = 0; d < this.documents.length; d++) {
		var symbols = this.documents[d].scan.symbols;
		for (var i = 0; i < symbols.length; i++) {
			if ((symbols[i].kind === 'class' || symbols[i].kind === 'interface') && symbols[i].name === simple) {
				return { symbol: symbols[i], index: i, document: this.documents[d] };
			}
		}
	}
	return null;
};

/** Members of a class of the documents: fields, properties and methods, also of its bases */
Model.prototype.classMembers = function (classRef, seen) {
	var members = [];
	seen = seen || [];
	if (classRef === null || seen.indexOf(classRef.symbol) >= 0) {
		return members;
	}
	seen.push(classRef.symbol);
	var symbols = classRef.document.scan.symbols;
	for (var i = 0; i < symbols.length; i++) {
		var s = symbols[i];
		if (s.parent === classRef.index && (s.kind === 'field' || s.kind === 'property' || s.kind === 'method')) {
			members.push({ symbol: s, document: classRef.document, owner: classRef.symbol.name });
		}
	}
	var bases = classRef.symbol.bases || [];
	for (var b = 0; b < bases.length; b++) {
		var baseRef = this.findClass(bases[b]);
		if (baseRef !== null) {
			members = members.concat(this.classMembers(baseRef, seen));
		} else if (this.api) {
			var apiMembers = this.api.membersOf(bases[b]);
			members = members.concat(apiMembers.properties.map(function (p) { return { api: p, kind: 'property' }; }));
			members = members.concat(apiMembers.methods.map(function (m) { return { api: m, kind: 'method' }; }));
		}
	}
	return members;
};

// ------------------------------------------------------------------ types

/** The type of a local declared with `auto`, from its initializer */
Model.prototype.inferType = function (symbol) {
	if (!/\bauto\b/.test(symbol.type) || !symbol.initializer || this.inferDepth > 4) {
		return symbol.type;
	}
	var expression = this.text.substring(symbol.initializer.start, symbol.initializer.end).replace(/[;\s]+$/, '').trim();
	var castMatch = /^cast\s*<\s*([^>]+?)\s*>/.exec(expression);
	if (castMatch) {
		return castMatch[1] + '@';
	}
	var constructMatch = /^([A-Za-z_][\w:]*)\s*\(/.exec(expression);
	if (constructMatch && /\)$/.test(expression) && this.isTypeName(constructMatch[1])) {
		return constructMatch[1];
	}
	this.inferDepth++;
	var chain = analysis.chainBefore(expression + '.', expression.length + 1);
	var type = (chain.parts.length !== 0 ? this.resolveChain(chain.parts, symbol.start) : null);
	this.inferDepth--;
	return type || symbol.type;
};

Model.prototype.isTypeName = function (name) {
	if (language.isPrimitiveType(name) || this.findClass(name) !== null || this.findGlobal(name, ['enum', 'funcdef']).length !== 0) {
		return true;
	}
	return !!(this.api && this.api.findType(name));
};

/** What a single name refers to at @p offset: {type, indexed, symbol | api, kind} or null */
Model.prototype.resolveName = function (name, offset, isCall) {
	if (name === 'this') {
		var cls = this.enclosing(offset, ['class']);
		return (cls !== null ? { type: cls.symbol.name + '@', kind: 'this', symbol: cls.symbol } : null);
	}
	if (name.indexOf('::') < 0) {
		var locals = this.visibleLocals(offset);
		if (Object.prototype.hasOwnProperty.call(locals, name)) {
			return { type: this.inferType(locals[name]), kind: locals[name].kind, symbol: locals[name], document: this.documents[0] };
		}
		var classRef = this.enclosing(offset, ['class']);
		if (classRef !== null) {
			var member = this.findMember(classRef.symbol.name, name, isCall);
			if (member !== null) {
				return member;
			}
		}
	}

	var globals = this.findGlobal(name);
	for (var i = 0; i < globals.length; i++) {
		var s = globals[i].symbol;
		if (isCall && s.kind === 'function') {
			return { type: s.returnType, kind: 'function', symbol: s, document: globals[i].document };
		}
		if (!isCall && (s.kind === 'variable' || s.kind === 'property')) {
			return { type: s.type, kind: s.kind, symbol: s, document: globals[i].document };
		}
		if (s.kind === 'class' || s.kind === 'interface' || s.kind === 'enum' || s.kind === 'funcdef' || s.kind === 'namespace' || s.kind === 'enumValue') {
			return { type: (s.kind === 'enumValue' ? s.type : s.name), kind: s.kind, symbol: s, document: globals[i].document };
		}
	}
	if (this.api) {
		var variable = this.api.findVariable(name);
		if (variable && !isCall) {
			return { type: variable.type, indexed: !!variable.indexed, kind: 'variable', api: variable };
		}
		var functions = this.api.findFunctions(name);
		if (functions.length !== 0) {
			return { type: functions[0].returnType, kind: 'function', api: functions[0], overloads: functions };
		}
		var type = this.api.findType(name);
		if (type) {
			return { type: name, kind: 'type', api: type };
		}
		var enumValue = this.api.findEnumValue(name);
		if (enumValue) {
			return { type: apiModule.qualified(enumValue.enumType), kind: 'enumValue', api: enumValue };
		}
	}
	if (language.isPrimitiveType(name)) {
		return { type: name, kind: 'type' };
	}
	return null;
};

/** A member of a type by its name: of a class of the documents, of a type of the API, or a mixin function */
Model.prototype.findMember = function (ownerType, name, isCall) {
	var classRef = this.findClass(ownerType);
	if (classRef !== null) {
		var members = this.classMembers(classRef);
		for (var i = 0; i < members.length; i++) {
			var m = members[i];
			if (m.symbol) {
				if (m.symbol.name !== name) {
					continue;
				}
				if (m.symbol.kind === 'method') {
					return { type: m.symbol.returnType, kind: 'method', symbol: m.symbol, document: m.document, owner: m.owner };
				}
				return { type: m.symbol.type, kind: m.symbol.kind, symbol: m.symbol, document: m.document, owner: m.owner };
			}
			if (m.api.name === name) {
				if (m.kind === 'method') {
					return { type: m.api.overloads[0].returnType, kind: 'method', api: m.api.overloads[0], overloads: m.api.overloads };
				}
				return { type: m.api.type, indexed: !!m.api.indexed, kind: 'property', api: m.api };
			}
		}
	} else if (this.api) {
		var property = this.api.findProperty(ownerType, name);
		if (property && !isCall) {
			return { type: property.type, indexed: !!property.indexed, kind: 'property', api: property };
		}
		var methods = this.api.findMethods(ownerType, name);
		if (methods.length !== 0) {
			return { type: methods[0].returnType, kind: 'method', api: methods[0], overloads: methods };
		}
		if (property) {
			return { type: property.type, indexed: !!property.indexed, kind: 'property', api: property };
		}
	}
	var mixins = this.mixinsFor(ownerType).filter(function (mixin) { return mixin.symbol.name === name; });
	if (mixins.length !== 0) {
		return { type: mixins[0].symbol.returnType, kind: 'mixin', symbol: mixins[0].symbol, document: mixins[0].document };
	}
	return null;
};

/** Mixin functions of the documents that can be called on a value of the type */
Model.prototype.mixinsFor = function (ownerType) {
	if (this.scan.context !== language.CONTEXT_RESURRECTION) {
		return [];
	}
	var owner = apiModule.parseType(ownerType).base;
	var self = this;
	return this.globalSymbols().filter(function (g) {
		var s = g.symbol;
		if (s.kind !== 'function' || !s.isMixin || !s.params || s.params.length === 0) {
			return false;
		}
		var self0 = apiModule.parseType(s.params[0].type).base;
		return self0 === owner || self.derivesFrom(owner, self0);
	});
};

Model.prototype.derivesFrom = function (typeName, baseName) {
	var guard = 0;
	var current = typeName;
	while (current && guard++ < 16) {
		var classRef = this.findClass(current);
		if (classRef !== null) {
			var bases = classRef.symbol.bases || [];
			if (bases.indexOf(baseName) >= 0) {
				return true;
			}
			current = bases.length !== 0 ? bases[0] : null;
		} else {
			var type = (this.api ? this.api.findType(current) : null);
			if (!type) {
				return false;
			}
			if (type.base === baseName || type.interfaces.indexOf(baseName) >= 0) {
				return true;
			}
			current = type.base;
		}
	}
	return false;
};

/** What indexing a value of the type gives */
Model.prototype.elementType = function (type) {
	var parsed = apiModule.parseType(type);
	if (parsed.arrayOf !== null) {
		return parsed.arrayOf;
	}
	var classRef = this.findClass(type);
	if (classRef !== null) {
		var members = this.classMembers(classRef);
		for (var i = 0; i < members.length; i++) {
			if (members[i].symbol && members[i].symbol.name === 'opIndex') {
				return members[i].symbol.returnType;
			}
		}
		return null;
	}
	return (this.api ? this.api.elementType(type) : null);
};

/** The type of a chain from analysis.chainBefore(), or null */
Model.prototype.resolveChain = function (parts, offset) {
	var type = null;
	for (var i = 0; i < parts.length; i++) {
		var part = parts[i];
		if (part.unresolved) {
			return null;
		}
		var resolved = (i === 0 ? this.resolveName(part.name, offset, part.call) : this.findMember(type, part.name, part.call));
		if (resolved === null || !resolved.type) {
			return null;
		}
		type = resolved.type;
		var indexes = part.index;
		if (resolved.indexed && indexes > 0) {
			indexes--;
		}
		while (indexes-- > 0) {
			type = this.elementType(type);
			if (type === null) {
				return null;
			}
		}
	}
	return type;
};

// ------------------------------------------------------------------ results for the editor

function functionLabel(func) {
	return func.declaration || ((func.returnType ? func.returnType + ' ' : '') + func.name + '(' + (func.params || []).map(function (p) {
		return p.text || (p.type + (p.name ? ' ' + p.name : '') + (p['default'] ? ' = ' + p['default'] : ''));
	}).join(', ') + ')');
}

function paramLabels(func) {
	return (func.params || []).map(function (p) {
		return p.text || (p.type + (p.name ? ' ' + p.name : '') + (p['default'] ? ' = ' + p['default'] : ''));
	});
}

function item(label, kind, detail, doc, extra) {
	var out = { label: label, kind: kind, detail: detail || null, doc: doc || null };
	if (extra) {
		for (var key in extra) {
			if (Object.prototype.hasOwnProperty.call(extra, key)) {
				out[key] = extra[key];
			}
		}
	}
	return out;
}

/** Members a value of the type offers after `.` */
Model.prototype.memberItems = function (type) {
	var items = [];
	var seen = {};
	var add = function (entry) {
		if (!seen[entry.label]) {
			seen[entry.label] = true;
			items.push(entry);
		}
	};
	var classRef = this.findClass(type);
	var members = (classRef !== null ? this.classMembers(classRef) : null);
	if (members !== null) {
		members.forEach(function (m) {
			if (m.symbol) {
				var s = m.symbol;
				if (s.name.charAt(0) === '~' || s.name === m.owner || /^op[A-Z]/.test(s.name)) {
					return;
				}
				add(item(s.name, s.kind === 'method' ? 'method' : (s.kind === 'property' ? 'property' : 'field'),
					s.kind === 'method' ? functionLabel(s) : s.declaration, null, { sortText: '1' }));
			} else if (m.kind === 'method') {
				add(item(m.api.name, 'method', functionLabel(m.api.overloads[0]), m.api.overloads[0].doc, { overloads: m.api.overloads.length, sortText: '2' }));
			} else if (m.api.access !== 'private') {
				add(item(m.api.name, 'property', m.api.type + ' ' + m.api.name, m.api.doc, { sortText: '2' }));
			}
		});
	} else if (this.api) {
		var apiMembers = this.api.membersOf(type);
		apiMembers.properties.forEach(function (p) {
			if (p.access === 'private' || p.access === 'protected') {
				return;
			}
			add(item(p.name, 'property', (p.type || '?') + ' ' + p.name + (p.readOnly ? ' (read-only)' : ''), p.doc, { sortText: '1' }));
		});
		apiMembers.methods.forEach(function (m) {
			add(item(m.name, 'method', functionLabel(m.overloads[0]), m.overloads[0].doc, { overloads: m.overloads.length, sortText: '1' }));
		});
	}
	this.mixinsFor(type).forEach(function (mixin) {
		add(item(mixin.symbol.name, 'mixin', functionLabel(mixin.symbol), language.LANGUAGE_EXTENSIONS.mixin, { sortText: '3' }));
	});
	return items;
};

/** What `Name::` offers: values of an enum, the content of a namespace */
Model.prototype.scopeItems = function (scopeName) {
	var items = [];
	var simple = scopeName.split('::').pop();
	var globals = this.globalSymbols();
	for (var i = 0; i < globals.length; i++) {
		var s = globals[i].symbol;
		if (s.kind === 'enumValue' && s.type === simple) {
			items.push(item(s.name, 'enumMember', s.declaration));
		} else if (s.parent >= 0 && s.namespace === scopeName && s.kind !== 'enumValue') {
			items.push(item(s.name, s.kind === 'function' ? 'function' : s.kind, s.kind === 'function' ? functionLabel(s) : (s.declaration || s.name)));
		}
	}
	if (this.api) {
		var ns = this.api.findNamespace(scopeName);
		if (ns) {
			ns.values.forEach(function (v) {
				items.push(item(v.name, 'enumMember', v.enumType.name + ' = ' + v.value, v.enumType.doc));
			});
			ns.types.forEach(function (t) {
				items.push(item(t.name, t.kind === 'enum' ? 'enum' : 'class', t.kind + ' ' + t.name, t.doc));
			});
			ns.functions.forEach(function (f) {
				items.push(item(f.name, 'function', functionLabel(f), f.doc));
			});
			ns.variables.forEach(function (v) {
				items.push(item(v.name, 'variable', (v.type || '?') + ' ' + v.name, v.doc));
			});
		}
	}
	return items;
};

/** What a name can be where no `.` or `::` precedes it */
Model.prototype.scopeNames = function (offset) {
	var items = [];
	var seen = {};
	var add = function (entry) {
		if (!seen[entry.label]) {
			seen[entry.label] = true;
			items.push(entry);
		}
	};
	var locals = this.visibleLocals(offset);
	for (var name in locals) {
		if (Object.prototype.hasOwnProperty.call(locals, name)) {
			add(item(name, 'variable', locals[name].declaration, null, { sortText: '0' }));
		}
	}
	var classRef = this.enclosing(offset, ['class']);
	if (classRef !== null) {
		this.memberItems(classRef.symbol.name).forEach(function (m) {
			m.sortText = '1';
			add(m);
		});
	}
	this.globalSymbols().forEach(function (g) {
		var s = g.symbol;
		if (s.kind === 'enumValue') {
			return;
		}
		var kind = (s.kind === 'variable' || s.kind === 'property' ? 'variable' : s.kind);
		add(item(s.name, kind, s.kind === 'function' ? functionLabel(s) : (s.declaration || s.name), null, { sortText: '2' }));
	});
	if (this.api) {
		this.api.all.variables.forEach(function (v) {
			if (!v.namespace) {
				add(item(v.name, 'variable', (v.type || '?') + ' ' + v.name + (v.readOnly ? ' (read-only)' : ''), v.doc, { sortText: '3' }));
			}
		});
		this.api.all.functions.forEach(function (f) {
			if (!f.namespace) {
				add(item(f.name, 'function', functionLabel(f), f.doc, { sortText: '3' }));
			}
		});
		this.api.all.types.forEach(function (t) {
			if (!t.namespace) {
				add(item(t.name, t.kind === 'enum' ? 'enum' : (t.kind === 'funcdef' ? 'funcdef' : (t.kind === 'interface' ? 'interface' : 'class')),
					t.kind + ' ' + t.name + (t.subTypes.length !== 0 ? '<' + t.subTypes.join(', ') + '>' : ''), t.doc, { sortText: '4' }));
			}
		});
		for (var ns in this.api.namespaces) {
			if (Object.prototype.hasOwnProperty.call(this.api.namespaces, ns) && ns.indexOf('::') < 0) {
				add(item(ns, 'namespace', 'namespace ' + ns, null, { sortText: '5' }));
			}
		}
	}
	Object.keys(language.PRIMITIVE_TYPES).forEach(function (t) {
		add(item(t, 'type', language.PRIMITIVE_TYPES[t], null, { sortText: '6' }));
	});
	language.KEYWORDS.forEach(function (k) {
		add(item(k, 'keyword', null, null, { sortText: '7' }));
	});
	// Hooks the script doesn't define yet, where a function can be declared
	if (this.enclosing(offset, ['function', 'method', 'class']) === null) {
		var hooks = (this.scan.context === language.CONTEXT_RESURRECTION ? language.RESURRECTION_HOOKS : (this.api ? this.api.hooks : []));
		var defined = this.globalSymbols().map(function (g) { return g.symbol.name; });
		hooks.forEach(function (hook) {
			if (defined.indexOf(hook.name) < 0) {
				items.push(item(hook.name, 'hook', hook.declaration, hook.doc, { insertText: hook.declaration + ' {\n\t$0\n}', sortText: '0' }));
			}
		});
	}
	return items;
};

/** Completion at @p offset: {items, prefixStart} or null where nothing is offered (comments, strings) */
Model.prototype.completions = function (offset) {
	if (analysis.isInCommentOrString(this.text, this.scan.blanked, offset)) {
		return null;
	}
	var lineStart = this.text.lastIndexOf('\n', offset - 1) + 1;
	var lineBefore = this.text.substring(lineStart, offset);
	if (/^\s*#\s*\w*$/.test(lineBefore)) {
		return { prefixStart: offset - (/\w*$/.exec(lineBefore)[0].length), items: language.DIRECTIVES.map(function (d) {
			return item(d.name, 'keyword', '#' + d.name, d.doc, { insertText: d.insert });
		}) };
	}
	if (/^\s*#\s*pragma\s+\w*$/.test(lineBefore)) {
		return { prefixStart: offset - (/\w*$/.exec(lineBefore)[0].length), items: language.PRAGMAS.map(function (p) {
			return item(p.name, 'keyword', '#pragma ' + p.name, p.doc, { insertText: p.insert || p.name });
		}) };
	}
	if (/^\s*#\s*if\s+\w*$/.test(lineBefore)) {
		return { prefixStart: offset - (/\w*$/.exec(lineBefore)[0].length), items: Object.keys(language.DEFINED_SYMBOLS).map(function (s) {
			return item(s, 'constant', language.DEFINED_SYMBOLS[s]);
		}) };
	}
	if (/^\s*#/.test(lineBefore)) {
		return null;
	}

	var chain = analysis.chainBefore(this.text, offset);
	if (chain.operator === '.') {
		var type = this.resolveChain(chain.parts, offset);
		return { prefixStart: chain.prefixStart, items: (type !== null ? this.memberItems(type) : []) };
	}
	if (chain.operator === '::') {
		var last = chain.parts[chain.parts.length - 1];
		return { prefixStart: chain.prefixStart, items: (last ? this.scopeItems(last.name) : []) };
	}
	return { prefixStart: chain.prefixStart, items: this.scopeNames(offset) };
};

/** Hover at @p offset: {declarations: [string], doc, start, end} or null */
Model.prototype.hover = function (offset) {
	var word = analysis.wordAt(this.text, offset);
	if (word === null || analysis.isInCommentOrString(this.text, this.scan.blanked, word.end)) {
		return null;
	}
	var lineStart = this.text.lastIndexOf('\n', word.start - 1) + 1;
	var lineBefore = this.text.substring(lineStart, word.start);
	if (/^\s*#\s*$/.test(lineBefore)) {
		var directive = language.DIRECTIVES.filter(function (d) { return d.name === word.word; })[0];
		return (directive ? { declarations: ['#' + directive.name], doc: directive.doc, start: word.start, end: word.end } : null);
	}
	if (/^\s*#\s*if\s+$/.test(lineBefore) && language.DEFINED_SYMBOLS[word.word]) {
		return { declarations: ['#if ' + word.word], doc: language.DEFINED_SYMBOLS[word.word], start: word.start, end: word.end };
	}
	if (word.word === 'f' && this.text.charAt(word.end) === '"') {
		return { declarations: [], doc: language.LANGUAGE_EXTENSIONS.formatString, start: word.start, end: word.end + 1 };
	}
	if (word.word === 'mixin') {
		return { declarations: [], doc: language.LANGUAGE_EXTENSIONS.mixin, start: word.start, end: word.end };
	}

	var resolved = this.resolveAt(word);
	if (resolved === null) {
		if (language.isPrimitiveType(word.word)) {
			return { declarations: [word.word], doc: language.PRIMITIVE_TYPES[word.word], start: word.start, end: word.end };
		}
		return null;
	}
	return describe(resolved, word);
};

/** What the word at a place refers to, considering `.` and `::` before it and `(` after it */
Model.prototype.resolveAt = function (word) {
	var chain = analysis.chainBefore(this.text, word.end);
	var after = this.text.substring(word.end).match(/^\s*(\()?/);
	var isCall = !!(after && after[1]);
	if (chain.operator === '.') {
		var owner = this.resolveChain(chain.parts, word.start);
		return (owner !== null ? this.findMember(owner, word.word, isCall) : null);
	}
	if (chain.operator === '::') {
		var last = chain.parts[chain.parts.length - 1];
		if (!last) {
			return this.resolveName(word.word, word.start, isCall);
		}
		return this.resolveName(last.name + '::' + word.word, word.start, isCall);
	}
	return this.resolveName(word.word, word.start, isCall);
};

function describe(resolved, word) {
	var declarations = [];
	var doc = null;
	if (resolved.symbol) {
		var s = resolved.symbol;
		declarations.push(s.kind === 'function' || s.kind === 'method' ? functionLabel(s) : (s.declaration || s.name));
		if (resolved.owner) {
			doc = 'Member of `' + resolved.owner + '`';
		} else if (s.kind === 'local' || s.kind === 'parameter') {
			doc = (s.kind === 'local' ? 'Local variable' : 'Parameter') + (resolved.type !== s.type ? ' of type `' + resolved.type + '`' : '');
		}
	} else if (resolved.api) {
		var a = resolved.api;
		if (resolved.overloads) {
			resolved.overloads.forEach(function (o) { declarations.push(functionLabel(o)); });
			doc = resolved.overloads[0].doc || null;
		} else if (resolved.kind === 'type') {
			declarations.push(a.kind + ' ' + apiModule.qualified(a) + (a.subTypes && a.subTypes.length !== 0 ? '<' + a.subTypes.join(', ') + '>' : '') +
				(a.base ? ' : ' + a.base : ''));
			doc = a.doc;
		} else if (resolved.kind === 'enumValue') {
			declarations.push(apiModule.qualified(a.enumType) + ' ' + a.name + ' = ' + a.value);
			doc = a.enumType.doc;
		} else {
			declarations.push((a.readOnly ? 'const ' : '') + (a.type || '?') + ' ' + (a.namespace ? a.namespace + '::' : '') + a.name);
			doc = a.doc;
		}
	} else {
		declarations.push(resolved.type);
	}
	return { declarations: declarations, doc: doc, start: word.start, end: word.end };
}

/** Signature help at @p offset: {signatures: [{label, params: [string], doc}], active, argument} or null */
Model.prototype.signatures = function (offset) {
	var call = analysis.callAt(this.scan.blanked, offset);
	if (call === null) {
		return null;
	}
	var chain = analysis.chainBefore(this.text, call.open);
	var name = chain.prefix;
	if (name.length === 0) {
		return null;
	}
	var candidates = [];
	var addSymbol = function (s) {
		candidates.push({ label: functionLabel(s), params: paramLabels(s), doc: null });
	};
	var addApi = function (f) {
		candidates.push({ label: functionLabel(f), params: paramLabels(f), doc: f.doc || null });
	};

	if (chain.operator === '.') {
		var owner = this.resolveChain(chain.parts, call.open);
		if (owner === null) {
			return null;
		}
		var classRef = this.findClass(owner);
		if (classRef !== null) {
			this.classMembers(classRef).forEach(function (m) {
				if (m.symbol && m.symbol.kind === 'method' && m.symbol.name === name) {
					addSymbol(m.symbol);
				} else if (m.api && m.kind === 'method' && m.api.name === name) {
					m.api.overloads.forEach(addApi);
				}
			});
		} else if (this.api) {
			this.api.findMethods(owner, name).forEach(addApi);
		}
		this.mixinsFor(owner).forEach(function (mixin) {
			if (mixin.symbol.name === name) {
				// The object the mixin is called on isn't an argument
				candidates.push({ label: functionLabel(mixin.symbol), params: paramLabels(mixin.symbol).slice(1), doc: language.LANGUAGE_EXTENSIONS.mixin });
			}
		});
	} else {
		var qualifiedName = (chain.operator === '::' && chain.parts.length !== 0 ? chain.parts[chain.parts.length - 1].name + '::' + name : name);
		var classScope = this.enclosing(call.open, ['class']);
		if (classScope !== null) {
			this.classMembers({ symbol: classScope.symbol, index: classScope.index, document: this.documents[0] }).forEach(function (m) {
				if (m.symbol && m.symbol.kind === 'method' && m.symbol.name === name) {
					addSymbol(m.symbol);
				}
			});
		}
		this.findGlobal(qualifiedName, ['function']).forEach(function (g) { addSymbol(g.symbol); });
		var constructed = this.findClass(name);
		if (constructed !== null) {
			this.classMembers(constructed).forEach(function (m) {
				if (m.symbol && m.symbol.kind === 'method' && m.symbol.name === name) {
					addSymbol(m.symbol);
				}
			});
		}
		if (this.api) {
			this.api.findFunctions(qualifiedName).forEach(addApi);
			var type = this.api.findType(name);
			if (type) {
				type.constructors.forEach(function (c) {
					var copy = Object.assign({}, c, { declaration: name + '(' + paramLabels(c).join(', ') + ')' });
					addApi(copy);
				});
			}
		}
	}
	if (candidates.length === 0) {
		return null;
	}
	var active = 0;
	for (var i = 0; i < candidates.length; i++) {
		if (candidates[i].params.length > call.argument) {
			active = i;
			break;
		}
	}
	return { signatures: candidates, active: active, argument: call.argument };
};

/** The declaration of what the word at @p offset refers to: {path (null for this document), start, end} or null */
Model.prototype.definition = function (offset) {
	var word = analysis.wordAt(this.text, offset);
	if (word === null) {
		return null;
	}
	var resolved = this.resolveAt(word);
	if (resolved === null || !resolved.symbol || resolved.symbol.start < 0) {
		return null;
	}
	var document = resolved.document || this.documents[0];
	return { path: document.path, start: resolved.symbol.start, end: resolved.symbol.end };
};

var SEMANTIC_TYPES = ['namespace', 'class', 'interface', 'enum', 'type', 'function', 'method', 'property', 'enumMember', 'variable'];
var SEMANTIC_MODIFIERS = ['readonly', 'defaultLibrary', 'declaration'];

/**
 * Semantic tokens of the names the grammar can't tell apart: types, functions, enum values and namespaces of the API
 * and of the documents, members after `.`. Returns [{start, end, type, modifiers: []}] in the order of the text.
 */
Model.prototype.semanticTokens = function () {
	var tokens = analysis.tokenize(this.scan.blanked);
	var out = [];
	var kinds = {};
	this.globalSymbols().forEach(function (g) {
		var s = g.symbol;
		if (s.kind === 'class' || s.kind === 'interface' || s.kind === 'enum' || s.kind === 'namespace') {
			kinds[s.name] = s.kind;
		} else if (s.kind === 'funcdef') {
			kinds[s.name] = 'type';
		} else if (s.kind === 'function' && !kinds[s.name]) {
			kinds[s.name] = 'function';
		}
	});
	var symbolStarts = {};
	this.scan.symbols.forEach(function (s) {
		symbolStarts[s.start] = true;
	});
	var apiIndex = this.api;
	var apiKind = function (type) {
		return (type.kind === 'enum' ? 'enum' : type.kind === 'interface' ? 'interface' : type.kind === 'funcdef' || type.kind === 'typedef' ? 'type' : 'class');
	};
	for (var i = 0; i < tokens.length; i++) {
		var t = tokens[i];
		if (t.type !== 'id' || language.isKeyword(t.value) || language.isPrimitiveType(t.value)) {
			continue;
		}
		var prev = (i > 0 ? tokens[i - 1] : null);
		var next = (i + 1 < tokens.length ? tokens[i + 1] : null);
		var isCall = (next !== null && next.value === '(');
		var modifiers = (symbolStarts[t.start] ? ['declaration'] : []);
		var type = null;
		if (next !== null && next.value === '::') {
			if (kinds[t.value] === 'enum' || (apiIndex && apiIndex.findType(t.value) && apiIndex.findType(t.value).kind === 'enum')) {
				type = 'enum';
			} else if (kinds[t.value] === 'namespace' || (apiIndex && apiIndex.namespaces[t.value])) {
				type = 'namespace';
			}
		} else if (prev !== null && prev.value === '.') {
			type = (isCall ? 'method' : 'property');
		} else if (prev !== null && prev.value === '::') {
			if (isCall) {
				type = 'function';
			} else if (apiIndex && apiIndex.findType(t.value)) {
				type = apiKind(apiIndex.findType(t.value));
			} else {
				type = 'enumMember';
			}
		} else if (kinds[t.value] && (kinds[t.value] !== 'function' || isCall || modifiers.length !== 0)) {
			type = kinds[t.value];
		} else if (apiIndex) {
			var apiType = apiIndex.types[t.value];
			if (apiType) {
				type = apiKind(apiType);
				modifiers.push('defaultLibrary');
			} else if (isCall && apiIndex.findFunctions(t.value).length !== 0) {
				type = 'function';
				modifiers.push('defaultLibrary');
			} else if (apiIndex.variables[t.value]) {
				type = 'variable';
				modifiers.push('defaultLibrary');
				if (apiIndex.variables[t.value].readOnly) {
					modifiers.push('readonly');
				}
			} else if (/^[A-Z][A-Z0-9_]*$/.test(t.value) && apiIndex.findEnumValue(t.value)) {
				type = 'enumMember';
				modifiers.push('defaultLibrary');
			}
		}
		if (type !== null) {
			out.push({ start: t.start, end: t.end, type: type, modifiers: modifiers });
		}
	}
	return out;
};

module.exports = {
	SEMANTIC_TYPES: SEMANTIC_TYPES,
	SEMANTIC_MODIFIERS: SEMANTIC_MODIFIERS,
	Model: Model,
	functionLabel: functionLabel,
	paramLabels: paramLabels
};
