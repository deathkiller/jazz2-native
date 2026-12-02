// Tests for the pure modules of the extension (src/analysis.js, src/api.js, src/model.js), against the real
// api/api.json - the parts that hold the logic and never touch the `vscode` API. No npm dependency is needed:
//
//     node test/run-tests.js
//
// Without Node, the Electron of an installed VS Code runs it too (ELECTRON_RUN_AS_NODE=1, then Code.exe as `node`).
// A non-zero exit code (or a printed FAIL) means something regressed.

'use strict';

var fs = require('fs');
var path = require('path');

var analysis = require('../src/analysis.js');
var apiModule = require('../src/api.js');
var language = require('../src/language.js');
var modelModule = require('../src/model.js');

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

function labels(result) {
	return (result && result.items ? result.items.map(function (i) { return i.label; }) : []);
}

function has(name, result, label) {
	var all = labels(result);
	check(name, all.indexOf(label) >= 0, 'no ' + JSON.stringify(label) + ' in ' + JSON.stringify(all.slice(0, 30)));
}

function hasNot(name, result, label) {
	var all = labels(result);
	check(name, all.indexOf(label) < 0, 'unexpected ' + JSON.stringify(label));
}

/** A script with `|name|` markers, returns the text without them and the offset of each */
function markers(source) {
	var offsets = {};
	var text = source.replace(/\|(\w+)\|/g, function (match, name, offset) {
		offsets[name] = offset;
		return '';
	});
	// Each replacement shifts the later ones
	var result = {};
	var shift = 0;
	source.replace(/\|(\w+)\|/g, function (match, name, offset) {
		result[name] = offset - shift;
		shift += match.length;
		return '';
	});
	void offsets;
	return { text: text, at: result };
}

var data = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'api', 'api.json'), 'utf8'));
var indexes = apiModule.createIndexes(data);

function modelOf(text) {
	var scan = analysis.scanDocument(text);
	return new modelModule.Model(text, scan, indexes[scan.context] || null, []);
}

// ---------------------------------------------------------------- analysis

(function () {
	var text = 'string a = "x // y"; // comment\nstring b = f"{a + "}"} {{"; /* c */ int c;';
	var blanked = analysis.blankCommentsAndStrings(text);
	equal('blank keeps length', blanked.length, text.length);
	check('blank removes line comment', blanked.indexOf('comment') < 0);
	check('blank keeps code after a format string', blanked.indexOf('int c;') > 0);
	check('blank removes string content', blanked.indexOf('x //') < 0);
	var separated = analysis.blankCommentsAndStrings('int a = 1\'000; string s = "x"; char c1 = \'y\'; int b = 0x1F\'FF;');
	check('a digit separator starts no character literal', separated.indexOf('string s = " "') > 0 && separated.indexOf('int b = 0x1F\'FF;') > 0, separated);
	check('a character literal after a name ending with a digit', separated.indexOf('char c1 = \' \'') > 0, separated);
	equal('a number with digit separators is one token', analysis.tokenize(separated).filter(function (t) { return t.type === 'num'; }).map(function (t) { return t.value; }).join(' '), '1\'000 0x1F\'FF');

	var tokens = analysis.tokenize(analysis.blankCommentsAndStrings('a::b f"{x}" 1.5f'));
	equal('tokens', tokens.map(function (t) { return t.type + ':' + t.value.trim(); }).join(' '), 'id:a punct::: id:b str:f"   " num:1.5f');

	var scan = analysis.scanDocument([
		'#include "lib.asc"',
		'namespace NS { int inNs; }',
		'enum Color { Red, Green = 2 }',
		'funcdef void CB(int);',
		'class Base { int v; }',
		'shared class Foo : Base, jjBEHAVIORINTERFACE {',
		'	array<int>@ list;',
		'	float speed = 1.0f, accel;',
		'	int prop { get const { return 1; } }',
		'	Foo() {}',
		'	void onBehave(jjOBJ@ obj) override { jjOBJ@ local = obj; for (int i = 0; i < 2; i++) {} }',
		'}',
		'mixin void Twice(Foo@ self, int n = 2) {}',
		'const int MAX = 5;',
		'void onMain() { auto x = 1; }'
	].join('\n'));
	var byName = {};
	scan.symbols.forEach(function (s) { byName[s.kind + ':' + s.name] = s; });
	equal('include', scan.includes.length === 1 ? scan.includes[0].path : null, 'lib.asc');
	check('namespace', !!byName['namespace:NS']);
	check('namespace variable', !!byName['variable:inNs'] && byName['variable:inNs'].namespace === 'NS');
	check('enum values', !!byName['enumValue:Red'] && !!byName['enumValue:Green']);
	check('funcdef', !!byName['funcdef:CB']);
	check('class with bases', !!byName['class:Foo'] && byName['class:Foo'].bases.join(',') === 'Base,jjBEHAVIORINTERFACE');
	equal('field type', byName['field:list'] && byName['field:list'].type, 'array<int>@');
	check('two fields of one declaration', !!byName['field:speed'] && !!byName['field:accel']);
	check('virtual property', !!byName['property:prop'] && byName['property:prop'].readOnly === true);
	check('constructor', !!byName['method:Foo']);
	check('method', !!byName['method:onBehave'] && byName['method:onBehave'].params[0].name === 'obj');
	check('parameter', !!byName['parameter:obj']);
	check('local', !!byName['local:local'] && byName['local:local'].type === 'jjOBJ@');
	check('local of a for', !!byName['local:i']);
	check('mixin function', !!byName['function:Twice'] && byName['function:Twice'].isMixin === true);
	equal('default argument', byName['function:Twice'] && byName['function:Twice'].params[1].text, 'int n = 2');
	check('const global', !!byName['variable:MAX'] && byName['variable:MAX'].type === 'const int');
	check('auto local', !!byName['local:x'] && byName['local:x'].type === 'auto');
	equal('context', scan.context, language.CONTEXT_LEGACY);
	equal('resurrection context', analysis.scanDocument('#pragma target Resurrection\n').context, language.CONTEXT_RESURRECTION);

	var chain = analysis.chainBefore('x = jjObjects[obj.creatorID].creat', 34);
	equal('chain prefix', chain.prefix, 'creat');
	equal('chain operator', chain.operator, '.');
	equal('chain parts', chain.parts.map(function (p) { return p.name + (p.index ? '[]' : '') + (p.call ? '()' : ''); }).join('.'), 'jjObjects[]');
	chain = analysis.chainBefore('a.b().c[1][2].', 14);
	equal('chain with calls and indexes', chain.parts.map(function (p) { return p.name + (p.call ? '()' : '') + new Array(p.index + 1).join('[]'); }).join('.'), 'a.b().c[][]');
	chain = analysis.chainBefore('STRING::Size::SM', 16);
	equal('qualified chain', chain.operator + ' ' + chain.parts[0].name, ':: STRING::Size');

	var call = analysis.callAt(analysis.blankCommentsAndStrings('f(a, g(1, 2), "x,y", '), 21);
	equal('call argument', call && call.argument, 3);
	check('not in a call', analysis.callAt('f(); x', 6) === null);
})();

// ---------------------------------------------------------------- api

(function () {
	var legacy = indexes.legacy;
	check('legacy context', !!legacy);
	check('resurrection context', !!indexes.resurrection);
	var parsed = apiModule.parseType('const array<jjOBJ@>@ &in');
	equal('parse type base', parsed.base, 'array');
	equal('parse type argument', parsed.args[0], 'jjOBJ@');
	equal('element of array', legacy.elementType('array<jjOBJ@>@'), 'jjOBJ@');
	equal('element of []', legacy.elementType('int[]'), 'int');
	check('jjOBJ type', !!legacy.findType('jjOBJ'));
	check('jjOBJ property', !!legacy.findProperty('jjOBJ@', 'xPos'));
	check('jjOBJ accessor property', !!legacy.findProperty('jjOBJ', 'isActive'));
	check('jjPLAYER method', legacy.findMethods('jjPLAYER@', 'hurt').length !== 0 || legacy.findMethods('jjPLAYER@', 'kill').length !== 0);
	var players = legacy.findVariable('jjPlayers');
	check('indexed global accessor', !!players && players.indexed === true, JSON.stringify(players));
	check('namespace of enums', !!legacy.findNamespace('STRING') && legacy.findNamespace('STRING').values.length !== 0);
	check('global function', legacy.findFunctions('jjDebug').length !== 0);
	check('hooks', legacy.hooks.some(function (h) { return h.name === 'onMain'; }));
	check('docs merged', !!legacy.findType('jjOBJ').doc);
	check('resurrection has ActorBase', !!indexes.resurrection.findType('ActorBase'));
	check('resurrection lacks jjOBJ', !indexes.resurrection.findType('jjOBJ'));
})();

// ---------------------------------------------------------------- model, JJ2+ context

(function () {
	var source = [
		'class Bullet : jjBEHAVIORINTERFACE {',
		'	int ticks = 0;',
		'	void onBehave(jjOBJ@ obj) override {',
		'		auto other = jjObjects[obj.creatorID];',
		'		this.|thisDot|',
		'		obj.|objDot|',
		'		other.|autoDot|',
		'		tic|member|',
		'	}',
		'}',
		'array<jjOBJ@> list;',
		'void onMain() {',
		'	jjPLAYER@ player = jjLocalPlayers[0];',
		'	player.|playerDot|',
		'	jjObjects[3].|indexed|',
		'	list[0].|arrayElement|',
		'	STRING::|scope|',
		'	jjDebug(|call|',
		'	jjDrawString(1, 2, "a, b", |call3|',
		'	string s = f"{player.|formatField|}";',
		'	// player.|comment|',
		'	player.xPo|xPos|s = 1;',
		'	li|listUse|st[0] = null;',
		'}',
		'void |hookPlace|'
	].join('\n');
	var m = markers(source);
	var model = modelOf(m.text);

	has('this. lists a field', model.completions(m.at.thisDot), 'ticks');
	has('parameter members', model.completions(m.at.objDot), 'xPos');
	has('auto inferred from indexing', model.completions(m.at.autoDot), 'creatorID');
	has('own member in a method', model.completions(m.at.member), 'ticks');
	has('local of an API type', model.completions(m.at.playerDot), 'xPos');
	hasNot('accessors are properties', model.completions(m.at.playerDot), 'get_xPos');
	hasNot('no operators', model.completions(m.at.playerDot), 'opAssign');
	has('indexed accessor', model.completions(m.at.indexed), 'xPos');
	has('element of an array', model.completions(m.at.arrayElement), 'xPos');
	has('enum values of a namespace', model.completions(m.at.scope), 'SMALL');
	has('in a field of a format string', model.completions(m.at.formatField), 'xPos');
	equal('nothing in a comment', model.completions(m.at.comment), null);
	has('hooks where a function can be declared', model.completions(m.at.hookPlace), 'onLevelLoad');

	var signatures = model.signatures(m.at.call);
	check('signature of jjDebug', !!signatures && signatures.signatures[0].label.indexOf('jjDebug(') >= 0, JSON.stringify(signatures));
	equal('first argument', signatures && signatures.argument, 0);
	var signatures3 = model.signatures(m.at.call3);
	equal('argument after a string with a comma', signatures3 && signatures3.argument, 3);

	var hover = model.hover(m.at.xPos);
	check('hover of a property', !!hover && hover.declarations[0].indexOf('xPos') >= 0 && !!hover.doc, JSON.stringify(hover));
	var definition = model.definition(m.at.listUse);
	equal('definition of a global', definition && m.text.substring(definition.start, definition.end), 'list');
})();

// ---------------------------------------------------------------- model, native context

(function () {
	var source = [
		'#pragma target Resurrection',
		'class Counter { int n = 0; }',
		'mixin void Bump(Counter@ self, int by = 1) { self.n += by; }',
		'mixin string Label(const string &in self) { return "[" + self + "]"; }',
		'Counter c;',
		'void onLevelUpdate(float timeMult) {',
		'	c.|mixinDot|',
		'	c.Bump(|mixinCall|',
		'	"x".|stringDot|',
		'}',
		'|hookPlace|'
	].join('\n');
	var m = markers(source);
	var model = modelOf(m.text);
	equal('native context', model.scan.context, language.CONTEXT_RESURRECTION);
	has('mixin as a member', model.completions(m.at.mixinDot), 'Bump');
	has('field next to the mixin', model.completions(m.at.mixinDot), 'n');
	var signatures = model.signatures(m.at.mixinCall);
	check('mixin signature without the object', !!signatures && signatures.signatures[0].params.length === 1, JSON.stringify(signatures));
	has('native hooks', model.completions(m.at.hookPlace), 'onLevelLoad');
	hasNot('no JJ2+ hooks', model.completions(m.at.hookPlace), 'onMain');
	hasNot('no JJ2+ API', model.completions(m.at.hookPlace), 'jjDebug');
	void m.at.stringDot;
})();

// ---------------------------------------------------------------- the real scripts of the repository, nothing may throw

(function () {
	var roots = ['x64/Debug/Source', 'x64/Debug/Cache/Episodes'].map(function (p) { return path.join(__dirname, '..', '..', '..', '..', p); });
	var files = [];
	var collect = function (dir) {
		try {
			fs.readdirSync(dir).forEach(function (name) {
				var full = path.join(dir, name);
				if (fs.statSync(full).isDirectory()) {
					collect(full);
				} else if (/\.(j2as|asc)$/i.test(name)) {
					files.push(full);
				}
			});
		} catch (e) { /* not there */ }
	};
	roots.forEach(collect);
	if (files.length === 0) {
		console.log('SKIP: no level scripts next to the game in the repository');
		return;
	}
	var errors = [];
	var slowest = { file: null, ms: 0 };
	var symbols = 0;
	files.forEach(function (file) {
		var text = fs.readFileSync(file, 'latin1');
		try {
			var started = Date.now();
			var model = modelOf(text);
			var ms = Date.now() - started;
			if (ms > slowest.ms) {
				slowest = { file: path.basename(file), ms: ms };
			}
			symbols += model.scan.symbols.length;
			model.semanticTokens();
			// Every 97th character, a prime so the places differ from line to line
			for (var offset = 0; offset < text.length; offset += 97) {
				model.completions(offset);
				model.hover(offset);
				model.signatures(offset);
			}
		} catch (e) {
			errors.push(path.basename(file) + ': ' + (e && e.stack ? e.stack.split('\n').slice(0, 3).join(' ') : e));
		}
	});
	check('the ' + files.length + ' scripts of the repository analyzed without errors', errors.length === 0, errors.slice(0, 3).join(' || '));
	check('scanning a script is quick (slowest ' + slowest.file + ' ' + slowest.ms + ' ms)', slowest.ms < 1000);
	check('symbols found in the scripts (' + symbols + ')', symbols > files.length * 5);
})();

// ------------------------------------------------------------------ debugging

(function () {
	var debug = require('../src/debug.js');
	equal('level of an episode script', debug.levelOfScript(path.join('C:', 'Game', 'Cache', 'Episodes', 'Prince', 'Castle1.j2as')), 'prince/castle1');
	equal('level of a content script', debug.levelOfScript(path.join('C:', 'Game', 'Content', 'Episodes', 'secretf', '01_easter1.j2as')), 'secretf/01_easter1');
	equal('level of a source script', debug.levelOfScript(path.join('C:', 'Game', 'Source', 'ab24btl01.j2as')), 'ab24btl01');
	var gameDirectory = fs.mkdtempSync(path.join(require('os').tmpdir(), 'jazz2-level-test-'));
	fs.mkdirSync(path.join(gameDirectory, 'Cache', 'Episodes', 'hh17'), { recursive: true });
	fs.writeFileSync(path.join(gameDirectory, 'Cache', 'Episodes', 'hh17', 'hh17_Level00.j2l'), '');
	equal('episode of a converted source script', debug.levelOfScript(path.join(gameDirectory, 'Source', 'HH17_level00.j2as'), gameDirectory), 'hh17/hh17_level00');
	equal('unconverted source script', debug.levelOfScript(path.join(gameDirectory, 'Source', 'other.j2as'), gameDirectory), 'other');
	fs.rmSync(gameDirectory, { recursive: true, force: true });
	equal('no level of an include', debug.levelOfScript(path.join('C:', 'Scripts', 'helpers.asc')), null);
	equal('no level of a copy with dots', debug.levelOfScript(path.join('C:', 'Game', 'Source', '.x.vscode-jazz2-script-tmp.1.j2as')), null);
	equal('launch arguments', debug.launchArguments({ port: 29171, level: 'prince/castle1', args: ['/mute'] }).join(' '), '/script-debug:29171 /script-debug-wait /level prince/castle1 /mute');
	equal('launch arguments without a level', debug.launchArguments({}).join(' '), '/script-debug:29170 /script-debug-wait');
})();

var debugPorts = (async function () {
	var debug = require('../src/debug.js');
	var net = require('net');
	var missingGame = path.join(require('os').tmpdir(), 'jazz2-no-such-game-' + process.pid + '.exe');
	var port = await debug.freePort();
	check('a free port', port > 0);
	check('...is free', await debug.waitForFreePort(port, 500));
	var server = net.createServer();
	await new Promise(function (resolve) { server.listen(port, '127.0.0.1', resolve); });
	check('a port in use isn\'t free', !(await debug.waitForFreePort(port, 300)));
	var taken = await debug.startGame(missingGame, { port: port }, null);
	check('a launch on a port in use doesn\'t start the game', taken.process === null && /in use/.test(taken.error), taken.error);
	await new Promise(function (resolve) { server.close(resolve); });
	var config = {};
	var started = await debug.startGame(missingGame, config, null);
	check('a launch without a port picks a free one', started.process === null && config.port > 0 && started.port === config.port, JSON.stringify(started));
	equal('...and passes it to the game', debug.launchArguments(config)[0], '/script-debug:' + config.port);
})();

// ------------------------------------------------------------------ running the game

(function () {
	var tool = require('../src/tool.js');
	var directory = fs.mkdtempSync(path.join(require('os').tmpdir(), 'jazz2-tool-test-'));
	var withTools = path.join(directory, 'new.exe');
	fs.writeFileSync(withTools, 'MZ /script-api /script-check');
	var without = path.join(directory, 'old.exe');
	fs.writeFileSync(without, 'MZ');
	check('a game with /script-check', tool.probeTools(withTools).supported === true);
	check('a game without it', tool.probeTools(without).supported === false);
	check('a game that can\'t be read', tool.probeTools(path.join(directory, 'missing.exe')).supported === false);

	var script = path.join(directory, 'level.j2as');
	var copy = tool.writeTempCopy(script, 'x');
	equal('a copy of a script is next to it', path.dirname(copy), directory);
	check('...hidden, with the infix', path.basename(copy).indexOf('.level' + tool.TEMP_INFIX) === 0 && /\.j2as$/.test(copy), copy);
	var untitled = tool.writeTempCopy(null, 'x');
	check('a copy of an untitled script is in a directory of its own', path.basename(path.dirname(untitled)).indexOf('jazz2-script-') === 0 && /^untitled.*\.j2as$/.test(path.basename(untitled)), untitled);
	tool.removeTemp(untitled);
	check('...removed with it', !fs.existsSync(path.dirname(untitled)));
	equal('copies left behind are swept', tool.sweepStaleTemps([directory]), 1);
	check('...only them', fs.existsSync(withTools) && !fs.existsSync(copy));
	equal('one key for two spellings of a path', tool.pathKey(path.join(directory, 'sub', '..', 'level.j2as')), tool.pathKey(script));
	fs.rmSync(directory, { recursive: true, force: true });
})();

// ------------------------------------------------------------------ the API data

(function () {
	var generator = require('../tools/generate-api.js');
	var text = generator.formatApi(data);
	equal('the API data reads back as written', JSON.stringify(JSON.parse(text)), JSON.stringify(data));
	var entries = 0;
	Object.keys(data.contexts).forEach(function (name) {
		var context = data.contexts[name];
		['types', 'functions', 'variables', 'hooks'].forEach(function (list) {
			entries += (context[list] || []).length;
		});
	});
	check('one entry per line (' + text.split('\n').length + ' lines, ' + entries + ' entries)', text.split('\n').length > entries);
	check('api/api.json is written by generate-api.js', fs.readFileSync(path.join(__dirname, '..', 'api', 'api.json'), 'utf8').replace(/\r\n/g, '\n') === text);
})();

// ------------------------------------------------------------------ the modules shared with the shader extension

(function () {
	var harness = require('../../VSCodeTestSupport/harness.js');
	var differing = harness.differencesFromSibling(path.join(__dirname, '..'), 'VSCodeShaderExtension', ['src/process.js', 'src/validator.js']);
	if (differing === null) {
		console.log('SKIP: the shader extension isn\'t next to this one');
		return;
	}
	equal('the shared modules are the same as in the shader extension', differing.join(', '), '');
})();

debugPorts.catch(function (e) {
	check('the debug port tests ran', false, e && e.stack);
}).then(function () {
	console.log(passed + ' passed, ' + failed + ' failed');
	process.exit(failed === 0 ? 0 : 1);
});
