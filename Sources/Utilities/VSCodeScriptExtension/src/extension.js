'use strict';

/**
 * Editor integration for the level scripts of Jazz² Resurrection: completion, hovers, signature help, definitions,
 * the outline, #include links, semantic highlighting of the API, and diagnostics from the compiler of the game.
 *
 * The knowledge lives in language.js, api.js and model.js, the text analysis in analysis.js, running the game in
 * tool.js, when scripts are checked in validator.js - this file only adapts them to the `vscode` API.
 */

var vscode = require('vscode');
var fs = require('fs');
var path = require('path');

var analysis = require('./analysis.js');
var apiModule = require('./api.js');
var debug = require('./debug.js');
var language = require('./language.js');
var modelModule = require('./model.js');
var tool = require('./tool.js');
var validatorModule = require('./validator.js');

var LANGUAGE_ID = 'jazz2-angelscript';
var CONFIG_SECTION = 'jazz2Script';
var DIAGNOSTIC_SOURCE = 'Jazz² Resurrection';
var TOOLS_KEY = 'gameTools';

var extensionContext = null;
var output = null;
var diagnostics = null;
var statusItem = null;
var validator = null;
var bundledApi = null;
var indexes = {};
var documentCache = new Map();
var includeCache = new Map();

// ------------------------------------------------------------------ helpers

function configuration() {
	return vscode.workspace.getConfiguration(CONFIG_SECTION);
}

function workspaceRoots() {
	return (vscode.workspace.workspaceFolders || []).filter(function (folder) {
		return folder.uri.scheme === 'file';
	}).map(function (folder) {
		return folder.uri.fsPath;
	});
}

function isScriptDocument(document) {
	return document !== undefined && document !== null && document.languageId === LANGUAGE_ID;
}

function documentPath(document) {
	return (document.uri.scheme === 'file' ? document.uri.fsPath : null);
}

function resolveGame(document) {
	return tool.locate(configuration().get('gamePath', ''), workspaceRoots(), document ? documentPath(document) : null);
}

function activeDocument() {
	var editor = vscode.window.activeTextEditor;
	return (editor ? editor.document : null);
}

function openDocumentOf(file) {
	return vscode.workspace.textDocuments.filter(function (d) {
		return d.uri.scheme === 'file' && !d.isClosed && tool.samePath(d.uri.fsPath, file);
	})[0] || null;
}

function markdown(text) {
	var value = new vscode.MarkdownString(text || '');
	value.isTrusted = false;
	return value;
}

function log(message) {
	if (output !== null) {
		output.appendLine('[' + new Date().toLocaleTimeString() + '] ' + message);
	}
}

// ------------------------------------------------------------------ the tools of the game

function gameStamp(gamePath) {
	try {
		return fs.statSync(gamePath).mtimeMs;
	} catch (e) {
		return null;
	}
}

/** What's known about /script-check and /script-api of this build of the game, or null */
function knownTools(gamePath) {
	var entry = extensionContext.globalState.get(TOOLS_KEY, {})[gamePath];
	return (entry && entry.stamp === gameStamp(gamePath) ? entry : null);
}

function rememberTools(gamePath, supported, reason) {
	var known = Object.assign({}, extensionContext.globalState.get(TOOLS_KEY, {}));
	known[gamePath] = { stamp: gameStamp(gamePath), supported: supported, reason: reason };
	extensionContext.globalState.update(TOOLS_KEY, known);
	if (!supported) {
		log(gamePath + ' can\'t check scripts: ' + reason);
		vscode.window.showWarningMessage('Jazz² Resurrection at ' + gamePath + ' can\'t check scripts or tell their API: ' + reason + '. Set jazz2Script.gamePath to a newer build.');
	}
}

function forgetTools(gamePath) {
	var known = Object.assign({}, extensionContext.globalState.get(TOOLS_KEY, {}));
	delete known[gamePath];
	extensionContext.globalState.update(TOOLS_KEY, known);
}

/** Whether the game has /script-check and /script-api, probed once per build - one without them starts the game */
function gameHasTools(gamePath) {
	var known = knownTools(gamePath);
	if (known !== null) {
		return known.supported;
	}
	var probe = tool.probeTools(gamePath);
	rememberTools(gamePath, probe.supported, probe.reason);
	return probe.supported;
}

/** A run of the tools that timed out without a result, as a build without them does */
function toolsTimedOut(gamePath, error) {
	var known = knownTools(gamePath);
	if (known === null || known.supported) {
		rememberTools(gamePath, false, error);
		updateStatus(activeDocument());
	}
}

// ------------------------------------------------------------------ the API

function loadBundledApi() {
	try {
		bundledApi = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'api', 'api.json'), 'utf8'));
	} catch (e) {
		bundledApi = { contexts: {} };
		log('The bundled API can\'t be read: ' + e.message);
	}
	indexes = apiModule.createIndexes(bundledApi);
}

/**
 * The API of the game the user has, which can be newer than the bundled one, with the docs of the bundled one. It's
 * kept in the global storage by the modification time of the game, so it's asked for only once per build.
 */
function refreshApiFromGame(document, force) {
	if (!vscode.workspace.isTrusted || (!force && !configuration().get('api.fromGame', true))) {
		return Promise.resolve(false);
	}
	var game = resolveGame(document);
	if (game.path === null) {
		if (force) {
			vscode.window.showWarningMessage('Jazz² Resurrection wasn\'t found, the API can\'t be read from it. Set jazz2Script.gamePath.');
		}
		return Promise.resolve(false);
	}
	if (force) {
		forgetTools(game.path);
	}
	var stamp = gameStamp(game.path);
	if (stamp === null || !gameHasTools(game.path)) {
		return Promise.resolve(false);
	}
	var storage = extensionContext.globalStorageUri.fsPath;
	var cacheFile = path.join(storage, 'api-from-game.json');
	if (!force) {
		try {
			var cached = JSON.parse(fs.readFileSync(cacheFile, 'utf8'));
			if (cached.gamePath === game.path && cached.stamp === stamp) {
				indexes = apiModule.createIndexes(cached.api);
				documentCache.clear();
				return Promise.resolve(true);
			}
		} catch (e) {
			// not cached yet
		}
	}
	log('Reading the API from ' + game.path);
	return tool.dumpApi(game.path, configuration().get('timeout', 30000)).then(function (outcome) {
		if (outcome.result === null) {
			log('The API can\'t be read from the game: ' + outcome.error);
			if (outcome.timedOut) {
				toolsTimedOut(game.path, outcome.error);
			} else if (force) {
				vscode.window.showWarningMessage('The API can\'t be read from the game: ' + outcome.error);
			}
			return false;
		}
		var merged = apiModule.mergeDocs(outcome.result, bundledApi);
		indexes = apiModule.createIndexes(merged);
		documentCache.clear();
		try {
			fs.mkdirSync(storage, { recursive: true });
			fs.writeFileSync(cacheFile, JSON.stringify({ gamePath: game.path, stamp: stamp, api: merged }));
		} catch (e) {
			log('The API can\'t be cached: ' + e.message);
		}
		log('The API was read from the game');
		if (force) {
			vscode.window.showInformationMessage('The API of scripts was read from ' + game.path);
		}
		return true;
	});
}

// ------------------------------------------------------------------ documents

/** What changes with the text of an included file: the version of its open document and its modification time */
function stampOf(file) {
	var open = openDocumentOf(file);
	try {
		return (open !== null ? 'v' + open.version + '@' : '') + fs.statSync(file).mtimeMs;
	} catch (e) {
		return null;
	}
}

/** The scan of an included file, of its open document if there is one, cached by stampOf() */
function scanFile(file) {
	var stamp = stampOf(file);
	if (stamp === null) {
		return null;
	}
	var cached = includeCache.get(file);
	if (cached && cached.stamp === stamp) {
		return cached;
	}
	var open = openDocumentOf(file);
	var text = (open !== null ? open.getText() : fs.readFileSync(file, 'utf8'));
	var entry = { path: file, text: text, scan: analysis.scanDocument(text), stamp: stamp };
	includeCache.set(file, entry);
	return entry;
}

/** Where `#include "name"` of a script leads, next to the script first, as the game looks for it */
function resolveInclude(scriptPath, name) {
	if (!scriptPath) {
		return null;
	}
	var candidate = path.join(path.dirname(scriptPath), name);
	if (fs.existsSync(candidate)) {
		return candidate;
	}
	// The original game keeps its libraries in `Source`, the folder the game reads them from
	var directory = path.dirname(scriptPath);
	for (var up = 0; up < 6; up++) {
		var source = path.join(directory, 'Source', name);
		if (fs.existsSync(source)) {
			return source;
		}
		var parent = path.dirname(directory);
		if (parent === directory) {
			break;
		}
		directory = parent;
	}
	return null;
}

/** The includes of a script and theirs, each once */
function collectIncludes(scriptPath, scan, seen, out) {
	scan.includes.forEach(function (include) {
		var file = resolveInclude(scriptPath, include.path);
		if (file === null || seen.indexOf(file.toLowerCase()) >= 0) {
			return;
		}
		seen.push(file.toLowerCase());
		var entry = scanFile(file);
		if (entry !== null) {
			out.push(entry);
			collectIncludes(file, entry.scan, seen, out);
		}
	});
	return out;
}

/** The model of a document, cached by its version and the stamps of its includes */
function modelFor(document) {
	var key = document.uri.toString();
	var cached = documentCache.get(key);
	if (cached && cached.version === document.version && cached.includes.every(function (entry) { return stampOf(entry.path) === entry.stamp; })) {
		return cached.model;
	}
	var text = document.getText();
	var scan = analysis.scanDocument(text);
	var file = documentPath(document);
	var includes = (file !== null ? collectIncludes(file, scan, [file.toLowerCase()], []) : []);
	var model = new modelModule.Model(text, scan, indexes[scan.context] || null, includes);
	documentCache.set(key, { version: document.version, includes: includes, model: model });
	return model;
}

// ------------------------------------------------------------------ providers

var COMPLETION_KINDS = {
	'method': vscode.CompletionItemKind.Method,
	'mixin': vscode.CompletionItemKind.Method,
	'function': vscode.CompletionItemKind.Function,
	'hook': vscode.CompletionItemKind.Event,
	'property': vscode.CompletionItemKind.Property,
	'field': vscode.CompletionItemKind.Field,
	'variable': vscode.CompletionItemKind.Variable,
	'class': vscode.CompletionItemKind.Class,
	'interface': vscode.CompletionItemKind.Interface,
	'enum': vscode.CompletionItemKind.Enum,
	'enumMember': vscode.CompletionItemKind.EnumMember,
	'funcdef': vscode.CompletionItemKind.TypeParameter,
	'namespace': vscode.CompletionItemKind.Module,
	'type': vscode.CompletionItemKind.Keyword,
	'keyword': vscode.CompletionItemKind.Keyword,
	'constant': vscode.CompletionItemKind.Constant
};

function provideCompletionItems(document, position) {
	var model = modelFor(document);
	var result = model.completions(document.offsetAt(position));
	if (result === null) {
		return [];
	}
	var range = new vscode.Range(document.positionAt(result.prefixStart), position);
	return result.items.map(function (entry) {
		var completion = new vscode.CompletionItem(entry.label, COMPLETION_KINDS[entry.kind] || vscode.CompletionItemKind.Text);
		completion.range = range;
		if (entry.detail) {
			completion.detail = entry.detail + (entry.overloads > 1 ? '  (+' + (entry.overloads - 1) + ' overloads)' : '');
		}
		if (entry.doc) {
			completion.documentation = markdown(entry.doc);
		}
		if (entry.insertText) {
			completion.insertText = new vscode.SnippetString(entry.insertText);
		}
		if (entry.sortText) {
			completion.sortText = entry.sortText + entry.label;
		}
		return completion;
	});
}

function provideHover(document, position) {
	var hover = modelFor(document).hover(document.offsetAt(position));
	if (hover === null) {
		return null;
	}
	var contents = new vscode.MarkdownString();
	if (hover.declarations.length !== 0) {
		contents.appendCodeblock(hover.declarations.join('\n'), LANGUAGE_ID);
	}
	if (hover.doc) {
		contents.appendMarkdown(hover.doc);
	}
	return new vscode.Hover(contents, new vscode.Range(document.positionAt(hover.start), document.positionAt(hover.end)));
}

function provideSignatureHelp(document, position) {
	var result = modelFor(document).signatures(document.offsetAt(position));
	if (result === null) {
		return null;
	}
	var help = new vscode.SignatureHelp();
	help.signatures = result.signatures.map(function (s) {
		// The label made of the parameters, so each one is highlighted by its range in it
		var open = s.label.indexOf('(');
		var close = s.label.lastIndexOf(')');
		var label = (open >= 0 ? s.label.substring(0, open + 1) : s.label + '(');
		var ranges = s.params.map(function (p, i) {
			if (i > 0) {
				label += ', ';
			}
			var start = label.length;
			label += p;
			return [start, label.length];
		});
		label += ')' + (close >= 0 ? s.label.substring(close + 1) : '');
		var signature = new vscode.SignatureInformation(label, s.doc ? markdown(s.doc) : undefined);
		signature.parameters = ranges.map(function (range) {
			return new vscode.ParameterInformation(range);
		});
		return signature;
	});
	help.activeSignature = result.active;
	help.activeParameter = result.argument;
	return help;
}

function provideDefinition(document, position) {
	var found = modelFor(document).definition(document.offsetAt(position));
	if (found === null) {
		return null;
	}
	if (found.path === null) {
		return new vscode.Location(document.uri, new vscode.Range(document.positionAt(found.start), document.positionAt(found.end)));
	}
	var entry = includeCache.get(found.path);
	var start = offsetToPosition(entry ? entry.text : '', found.start);
	var end = offsetToPosition(entry ? entry.text : '', found.end);
	return new vscode.Location(vscode.Uri.file(found.path), new vscode.Range(start, end));
}

function offsetToPosition(text, offset) {
	var before = text.substring(0, offset);
	var line = before.split('\n').length - 1;
	return new vscode.Position(line, offset - (before.lastIndexOf('\n') + 1));
}

var SYMBOL_KINDS = {
	'namespace': vscode.SymbolKind.Namespace,
	'class': vscode.SymbolKind.Class,
	'interface': vscode.SymbolKind.Interface,
	'enum': vscode.SymbolKind.Enum,
	'enumValue': vscode.SymbolKind.EnumMember,
	'funcdef': vscode.SymbolKind.TypeParameter,
	'function': vscode.SymbolKind.Function,
	'method': vscode.SymbolKind.Method,
	'field': vscode.SymbolKind.Field,
	'property': vscode.SymbolKind.Property,
	'variable': vscode.SymbolKind.Variable
};

function provideDocumentSymbols(document) {
	var scan = modelFor(document).scan;
	var made = [];
	var roots = [];
	scan.symbols.forEach(function (s, index) {
		var kind = SYMBOL_KINDS[s.kind];
		if (kind === undefined) {
			return;
		}
		var nameRange = new vscode.Range(document.positionAt(s.start), document.positionAt(s.end));
		var fullRange = (s.bodyEnd !== undefined ? new vscode.Range(document.positionAt(s.start), document.positionAt(s.bodyEnd)) : nameRange);
		var detail = (s.kind === 'function' || s.kind === 'method' ? modelModule.functionLabel(s) : (s.type || ''));
		var symbol = new vscode.DocumentSymbol(s.name, detail, kind, fullRange, nameRange);
		made[index] = symbol;
		var parent = (s.parent >= 0 ? made[s.parent] : null);
		if (parent) {
			parent.children.push(symbol);
		} else {
			roots.push(symbol);
		}
	});
	return roots;
}

function provideDocumentLinks(document) {
	var model = modelFor(document);
	var file = documentPath(document);
	var links = [];
	model.scan.includes.forEach(function (include) {
		var target = resolveInclude(file, include.path);
		if (target !== null) {
			var link = new vscode.DocumentLink(new vscode.Range(document.positionAt(include.start), document.positionAt(include.end)), vscode.Uri.file(target));
			link.tooltip = target;
			links.push(link);
		}
	});
	return links;
}

var semanticLegend = new vscode.SemanticTokensLegend(modelModule.SEMANTIC_TYPES, modelModule.SEMANTIC_MODIFIERS);

function provideSemanticTokens(document) {
	var builder = new vscode.SemanticTokensBuilder(semanticLegend);
	if (!configuration().get('semanticHighlighting', true)) {
		return builder.build();
	}
	modelFor(document).semanticTokens().forEach(function (token) {
		var start = document.positionAt(token.start);
		var end = document.positionAt(token.end);
		if (start.line === end.line) {
			builder.push(new vscode.Range(start, end), token.type, token.modifiers);
		}
	});
	return builder.build();
}

// ------------------------------------------------------------------ diagnostics

function diagnosticRange(text, row, column) {
	var lines = text.split('\n');
	var line = Math.max(0, Math.min(lines.length - 1, (row > 0 ? row - 1 : 0)));
	var lineText = lines[line].replace(/\r$/, '');
	var start = (column > 0 ? Math.min(column - 1, lineText.length) : lineText.search(/\S|$/));
	var word = /^[\w.]+/.exec(lineText.substring(start));
	var end = (word && word[0].length !== 0 ? start + word[0].length : Math.max(start + 1, lineText.length));
	return new vscode.Range(line, start, line, Math.min(end, Math.max(lineText.length, start + 1)));
}

function textOfFile(file) {
	var open = openDocumentOf(file);
	if (open !== null) {
		return open.getText();
	}
	try {
		return fs.readFileSync(file, 'utf8');
	} catch (e) {
		return '';
	}
}

function uriOfFile(file) {
	var open = openDocumentOf(file);
	return (open !== null ? open.uri : vscode.Uri.file(file));
}

// What each check reported, by file and by the script it checked - a file shows the union
var reports = new Map();
var reportedBy = new Map();

/** Key of a document in `reports`, the same as of its file in the messages of the compiler */
function reportKey(document) {
	return (document.uri.scheme === 'file' ? tool.pathKey(document.uri.fsPath) : document.uri.toString());
}

function publish(key) {
	var entry = reports.get(key);
	if (entry === undefined) {
		return;
	}
	if (entry.byOwner.size === 0) {
		reports.delete(key);
		diagnostics.delete(entry.uri);
		return;
	}
	// The same message from two checks only once
	var seen = new Set();
	var union = [];
	entry.byOwner.forEach(function (items) {
		items.forEach(function (d) {
			var id = d.severity + ' ' + d.range.start.line + ':' + d.range.start.character + ' ' + d.message;
			if (!seen.has(id)) {
				seen.add(id);
				union.push(d);
			}
		});
	});
	diagnostics.set(entry.uri, union);
}

/** Replaces what the check of @p owner reported, @p byFile holds {uri, items} by the key of each file */
function report(owner, byFile) {
	var touched = new Set(reportedBy.get(owner) || []);
	touched.forEach(function (key) {
		var entry = reports.get(key);
		if (entry !== undefined) {
			entry.byOwner.delete(owner);
		}
	});
	byFile.forEach(function (found, key) {
		if (!reports.has(key)) {
			reports.set(key, { uri: found.uri, byOwner: new Map() });
		}
		reports.get(key).byOwner.set(owner, found.items);
		touched.add(key);
	});
	if (byFile.size !== 0) {
		reportedBy.set(owner, Array.from(byFile.keys()));
	} else {
		reportedBy.delete(owner);
	}
	touched.forEach(publish);
}

function clearReports() {
	reports.clear();
	reportedBy.clear();
	diagnostics.clear();
}

/** Compiler messages as diagnostics; a "Compiling" info is context, other infos join the error before */
function applyResult(document, result, checkedPath) {
	var owner = reportKey(document);
	var file = documentPath(document);
	var byFile = new Map();
	var context = null;
	var last = null;
	result.messages.forEach(function (message) {
		if (!message.section) {
			return;
		}
		var own = (tool.samePath(message.section, checkedPath) || tool.samePath(message.section, file));
		var key = (own ? owner : tool.pathKey(message.section));
		var uri = (own ? document.uri : uriOfFile(message.section));
		var range = diagnosticRange(own ? document.getText() : textOfFile(message.section), message.row, message.column);
		var related = new vscode.DiagnosticRelatedInformation(new vscode.Location(uri, range), message.text);
		if (message.type === 'information') {
			if (/^Compiling\b/.test(message.text)) {
				context = { key: key, related: related };
			} else if (last !== null) {
				last.relatedInformation = (last.relatedInformation || []).concat([related]);
			}
			return;
		}
		var diagnostic = new vscode.Diagnostic(range, message.text, message.type === 'error' ? vscode.DiagnosticSeverity.Error : vscode.DiagnosticSeverity.Warning);
		diagnostic.source = DIAGNOSTIC_SOURCE;
		if (context !== null && context.key === key) {
			diagnostic.relatedInformation = [context.related];
		}
		last = diagnostic;
		if (!byFile.has(key)) {
			byFile.set(key, { uri: uri, items: [] });
		}
		byFile.get(key).items.push(diagnostic);
	});
	report(owner, byFile);
}

/** Compiles a script with the game, a run of the validator */
function checkScript(document, token) {
	// The game runs only in a trusted workspace, the path to it is a setting of the workspace too
	if (!configuration().get('validate.enable', true) || !vscode.workspace.isTrusted) {
		return undefined;
	}
	var game = resolveGame(document);
	var usable = (game.path !== null && gameHasTools(game.path));
	updateStatus(document, game);
	if (!usable) {
		return undefined;
	}
	var file = documentPath(document);
	var checkedPath = file;
	var tempPath = null;
	if (file === null || document.isDirty) {
		try {
			tempPath = tool.writeTempCopy(file, document.getText());
			checkedPath = tempPath;
		} catch (e) {
			log('A copy to check can\'t be written: ' + e.message);
			return undefined;
		}
	}
	return tool.check(game.path, checkedPath, configuration().get('timeout', 30000)).then(function (outcome) {
		tool.removeTemp(tempPath);
		if (outcome.result === null) {
			log('The script can\'t be checked: ' + outcome.error);
			if (outcome.timedOut) {
				toolsTimedOut(game.path, outcome.error);
			}
		} else if (!token.cancelled) {
			applyResult(document, outcome.result, checkedPath);
		}
	});
}

function checkOpenScripts() {
	vscode.workspace.textDocuments.forEach(function (document) {
		if (isScriptDocument(document)) {
			validator.validate(document);
		}
	});
}

// ------------------------------------------------------------------ status and commands

function updateStatus(document, game) {
	if (statusItem === null) {
		return;
	}
	if (!isScriptDocument(document)) {
		statusItem.hide();
		return;
	}
	var context = language.detectContext(document.getText());
	game = game || resolveGame(document);
	var tools = (game.path !== null ? knownTools(game.path) : null);
	var problem = (game.path === null ? 'The game wasn\'t found, scripts aren\'t checked - set jazz2Script.gamePath' :
		tools !== null && !tools.supported ? game.path + ' can\'t check scripts: ' + tools.reason : null);
	statusItem.text = (context === language.CONTEXT_RESURRECTION ? '$(rocket) Resurrection API' : '$(history) JJ2+ API') + (problem !== null ? ' $(warning)' : '');
	statusItem.tooltip = (context === language.CONTEXT_RESURRECTION ? 'The script uses the native API of the game (#pragma target Resurrection)' : 'The script uses the JJ2+ API') +
		'\n' + (problem !== null ? problem : 'Checked by ' + game.path);
	statusItem.show();
}

function showGamePath() {
	var game = resolveGame(activeDocument());
	var tools = (game.path !== null ? knownTools(game.path) : null);
	if (tools !== null && !tools.supported) {
		vscode.window.showWarningMessage(game.path + ' (found in ' + game.origin + ') can\'t check scripts: ' + tools.reason + '.');
	} else if (game.path !== null) {
		vscode.window.showInformationMessage('Scripts are checked by ' + game.path + ' (found in ' + game.origin + ').');
	} else {
		vscode.window.showWarningMessage('The game wasn\'t found: ' + game.origin + '. Set jazz2Script.gamePath to the game or its folder.');
	}
}

// ------------------------------------------------------------------ debugging

var debuggedGames = new Map();

function resolveDebugConfiguration(folder, config) {
	var editor = vscode.window.activeTextEditor;
	var scriptDocument = (editor && isScriptDocument(editor.document) ? editor.document : null);
	// F5 without launch.json
	if (!config.type && !config.request && !config.name) {
		if (scriptDocument === null) {
			return undefined;
		}
		config.type = LANGUAGE_ID;
		config.request = 'launch';
		config.name = 'Debug level script';
		config.level = '${file}';
	}
	// A launch without a port gets a free one when the game starts
	if (config.request !== 'launch') {
		config.port = Number(config.port) || debug.DEFAULT_PORT;
		return config;
	}
	if (!vscode.workspace.isTrusted) {
		vscode.window.showErrorMessage('The game is only started in trusted workspaces.');
		return undefined;
	}
	if (!config.program) {
		var game = resolveGame(scriptDocument);
		if (game.path === null) {
			vscode.window.showErrorMessage('The game wasn\'t found: ' + game.origin + '. Set "program" in launch.json or jazz2Script.gamePath.');
			return undefined;
		}
		config.program = game.path;
	}
	return config;
}

function resolveDebugConfigurationWithSubstitutedVariables(folder, config) {
	// ${file} is substituted now, the level is taken from the path of the script
	if (config.request === 'launch' && typeof config.level === 'string' && /[\\/]/.test(config.level) && /\.(j2as|asc|as)$/i.test(config.level)) {
		var level = debug.levelOfScript(config.level, config.program ? path.dirname(config.program) : null);
		if (level === null) {
			log('The level of ' + config.level + ' isn\'t known (it isn\'t in Episodes or Source), the game starts in the menu');
		}
		config.level = level || '';
	}
	return config;
}

function createDebugAdapterDescriptor(session) {
	var config = session.configuration;
	if (config.request !== 'launch') {
		return new vscode.DebugAdapterServer(Number(config.port) || debug.DEFAULT_PORT, '127.0.0.1');
	}
	return debug.startGame(config.program, config, function (text) {
		output.append(text);
	}).then(function (started) {
		if (started.process === null) {
			throw new Error('Jazz² Resurrection: ' + started.error);
		}
		log('Debugging: ' + config.program + ' ' + debug.launchArguments(config).join(' '));
		debuggedGames.set(session.id, started.process);
		return new vscode.DebugAdapterServer(started.port, '127.0.0.1');
	});
}

// ------------------------------------------------------------------ activation

function activate(context) {
	extensionContext = context;
	output = vscode.window.createOutputChannel('Jazz² Resurrection Scripts');
	diagnostics = vscode.languages.createDiagnosticCollection('jazz2-angelscript');
	statusItem = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Right, 100);
	statusItem.command = 'jazz2Script.showGamePath';
	validator = new validatorModule.Validator({
		accepts: isScriptDocument,
		run: checkScript,
		delay: function () {
			return configuration().get('validate.delay', 600);
		},
		log: log
	});
	loadBundledApi();

	var selector = { language: LANGUAGE_ID };
	context.subscriptions.push(
		output, diagnostics, statusItem,
		vscode.languages.registerCompletionItemProvider(selector, { provideCompletionItems: provideCompletionItems }, '.', ':', '#'),
		vscode.languages.registerHoverProvider(selector, { provideHover: provideHover }),
		vscode.languages.registerSignatureHelpProvider(selector, { provideSignatureHelp: provideSignatureHelp }, '(', ','),
		vscode.languages.registerDefinitionProvider(selector, { provideDefinition: provideDefinition }),
		vscode.languages.registerDocumentSymbolProvider(selector, { provideDocumentSymbols: provideDocumentSymbols }),
		vscode.languages.registerDocumentLinkProvider(selector, { provideDocumentLinks: provideDocumentLinks }),
		vscode.languages.registerDocumentSemanticTokensProvider(selector, { provideDocumentSemanticTokens: provideSemanticTokens }, semanticLegend),
		vscode.commands.registerCommand('jazz2Script.validateNow', function () {
			var document = activeDocument();
			if (isScriptDocument(document)) {
				// Asked for, so a game that failed before gets another chance
				var game = resolveGame(document);
				if (game.path !== null) {
					forgetTools(game.path);
				}
				return validator.validate(document);
			}
			return undefined;
		}),
		vscode.commands.registerCommand('jazz2Script.refreshApi', function () {
			return refreshApiFromGame(activeDocument(), true);
		}),
		vscode.commands.registerCommand('jazz2Script.showGamePath', showGamePath),
		vscode.debug.registerDebugConfigurationProvider(LANGUAGE_ID, {
			resolveDebugConfiguration: resolveDebugConfiguration,
			resolveDebugConfigurationWithSubstitutedVariables: resolveDebugConfigurationWithSubstitutedVariables
		}),
		vscode.debug.registerDebugAdapterDescriptorFactory(LANGUAGE_ID, { createDebugAdapterDescriptor: createDebugAdapterDescriptor }),
		vscode.debug.onDidTerminateDebugSession(function (session) {
			// The game quits on its own when the session ends, unless it doesn't answer
			var child = debuggedGames.get(session.id);
			debuggedGames.delete(session.id);
			if (child && child.exitCode === null) {
				setTimeout(function () {
					if (child.exitCode === null) {
						child.kill();
					}
				}, 3000);
			}
		}),
		vscode.workspace.onDidOpenTextDocument(function (document) {
			validator.validate(document);
		}),
		vscode.workspace.onDidSaveTextDocument(function (document) {
			validator.validate(document);
		}),
		vscode.workspace.onDidChangeTextDocument(function (event) {
			if (configuration().get('validate.run', 'onSave') === 'onType') {
				validator.schedule(event.document);
			}
		}),
		vscode.workspace.onDidCloseTextDocument(function (document) {
			validator.forget(document);
			documentCache.delete(document.uri.toString());
			report(reportKey(document), new Map());
		}),
		vscode.window.onDidChangeActiveTextEditor(function (editor) {
			updateStatus(editor ? editor.document : null);
		}),
		vscode.workspace.onDidChangeConfiguration(function (event) {
			if (!event.affectsConfiguration(CONFIG_SECTION)) {
				return;
			}
			var affects = function (name) {
				return event.affectsConfiguration(CONFIG_SECTION + '.' + name);
			};
			documentCache.clear();
			if (affects('gamePath') || affects('api.fromGame')) {
				indexes = apiModule.createIndexes(bundledApi);
				refreshApiFromGame(activeDocument(), false);
			}
			if (!configuration().get('validate.enable', true)) {
				validator.forgetAll();
				clearReports();
			} else if (affects('gamePath') || affects('validate.enable') || affects('timeout')) {
				checkOpenScripts();
			}
			updateStatus(activeDocument());
		})
	);

	// Copies of an earlier session that ended before removing them
	var folders = workspaceRoots();
	vscode.workspace.textDocuments.forEach(function (document) {
		if (isScriptDocument(document) && documentPath(document) !== null) {
			folders.push(path.dirname(documentPath(document)));
		}
	});
	tool.sweepStaleTemps(folders);

	refreshApiFromGame(activeDocument(), false).then(checkOpenScripts);
	updateStatus(activeDocument());
}

function deactivate() {
	if (validator !== null) {
		validator.forgetAll();
	}
}

module.exports = {
	activate: activate,
	deactivate: deactivate
};
