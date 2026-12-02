// Generates api/api.json, the API the extension knows without the game, from what the game registers and from the
// documentation in its sources:
//
//     node tools/generate-api.js --game <path to the Jazz2 executable>
//     node tools/generate-api.js --dump <file written by Jazz2 /script-api>
//
// The game writes the API of both contexts with `/script-api <file>` (see LevelScriptLoader::WriteScriptApi()). The
// docs are the Doxygen comments above the Register* calls in Sources/Jazz2/Scripting, or the comment of the C++ symbol
// they bind in a header - the same sources the scripting reference is generated from. The hooks of JJ2+ come from
// Docs/Scripting/*.as. Options: --sources <dir>, --docs <dir>, --out <file>.

'use strict';

var childProcess = require('child_process');
var fs = require('fs');
var os = require('os');
var path = require('path');

var analysis = require('../src/analysis.js');

var root = path.join(__dirname, '..');
var options = {
	game: null,
	dump: null,
	sources: path.join(root, '..', '..', 'Jazz2', 'Scripting'),
	docs: path.join(root, '..', '..', '..', 'Docs', 'Scripting'),
	out: path.join(root, 'api', 'api.json')
};
for (var a = 2; a < process.argv.length; a++) {
	var key = process.argv[a].replace(/^--/, '');
	if (Object.prototype.hasOwnProperty.call(options, key) && a + 1 < process.argv.length) {
		options[key] = process.argv[++a];
	}
}

function fail(message) {
	console.error(message);
	process.exit(1);
}

// ------------------------------------------------------------------ the API from the game

function loadDump() {
	if (options.dump !== null) {
		return JSON.parse(fs.readFileSync(options.dump, 'utf8'));
	}
	if (options.game === null) {
		fail('Pass --game <Jazz2 executable> or --dump <file>, see the header of this file');
	}
	var temp = path.join(os.tmpdir(), 'jazz2-script-api-' + process.pid + '.json');
	var result = childProcess.spawnSync(options.game, ['/script-api', temp], { cwd: path.dirname(options.game), timeout: 60000, windowsHide: true });
	if (!fs.existsSync(temp)) {
		fail('The game didn\'t write the API (exit code ' + result.status + ')' + (result.error ? ': ' + result.error.message : ''));
	}
	var data = JSON.parse(fs.readFileSync(temp, 'utf8'));
	fs.unlinkSync(temp);
	return data;
}

// ------------------------------------------------------------------ docs

/** Doxygen comment to Markdown, the commands the scripting reference uses */
function docToMarkdown(raw) {
	var lines = raw.split(/\r?\n/).map(function (line) {
		return line.replace(/^\s*\*?\s?/, '').replace(/\s+$/, '');
	});
	var paragraphs = [];
	var params = [];
	var notes = [];
	var current = null;
	var flush = function () {
		current = null;
	};
	for (var i = 0; i < lines.length; i++) {
		var line = lines[i].replace(/^\t+/, '');
		var tag = /^@(\w+)\s*(.*)$/.exec(line);
		if (line.length === 0) {
			flush();
			continue;
		}
		if (tag) {
			var name = tag[1];
			var rest = tag[2];
			if (name === 'brief') {
				current = { text: rest };
				paragraphs.push(current);
			} else if (name === 'param') {
				var param = /^(\S+)\s*(.*)$/.exec(rest);
				current = { text: '`' + (param ? param[1] : rest) + '`' + (param && param[2] ? ' - ' + param[2] : '') };
				params.push(current);
			} else if (name === 'return' || name === 'returns') {
				current = { text: 'Returns ' + rest.charAt(0).toLowerCase() + rest.substring(1) };
				notes.push(current);
			} else if (name === 'note' || name === 'warning') {
				current = { text: '**' + (name === 'note' ? 'Note' : 'Warning') + ':** ' + rest };
				notes.push(current);
			} else if (name === 'deprecated') {
				current = { text: '**Deprecated** ' + (rest || 'Kept for compatibility.') };
				notes.push(current);
			} else if (name === 'partialsupport') {
				current = { text: '**Partially supported** ' + rest };
				notes.push(current);
			} else if (name === 'see') {
				current = { text: 'See ' + rest };
				notes.push(current);
			} else {
				// @callback, @api and the like say nothing to a reader of a hover
				flush();
			}
			continue;
		}
		if (/^[-*] /.test(line) || current === null) {
			current = { text: line };
			paragraphs.push(current);
		} else {
			current.text += ' ' + line.trim();
		}
	}
	var text = paragraphs.map(function (p) { return p.text; }).join('\n\n');
	if (params.length !== 0) {
		text += '\n\n' + params.map(function (p) { return '- ' + p.text; }).join('\n');
	}
	if (notes.length !== 0) {
		text += '\n\n' + notes.map(function (p) { return p.text; }).join('\n\n');
	}
	return text
		.replace(/@ref\s+([\w:]+(?:\(\))?)/g, '`$1`')
		.replace(/@cpp\s+([\s\S]*?)\s*@ce/g, '`$1`')
		.replace(/@p\s+(\w+)/g, '`$1`')
		.replace(/<b>([\s\S]*?)<\/b>/g, '**$1**')
		.replace(/<em>([\s\S]*?)<\/em>/g, '*$1*')
		.replace(/ --- /g, ' - ')
		.trim();
}

/** Types of parameters without names, defaults, modifiers and namespaces, e.g. `string,int64` */
function normalizeParams(params) {
	return params.map(function (p) {
		var t = p.replace(/=[\s\S]*$/, '').trim();
		var named = /^([\s\S]*[\w@&>\]?])\s+([A-Za-z_]\w*)$/.exec(t);
		if (named && ['in', 'out', 'inout', 'const'].indexOf(named[2]) < 0 && /\S/.test(named[1]) && !/&$/.test(named[1] + '')) {
			t = named[1];
		}
		return t.replace(/\bconst\b/g, '').replace(/&\s*(in|out|inout)?/g, '').replace(/@/g, '').replace(/\b\w+::/g, '').replace(/\s+/g, '');
	}).join(',');
}

function splitTopLevel(text) {
	var parts = [];
	var depth = 0;
	var from = 0;
	for (var i = 0; i < text.length; i++) {
		var c = text.charAt(i);
		if (c === '(' || c === '<' || c === '[') {
			depth++;
		} else if (c === ')' || c === '>' || c === ']') {
			depth--;
		} else if (c === ',' && depth === 0) {
			parts.push(text.substring(from, i));
			from = i + 1;
		}
	}
	if (text.substring(from).trim().length !== 0) {
		parts.push(text.substring(from));
	}
	return parts;
}

/** Name and normalized parameters of a declaration, e.g. `void f(int a, const string &in b = "")` */
function parseFunctionDecl(decl) {
	var match = /([A-Za-z_]\w*)\s*\(/.exec(decl);
	if (!match) {
		return null;
	}
	var open = match.index + match[0].length - 1;
	var depth = 0;
	var close = -1;
	for (var i = open; i < decl.length; i++) {
		if (decl.charAt(i) === '(') {
			depth++;
		} else if (decl.charAt(i) === ')') {
			depth--;
			if (depth === 0) {
				close = i;
				break;
			}
		}
	}
	var inner = (close > open ? decl.substring(open + 1, close) : '');
	var params = (/^\s*(void)?\s*$/.test(inner) ? [] : splitTopLevel(inner));
	return { name: match[1], params: normalizeParams(params) };
}

function variableName(decl) {
	var match = /([A-Za-z_]\w*)\s*(\[\s*\d*\s*\])?\s*$/.exec(decl.replace(/=.*$/, '').trim());
	return (match ? match[1] : null);
}

function typeKey(name) {
	return String(name).replace(/<.*$/, '').trim();
}

/** Comments of the C++ symbols declared in headers, `Class::member` and `member` */
function readHeaderDocs(files) {
	var docs = {};
	files.forEach(function (file) {
		var text = fs.readFileSync(file, 'utf8');
		var blanked = analysis.blankCommentsAndStrings(text);
		// Classes and structs by the range of their bodies
		var classes = [];
		var pattern = /\b(class|struct)\s+(?:DEATH_\w+\s+)?(\w+)\b[^;{()]*\{/g;
		var m;
		while ((m = pattern.exec(blanked)) !== null) {
			var open = m.index + m[0].length - 1;
			var depth = 0;
			var close = blanked.length;
			for (var i = open; i < blanked.length; i++) {
				if (blanked.charAt(i) === '{') {
					depth++;
				} else if (blanked.charAt(i) === '}') {
					depth--;
					if (depth === 0) {
						close = i;
						break;
					}
				}
			}
			classes.push({ name: m[2], start: open, end: close });
		}
		var docPattern = /\/\*\*([\s\S]*?)\*\//g;
		while ((m = docPattern.exec(text)) !== null) {
			var after = text.substring(m.index + m[0].length);
			var declaration = /^\s*([^;{]*)/.exec(after)[1];
			var name = null;
			var call = /(?:operator\s*\S+|[A-Za-z_~]\w*)\s*\(/.exec(declaration);
			var type = /^\s*(?:template\s*<[^>]*>\s*)?(?:class|struct|enum(?:\s+class)?)\s+(?:DEATH_\w+\s+)?(\w+)/.exec(declaration);
			if (type) {
				name = type[1];
			} else if (call) {
				name = call[0].replace(/\s*\($/, '');
			} else {
				name = variableName(declaration.replace(/\s*=.*$/, ''));
			}
			if (!name) {
				continue;
			}
			var owner = null;
			for (var c = 0; c < classes.length; c++) {
				if (m.index > classes[c].start && m.index < classes[c].end && (owner === null || classes[c].start > owner.start)) {
					owner = classes[c];
				}
			}
			var markdown = docToMarkdown(m[1]);
			if (owner !== null) {
				docs[owner.name + '::' + name] = docs[owner.name + '::' + name] || markdown;
			}
			docs[name] = docs[name] || markdown;
		}
	});
	return docs;
}

/** Docs of the registrations, by keys mergeDocs() looks up */
function readRegistrationDocs(files, headerDocs) {
	var docs = {};
	files.forEach(function (file) {
		var text = fs.readFileSync(file, 'utf8');
		var namespaces = [];
		var nsPattern = /SetDefaultNamespace\(\s*"([^"]*)"\s*\)/g;
		var m;
		while ((m = nsPattern.exec(text)) !== null) {
			namespaces.push({ at: m.index, name: m[1] });
		}
		var namespaceAt = function (offset) {
			var name = '';
			for (var i = 0; i < namespaces.length && namespaces[i].at < offset; i++) {
				name = namespaces[i].name;
			}
			return name;
		};
		var callPattern = /\b(RegisterGlobalFunction|RegisterObjectMethod|RegisterObjectProperty|RegisterGlobalProperty|RegisterObjectType|RegisterInterface|RegisterEnum|RegisterEnumValue|RegisterFuncdef|RegisterObjectBehaviour)\s*\(/g;
		while ((m = callPattern.exec(text)) !== null) {
			// The arguments up to the end of the statement
			var end = text.indexOf(';', m.index);
			var call = text.substring(m.index, end < 0 ? text.length : end);
			var literals = [];
			var literalPattern = /"((?:[^"\\]|\\.)*)"/g;
			var l;
			while ((l = literalPattern.exec(call)) !== null) {
				literals.push(l[1].replace(/\\"/g, '"'));
			}
			// Adjacent literals with macros between them make one argument, skip those
			if (literals.length === 0) {
				continue;
			}
			var before = text.substring(0, m.index);
			var docMatch = /\/\*\*((?:(?!\*\/)[\s\S])*)\*\/\s*(?:r\s*=\s*)?(?:\w+\s*(?:->|\.)\s*)?$/.exec(before);
			var doc = (docMatch ? docToMarkdown(docMatch[1]) : null);
			if (doc === null) {
				var bound = /as(?:OFFSET|METHOD|METHODPR)\s*\(\s*([\w:]+)\s*,\s*(\w+)/.exec(call);
				var func = /as(?:FUNCTION|FUNCTIONPR)\s*\(\s*([\w:]+)/.exec(call);
				if (bound) {
					doc = headerDocs[bound[1].split('::').pop() + '::' + bound[2]] || headerDocs[bound[2]] || null;
				} else if (func) {
					var parts = func[1].split('::');
					doc = headerDocs[parts.slice(-2).join('::')] || headerDocs[parts.pop()] || null;
				}
			}
			if (doc === null || doc.length === 0) {
				continue;
			}
			var ns = namespaceAt(m.index);
			var kind = m[1];
			var parsed;
			if (kind === 'RegisterGlobalFunction') {
				parsed = parseFunctionDecl(literals[0]);
				if (parsed) {
					docs['f|' + ns + '|' + parsed.name + '(' + parsed.params + ')'] = doc;
					docs['f|' + ns + '|' + parsed.name] = docs['f|' + ns + '|' + parsed.name] || doc;
				}
			} else if (kind === 'RegisterObjectMethod' && literals.length >= 2) {
				parsed = parseFunctionDecl(literals[1]);
				if (parsed) {
					docs['m|' + typeKey(literals[0]) + '|' + parsed.name + '(' + parsed.params + ')'] = doc;
					docs['m|' + typeKey(literals[0]) + '|' + parsed.name] = docs['m|' + typeKey(literals[0]) + '|' + parsed.name] || doc;
				}
			} else if (kind === 'RegisterObjectBehaviour' && literals.length >= 2) {
				parsed = parseFunctionDecl(literals[literals.length - 1]);
				if (parsed) {
					docs['c|' + typeKey(literals[0]) + '|' + parsed.params] = doc;
				}
			} else if (kind === 'RegisterObjectProperty' && literals.length >= 2) {
				docs['p|' + typeKey(literals[0]) + '|' + variableName(literals[1])] = doc;
			} else if (kind === 'RegisterGlobalProperty') {
				docs['v|' + ns + '|' + variableName(literals[0])] = doc;
			} else if (kind === 'RegisterEnumValue' && literals.length >= 2) {
				docs['e|' + ns + '|' + literals[0] + '|' + literals[1]] = doc;
			} else if (kind === 'RegisterFuncdef') {
				parsed = parseFunctionDecl(literals[0]);
				if (parsed) {
					docs['t|' + ns + '|' + parsed.name] = doc;
				}
			} else {
				docs['t|' + ns + '|' + typeKey(literals[0])] = doc;
			}
		}
	});
	return docs;
}

/** Hooks of JJ2+, the declarations marked with @callback in the documentation pages */
function readHooks(files) {
	var hooks = [];
	files.forEach(function (file) {
		var text = fs.readFileSync(file, 'utf8');
		// The declaration right after the comment, never across another comment
		var pattern = /\/\*\*([\s\S]*?)\*\/\s*([^;{\/*]+?)\s*;/g;
		var m;
		while ((m = pattern.exec(text)) !== null) {
			if (!/@callback\b/.test(m[1])) {
				continue;
			}
			var declaration = m[2].replace(/\s+/g, ' ').trim();
			var name = /(\w+)\s*\(/.exec(declaration);
			if (name) {
				hooks.push({ name: name[1], declaration: declaration, doc: docToMarkdown(m[1]) });
			}
		}
	});
	return hooks;
}

function mergeDocs(context, docs, headerDocs) {
	var functionKey = function (prefix, owner, func) {
		var params = normalizeParams((func.params || []).map(function (p) { return p.type; }));
		return docs[prefix + '|' + owner + '|' + func.name + '(' + params + ')'] || docs[prefix + '|' + owner + '|' + func.name] || null;
	};
	var count = 0;
	var set = function (entry, doc) {
		if (doc) {
			entry.doc = doc;
			count++;
		}
	};
	(context.types || []).forEach(function (type) {
		set(type, docs['t|' + (type.namespace || '') + '|' + type.name] || docs['t||' + type.name] || (type.script ? null : headerDocs[type.name]));
		(type.properties || []).forEach(function (p) {
			set(p, docs['p|' + type.name + '|' + p.name]);
		});
		(type.methods || []).forEach(function (method) {
			set(method, functionKey('m', type.name, method));
		});
		(type.constructors || []).forEach(function (c) {
			set(c, docs['c|' + type.name + '|' + normalizeParams((c.params || []).map(function (p) { return p.type; }))]);
		});
		(type.values || []).forEach(function (v) {
			set(v, docs['e|' + (type.namespace || '') + '|' + type.name + '|' + v.name]);
		});
	});
	(context.functions || []).forEach(function (func) {
		set(func, functionKey('f', func.namespace || '', func));
	});
	(context.variables || []).forEach(function (variable) {
		set(variable, docs['v|' + (variable.namespace || '') + '|' + variable.name]);
	});
	return count;
}

function listFiles(dir, pattern) {
	var out = [];
	if (!fs.existsSync(dir)) {
		return out;
	}
	fs.readdirSync(dir).forEach(function (name) {
		var full = path.join(dir, name);
		if (fs.statSync(full).isDirectory()) {
			out = out.concat(listFiles(full, pattern));
		} else if (pattern.test(name)) {
			out.push(full);
		}
	});
	return out;
}

/** The API as JSON with one entry per line, of a type one member per line, so a regeneration diffs by entry */
function formatApi(data) {
	var TYPE_LISTS = ['properties', 'methods', 'constructors', 'values', 'funcdefs'];
	var line = function (value) {
		return JSON.stringify(value);
	};
	var block = function (open, close, items, indent) {
		if (items.length === 0) {
			return open + close;
		}
		return open + '\n' + items.map(function (item) { return indent + '\t' + item; }).join(',\n') + '\n' + indent + close;
	};
	var object = function (value, indent, write) {
		return block('{', '}', Object.keys(value).map(function (key) {
			return JSON.stringify(key) + ': ' + write(key, value[key], indent + '\t');
		}), indent);
	};
	var list = function (items, indent, write) {
		return block('[', ']', items.map(function (item) { return write(item, indent + '\t'); }), indent);
	};
	var type = function (value, indent) {
		return object(value, indent, function (key, member, inner) {
			return (TYPE_LISTS.indexOf(key) >= 0 && Array.isArray(member) ? list(member, inner, line) : line(member));
		});
	};
	var context = function (value, indent) {
		return object(value, indent, function (key, entries, inner) {
			return (Array.isArray(entries) ? list(entries, inner, key === 'types' ? type : line) : line(entries));
		});
	};
	return object(data, '', function (key, value, inner) {
		return (key === 'contexts' ? object(value, inner, function (name, ctx, ctxIndent) { return context(ctx, ctxIndent); }) : line(value));
	}) + '\n';
}

// ------------------------------------------------------------------ main

function main() {
	var data = loadDump();
	var headerDocs = readHeaderDocs(listFiles(options.sources, /\.h$/));
	var docs = readRegistrationDocs(listFiles(options.sources, /\.cpp$/), headerDocs);
	var hooks = readHooks(listFiles(options.docs, /\.as$/));
	var report = [];
	Object.keys(data.contexts).forEach(function (name) {
		var count = mergeDocs(data.contexts[name], docs, headerDocs);
		if (name === 'legacy') {
			data.contexts[name].hooks = hooks;
		}
		report.push(name + ': ' + count + ' documented entries');
	});
	fs.mkdirSync(path.dirname(options.out), { recursive: true });
	fs.writeFileSync(options.out, formatApi(data));
	console.log('Written ' + options.out + ' (' + report.join(', ') + ', ' + hooks.length + ' hooks)');
}

if (require.main === module) {
	main();
}

module.exports = { docToMarkdown: docToMarkdown, normalizeParams: normalizeParams, parseFunctionDecl: parseFunctionDecl, formatApi: formatApi };
