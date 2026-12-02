// Functional tests for the providers of src/extension.js, driven against a mock `vscode` module and a mock
// TextDocument. The mock throws on any member it doesn't define, so a mistyped `vscode.*` name fails here instead of
// in the editor. When the game is built in the repository (x64/Debug or x64/Release), the diagnostics are checked
// against it too, otherwise that part is skipped.
//
//     node test/run-provider-tests.js

'use strict';

var Module = require('module');
var path = require('path');
var fs = require('fs');

var passed = 0;
var failed = 0;

function check(name, condition, extra) {
	if (condition) {
		passed++;
	} else {
		failed++;
		console.log('FAIL: ' + name + (extra !== undefined ? ' -- ' + extra : ''));
	}
}

function equal(name, actual, expected) {
	check(name, actual === expected, 'expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(actual));
}

// ------------------------------------------------------------------ mock vscode

function enumOf(names) {
	var o = {};
	names.forEach(function (n, i) { o[n] = i; });
	return o;
}

function Position(line, character) { this.line = line; this.character = character; }
function Range(a, b, c, d) {
	if (a instanceof Position) {
		this.start = a; this.end = b;
	} else {
		this.start = new Position(a, b); this.end = new Position(c, d);
	}
}
function MarkdownString(v) { this.value = v || ''; }
MarkdownString.prototype.appendCodeblock = function (code, lang) { this.value += '\n```' + lang + '\n' + code + '\n```\n'; return this; };
MarkdownString.prototype.appendMarkdown = function (text) { this.value += text; return this; };
function SnippetString(v) { this.value = v; }
function CompletionItem(label, kind) { this.label = label; this.kind = kind; }
function Hover(contents, range) { this.contents = contents; this.range = range; }
function SignatureHelp() { this.signatures = []; }
function SignatureInformation(label, doc) { this.label = label; this.documentation = doc; this.parameters = []; }
function ParameterInformation(label) { this.label = label; }
function DocumentSymbol(name, detail, kind, range, selectionRange) { this.name = name; this.detail = detail; this.kind = kind; this.range = range; this.selectionRange = selectionRange; this.children = []; }
function Location(uri, range) { this.uri = uri; this.range = range; }
function DocumentLink(range, target) { this.range = range; this.target = target; }
function Diagnostic(range, message, severity) { this.range = range; this.message = message; this.severity = severity; }
function DiagnosticRelatedInformation(location, message) { this.location = location; this.message = message; }
function SemanticTokensLegend(types, modifiers) { this.tokenTypes = types; this.tokenModifiers = modifiers; }
function SemanticTokensBuilder() { this.tokens = []; }
SemanticTokensBuilder.prototype.push = function (range, type, modifiers) { this.tokens.push({ range: range, type: type, modifiers: modifiers }); };
SemanticTokensBuilder.prototype.build = function () { return { tokens: this.tokens }; };

var registered = {};
var handlers = {};
var commands = {};
var warnings = [];
var collections = [];
var configValues = { 'gamePath': '', 'api.fromGame': false, 'validate.enable': true };
var disposable = { dispose: function () {} };
var event = function () { return disposable; };
var textDocuments = [];

function on(name) {
	return function (handler) {
		handlers[name] = handler;
		return disposable;
	};
}

function uriFile(p) {
	return uriOf('file', p);
}

function uriOf(scheme, p) {
	return { scheme: scheme, fsPath: p, path: p, toString: function () { return scheme + '://' + p.replace(/\\/g, '/'); } };
}

var vscodeMock = {
	Position: Position, Range: Range, MarkdownString: MarkdownString, SnippetString: SnippetString, CompletionItem: CompletionItem,
	Hover: Hover, SignatureHelp: SignatureHelp, SignatureInformation: SignatureInformation, ParameterInformation: ParameterInformation,
	DocumentSymbol: DocumentSymbol, Location: Location, DocumentLink: DocumentLink, Diagnostic: Diagnostic,
	DiagnosticRelatedInformation: DiagnosticRelatedInformation, SemanticTokensLegend: SemanticTokensLegend, SemanticTokensBuilder: SemanticTokensBuilder,
	CompletionItemKind: enumOf(['Text', 'Method', 'Function', 'Constructor', 'Field', 'Variable', 'Class', 'Struct', 'Interface', 'Module', 'Property', 'Event', 'Operator', 'Unit', 'Value', 'Constant', 'Enum', 'EnumMember', 'Keyword', 'Snippet', 'Color', 'File', 'Reference', 'Folder', 'TypeParameter']),
	SymbolKind: enumOf(['File', 'Module', 'Namespace', 'Package', 'Class', 'Method', 'Property', 'Field', 'Constructor', 'Enum', 'Interface', 'Function', 'Variable', 'Constant', 'String', 'Number', 'Boolean', 'Array', 'Object', 'Key', 'Null', 'EnumMember', 'Struct', 'Event', 'Operator', 'TypeParameter']),
	DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2, Hint: 3 },
	StatusBarAlignment: { Left: 1, Right: 2 },
	Uri: { file: uriFile },
	workspace: {
		getConfiguration: function () { return { get: function (k, d) { return (configValues[k] !== undefined ? configValues[k] : d); } }; },
		workspaceFolders: [{ uri: uriFile(path.join(__dirname, '..', '..', '..', '..')) }],
		textDocuments: textDocuments,
		isTrusted: true,
		onDidOpenTextDocument: on('open'), onDidSaveTextDocument: on('save'), onDidChangeTextDocument: on('change'), onDidCloseTextDocument: on('close'),
		onDidChangeConfiguration: on('configuration')
	},
	window: {
		activeTextEditor: undefined,
		createOutputChannel: function () { return { appendLine: function () {}, dispose: function () {} }; },
		createStatusBarItem: function () { return { show: function () {}, hide: function () {}, dispose: function () {} }; },
		onDidChangeActiveTextEditor: event,
		showInformationMessage: function () {}, showWarningMessage: function (message) { warnings.push(message); }
	},
	languages: {
		createDiagnosticCollection: function () {
			var map = new Map();
			var collection = {
				set: function (uri, items) { map.set(uri.toString(), items); },
				delete: function (uri) { map.delete(uri.toString()); },
				get: function (uri) { return map.get(uri.toString()); },
				clear: function () { map.clear(); },
				dispose: function () {}
			};
			collections.push(collection);
			return collection;
		},
		registerCompletionItemProvider: function (s, p) { registered.completion = p; return disposable; },
		registerHoverProvider: function (s, p) { registered.hover = p; return disposable; },
		registerSignatureHelpProvider: function (s, p) { registered.signature = p; return disposable; },
		registerDefinitionProvider: function (s, p) { registered.definition = p; return disposable; },
		registerDocumentSymbolProvider: function (s, p) { registered.symbols = p; return disposable; },
		registerDocumentLinkProvider: function (s, p) { registered.links = p; return disposable; },
		registerDocumentSemanticTokensProvider: function (s, p) { registered.semantic = p; return disposable; }
	},
	commands: {
		registerCommand: function (name, handler) { commands[name] = handler; return disposable; }
	},
	debug: {
		registerDebugConfigurationProvider: function (t, p) { registered.debugConfiguration = p; return disposable; },
		registerDebugAdapterDescriptorFactory: function (t, f) { registered.debugAdapter = f; return disposable; },
		onDidTerminateDebugSession: event
	},
	DebugAdapterServer: function (port, host) { this.port = port; this.host = host; }
};

function strict(target, where) {
	return new Proxy(target, {
		get: function (obj, key) {
			if (typeof key === 'symbol' || key === 'then' || key === 'toJSON') {
				return obj[key];
			}
			if (!(key in obj)) {
				throw new Error('The mock of vscode has no ' + where + '.' + String(key));
			}
			var value = obj[key];
			return (value && typeof value === 'object' && !Array.isArray(value) && !(value instanceof Map) && key !== 'textDocuments' ? strict(value, where + '.' + String(key)) : value);
		}
	});
}

var originalLoad = Module._load;
Module._load = function (request) {
	if (request === 'vscode') {
		return strict(vscodeMock, 'vscode');
	}
	return originalLoad.apply(this, arguments);
};

/** A TextDocument of @p text, edit() changes it the way typing does */
function documentOf(file, text, scheme) {
	var lineStarts = [];
	var document = {
		uri: uriOf(scheme || 'file', file), fileName: file, languageId: 'jazz2-angelscript', version: 1, isDirty: false,
		getText: function () { return text; },
		positionAt: function (offset) {
			var line = 0;
			while (line + 1 < lineStarts.length && lineStarts[line + 1] <= offset) {
				line++;
			}
			return new Position(line, offset - lineStarts[line]);
		},
		offsetAt: function (position) { return lineStarts[position.line] + position.character; },
		edit: function (value, dirty) {
			setText(value);
			document.version++;
			document.isDirty = dirty;
		}
	};
	function setText(value) {
		text = value;
		lineStarts = [0];
		for (var i = 0; i < text.length; i++) {
			if (text.charAt(i) === '\n') {
				lineStarts.push(i + 1);
			}
		}
	}
	setText(text);
	return document;
}

function wait(ms) {
	return new Promise(function (resolve) { setTimeout(resolve, ms); });
}

function deferred() {
	var d = {};
	d.promise = new Promise(function (resolve) { d.resolve = resolve; });
	return d;
}

// ------------------------------------------------------------------ tests

var extension = require('../src/extension.js');
var stored = new Map();
var context = {
	subscriptions: [],
	globalStorageUri: uriFile(path.join(require('os').tmpdir(), 'jazz2-script-test-storage')),
	globalState: {
		get: function (key, fallback) { return (stored.has(key) ? stored.get(key) : fallback); },
		update: function (key, value) { stored.set(key, value); return Promise.resolve(); }
	}
};
extension.activate(context);

check('completion provider', !!registered.completion);
check('hover provider', !!registered.hover);
check('signature provider', !!registered.signature);

var sample = [
	'#include "missing.asc"',
	'class Bullet : jjBEHAVIORINTERFACE {',
	'	void onBehave(jjOBJ@ obj) {',
	'		obj.xPos += 1;',
	'	}',
	'}',
	'void onMain() {',
	'	jjPLAYER@ player = jjLocalPlayers[0];',
	'	player.',
	'	jjDebug("x", ',
	'}'
].join('\n');
var file = path.join(require('os').tmpdir(), 'jazz2-provider-test.j2as');
var doc = documentOf(file, sample);
textDocuments.push(doc);

var items = registered.completion.provideCompletionItems(doc, doc.positionAt(sample.indexOf('player.\n') + 7));
check('member completion', items.some(function (i) { return i.label === 'xPos'; }), JSON.stringify(items.slice(0, 5).map(function (i) { return i.label; })));
check('completion has docs', items.some(function (i) { return i.label === 'xPos' && i.documentation && i.documentation.value.length > 0; }));

var hover = registered.hover.provideHover(doc, doc.positionAt(sample.indexOf('xPos') + 1));
check('hover', !!hover && hover.contents.value.indexOf('xPos') >= 0, hover && hover.contents.value);

var help = registered.signature.provideSignatureHelp(doc, doc.positionAt(sample.indexOf('"x", ') + 5));
check('signature help', !!help && help.signatures.length !== 0 && help.activeParameter === 1, JSON.stringify(help));
if (help && help.signatures.length !== 0) {
	var signature = help.signatures[0];
	var range = signature.parameters[1] && signature.parameters[1].label;
	check('parameter range in the label', Array.isArray(range) && signature.label.substring(range[0], range[1]).indexOf('timestamp') >= 0, JSON.stringify(signature));
}

var symbols = registered.symbols.provideDocumentSymbols(doc);
check('outline', symbols.length === 2 && symbols[0].name === 'Bullet' && symbols[0].children.length === 1, JSON.stringify(symbols.map(function (s) { return s.name; })));

var links = registered.links.provideDocumentLinks(doc);
check('no link to a missing include', links.length === 0);

var semantic = registered.semantic.provideDocumentSemanticTokens(doc);
check('semantic tokens of API types', semantic.tokens.some(function (t) { return t.type === 'class' && t.modifiers.indexOf('defaultLibrary') >= 0; }));

// ------------------------------------------------------------------ debugging

check('debug providers', !!registered.debugConfiguration && !!registered.debugAdapter);
var episodeScript = path.join(path.sep, 'Games', 'Jazz2', 'Cache', 'Episodes', 'Prince', 'Castle1.j2as');
vscodeMock.window.activeTextEditor = { document: documentOf(episodeScript, 'void onMain() {}') };
var resolved = registered.debugConfiguration.resolveDebugConfiguration(undefined, {});
check('F5 without launch.json launches the open script, on a port picked when the game starts', !!resolved && resolved.request === 'launch' && resolved.level === '${file}' && resolved.port === undefined, JSON.stringify(resolved));
if (resolved) {
	resolved.program = resolved.program || 'Jazz2.exe';
	resolved.level = episodeScript;
	resolved = registered.debugConfiguration.resolveDebugConfigurationWithSubstitutedVariables(undefined, resolved);
	check('level of the script', resolved.level === 'prince/castle1', resolved.level);
}
var attachConfig = registered.debugConfiguration.resolveDebugConfiguration(undefined, { type: 'jazz2-angelscript', request: 'attach', name: 'Attach' });
check('attach to the default port', !!attachConfig && attachConfig.port === 29170, JSON.stringify(attachConfig));
var attach = registered.debugAdapter.createDebugAdapterDescriptor({ configuration: { request: 'attach', port: 29175 } });
check('attach connects to the port', attach instanceof vscodeMock.DebugAdapterServer && attach.port === 29175 && attach.host === '127.0.0.1');
vscodeMock.window.activeTextEditor = undefined;

// ------------------------------------------------------------------ checks, with the game stubbed

var toolModule = require('../src/tool.js');
var realCheck = toolModule.check;
var checked = [];
var respond = null;
toolModule.check = function (executable, scriptPath) {
	checked.push(scriptPath);
	return Promise.resolve(respond !== null ? respond(scriptPath) : { result: { messages: [] }, error: null, timedOut: false });
};

var workDir = fs.mkdtempSync(path.join(require('os').tmpdir(), 'jazz2-provider-'));
var collection = collections[collections.length - 1];

function fakeGame(name, content) {
	var p = path.join(workDir, name);
	fs.writeFileSync(p, content);
	fs.chmodSync(p, 493);
	return p;
}

function openScript(name, text) {
	var p = path.join(workDir, name);
	fs.writeFileSync(p, text);
	var document = documentOf(p, text);
	textDocuments.push(document);
	return document;
}

function closeScript(document) {
	document.isClosed = true;
	textDocuments.splice(textDocuments.indexOf(document), 1);
	handlers.close(document);
}

function message(type, section, row, text) {
	return { type: type, section: section, row: row, column: 1, text: text };
}

function outcomeOf(messages) {
	return { result: { context: 'legacy', success: false, messages: messages }, error: null, timedOut: false };
}

function messagesOf(document) {
	return (collection.get(document.uri) || []).map(function (d) { return d.message; }).sort().join(' | ');
}

async function stubbedChecks() {
	var newGame = fakeGame('new-game.exe', 'MZ /script-check /script-api');
	var oldGame = fakeGame('old-game.exe', 'MZ nothing for editors');
	configValues.gamePath = newGame;
	// The activation checks the open scripts
	await wait(50);

	// Only documents of files are checked, not a git: copy for quick diff
	var calls = checked.length;
	handlers.open(documentOf(path.join(workDir, 'quick.j2as'), 'void onMain() {}', 'git'));
	await wait(20);
	equal('no check of a git: copy', checked.length, calls);

	// Closed while typing: the scheduled check doesn't run
	configValues['validate.run'] = 'onType';
	configValues['validate.delay'] = 100;
	var typed = openScript('typed.j2as', 'void onMain() {}');
	typed.edit('void onMain() { }', true);
	handlers.change({ document: typed });
	closeScript(typed);
	await wait(250);
	equal('closing drops the scheduled check', checked.length, calls);
	configValues['validate.run'] = 'onSave';

	// Closed during a check with another one queued: neither its results nor the queued one
	var gate = deferred();
	respond = function () { return gate.promise; };
	var closing = openScript('closing.j2as', 'void onMain() {}');
	handlers.save(closing);
	await wait(20);
	handlers.save(closing);
	closeScript(closing);
	gate.resolve(outcomeOf([message('error', closing.fileName, 1, 'late')]));
	await wait(50);
	equal('closing drops the queued check', checked.length, calls + 1);
	equal('closing drops the results of the running check', collection.get(closing.uri), undefined);

	// A check that failed still runs the one queued during it
	var failing = openScript('failing.j2as', 'void onMain() {}');
	var failures = [
		function () { return { result: null, error: 'no result', timedOut: false }; },
		function () { throw new Error('thrown'); }
	];
	for (var f = 0; f < failures.length; f++) {
		var failGate = deferred();
		var first = true;
		respond = function () {
			if (first) {
				first = false;
				return failGate.promise.then(failures[f]);
			}
			return outcomeOf([message('error', failing.fileName, 1, 'queued')]);
		};
		calls = checked.length;
		handlers.save(failing);
		await wait(20);
		handlers.save(failing);
		failGate.resolve();
		await wait(50);
		check('a failed check runs the queued one (' + f + ')', checked.length === calls + 2 && messagesOf(failing) === 'queued', messagesOf(failing));
	}
	closeScript(failing);

	// An include open on its own and checked through its includer shows both
	var lib = openScript('lib.asc', 'int libValue;\nint other;\n');
	var main = openScript('main.j2as', '#include "lib.asc"\nvoid onMain() {}\n');
	var mainMessages = [message('error', lib.fileName, 1, 'lib through main'), message('error', lib.fileName, 2, 'both'), message('error', main.fileName, 2, 'main')];
	respond = function (scriptPath) {
		return (toolModule.samePath(scriptPath, main.fileName) ? outcomeOf(mainMessages) :
			outcomeOf([message('error', lib.fileName, 1, 'lib on its own'), message('error', lib.fileName, 2, 'both')]));
	};
	handlers.open(lib);
	handlers.open(main);
	await wait(50);
	equal('an include shows its own check and the one through its includer, each message once', messagesOf(lib), 'both | lib on its own | lib through main');
	equal('the includer shows its own', messagesOf(main), 'main');
	mainMessages = [];
	handlers.save(main);
	await wait(50);
	equal('a fixed includer takes back only what it reported', messagesOf(lib), 'both | lib on its own');
	equal('...and its own file is clean', collection.get(main.uri), undefined);
	mainMessages = [message('error', lib.fileName, 1, 'lib through main')];
	handlers.save(main);
	handlers.save(lib);
	await wait(50);
	closeScript(main);
	equal('closing the includer keeps the own check of the include', messagesOf(lib), 'both | lib on its own');
	closeScript(lib);
	equal('closing the include clears it', collection.get(lib.uri), undefined);

	// Information: the function being compiled is the context, the candidates of a call belong to the error before
	var info = openScript('info.j2as', 'void f() {\n\tg(1);\n}\nvoid g() {}\nvoid g(int a, int b) {}\n');
	respond = function () {
		return outcomeOf([
			message('information', info.fileName, 1, 'Compiling void f()'),
			message('error', info.fileName, 2, 'No matching signatures to \'g(const int)\''),
			message('information', info.fileName, 2, 'Candidates are:'),
			message('information', info.fileName, 4, 'void g()'),
			message('information', info.fileName, 5, 'void g(int a, int b)'),
			message('information', info.fileName, 4, 'Compiling void g()'),
			message('warning', info.fileName, 4, 'unused')
		]);
	};
	handlers.save(info);
	await wait(50);
	var found = collection.get(info.uri) || [];
	var relatedOf = function (d) { return (d && d.relatedInformation ? d.relatedInformation.map(function (r) { return r.message; }).join(' | ') : ''); };
	equal('the function and the candidates belong to the error', relatedOf(found[0]), 'Compiling void f() | Candidates are: | void g() | void g(int a, int b)');
	check('a candidate points at its declaration', !!found[0] && found[0].relatedInformation[3].location.range.start.line === 4);
	equal('the next function is the context of its own errors only', relatedOf(found[1]), 'Compiling void g()');
	closeScript(info);

	// A game without the tools isn't run, nor one that ran out of time; said once, until Check Script Now
	var plain = openScript('plain.j2as', 'void onMain() {}');
	configValues.gamePath = oldGame;
	calls = checked.length;
	warnings.length = 0;
	handlers.save(plain);
	await wait(20);
	handlers.save(plain);
	await wait(20);
	equal('a game without /script-check isn\'t run', checked.length, calls);
	equal('...and it\'s said once', warnings.length, 1);
	configValues.gamePath = newGame;
	respond = function () { return { result: null, error: 'the game timed out after 30000 ms', timedOut: true }; };
	handlers.save(plain);
	await wait(20);
	handlers.save(plain);
	await wait(20);
	equal('a game that timed out isn\'t run again', checked.length, calls + 1);
	equal('...and it\'s said once', warnings.length, 2);
	respond = function () { return outcomeOf([message('error', plain.fileName, 1, 'checked')]); };
	vscodeMock.window.activeTextEditor = { document: plain };
	await commands['jazz2Script.validateNow']();
	vscodeMock.window.activeTextEditor = undefined;
	equal('Check Script Now tries it again', checked.length, calls + 2);
	equal('...with what it reports', messagesOf(plain), 'checked');

	// Turning diagnostics off clears them, turning them on checks again
	var changed = { affectsConfiguration: function (section) { return section === 'jazz2Script' || section === 'jazz2Script.validate.enable'; } };
	configValues['validate.enable'] = false;
	handlers.configuration(changed);
	equal('turning diagnostics off clears them', collection.get(plain.uri), undefined);
	configValues['validate.enable'] = true;
	handlers.configuration(changed);
	await wait(50);
	equal('turning them on checks the open scripts', messagesOf(plain), 'checked');
	closeScript(plain);

	// The model of a script follows its open include, also back to its saved text
	var inc = openScript('inc.asc', 'int libValue;\n');
	var user = openScript('user.j2as', '#include "inc.asc"\nvoid onMain() {\n\t\n}\n');
	var at = user.positionAt(user.getText().indexOf('\t\n') + 1);
	var offered = function (label) {
		return registered.completion.provideCompletionItems(user, at).some(function (i) { return i.label === label; });
	};
	check('a global of the include is offered', offered('libValue'));
	inc.edit('int libValue;\nint dirtyOnly;\n', true);
	check('an edit of the open include shows in the includer', offered('dirtyOnly'));
	inc.edit('int libValue;\n', false);
	check('the include reverted shows its saved text again', !offered('dirtyOnly'));
	closeScript(user);
	closeScript(inc);
}

// ------------------------------------------------------------------ diagnostics from the game

var repository = path.join(__dirname, '..', '..', '..', '..');
var game = ['x64/Debug/Jazz2.exe', 'x64/Release/Jazz2.exe'].map(function (p) { return path.join(repository, p); }).filter(function (p) { return fs.existsSync(p); })[0];

function finish() {
	fs.rmSync(workDir, { recursive: true, force: true });
	console.log(passed + ' passed, ' + failed + ' failed');
	process.exit(failed === 0 ? 0 : 1);
}

stubbedChecks().then(function () {
	toolModule.check = realCheck;
	respond = null;
	if (!game) {
		console.log('SKIP: diagnostics (the game isn\'t built in the repository)');
		finish();
		return;
	}
	configValues.gamePath = game;
	var broken = 'void onMain() {\n\tjjDebug(f"{nope}");\n}\n';
	fs.writeFileSync(file, broken);
	var brokenDoc = documentOf(file, broken);
	// The save event runs the check the way the editor does
	handlers.save(brokenDoc);
	setTimeout(function poll(tries) {
		var diagnostics = collection.get(brokenDoc.uri);
		if (!diagnostics && (tries || 0) < 100) {
			setTimeout(function () { poll((tries || 0) + 1); }, 100);
			return;
		}
		check('a diagnostic from the game', !!diagnostics && diagnostics.length === 1 && /nope/.test(diagnostics[0].message), JSON.stringify(diagnostics));
		check('on the line of the error', !!diagnostics && diagnostics[0] && diagnostics[0].range.start.line === 1);
		check('the function as context', !!diagnostics && diagnostics[0] && !!diagnostics[0].relatedInformation);
		fs.unlinkSync(file);
		finish();
	}, 100);
}).catch(function (e) {
	check('the stubbed checks ran', false, e && e.stack);
	finish();
});
