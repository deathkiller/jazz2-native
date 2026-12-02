// Tests for the TextMate grammar (syntaxes/angelscript.tmLanguage.json), in two layers:
//
//   1. Structure - every `include` resolves, every repository entry is reachable, every capture index exists in its
//      pattern, every scope ends with the scope of this language. Needs nothing.
//   2. Tokenization by the engine of VS Code (vscode-textmate with Oniguruma), the only way to prove what a rule does:
//      fixtures, and every level script next to the game in the repository, which may end with no region left open.
//      Runs by the Electron of an installed VS Code (ELECTRON_RUN_AS_NODE=1, Code.exe as `node`), SKIP without it.
//
//     node test/run-grammar-tests.js

'use strict';

var fs = require('fs');
var path = require('path');

var harness = require('../../VSCodeTestSupport/harness.js');

var GRAMMAR_RELATIVE = 'syntaxes/angelscript.tmLanguage.json';
var grammarText = fs.readFileSync(path.join(__dirname, '..', GRAMMAR_RELATIVE), 'utf8');
var grammar = JSON.parse(grammarText);
var SUFFIX = '.angelscript.jazz2';

var checks = harness.createChecks(console.log);
var check = checks.check;

// ------------------------------------------------------------------ structure

var reachable = {};
harness.eachRule(grammar, function (node, where) {
	if (node.include) {
		var target = node.include;
		if (target.charAt(0) === '#') {
			check('include ' + target + ' resolves (' + where + ')', Object.prototype.hasOwnProperty.call(grammar.repository, target.substring(1)));
			reachable[target.substring(1)] = true;
		} else {
			check('include ' + target + ' is $self or this grammar (' + where + ')', target === '$self' || target === grammar.scopeName);
		}
	}
	['name', 'contentName'].forEach(function (key) {
		if (node[key]) {
			check('scope ' + node[key] + ' belongs to the language (' + where + ')', node[key].slice(-SUFFIX.length) === SUFFIX);
		}
	});
	[['match', 'captures'], ['begin', 'beginCaptures'], ['end', 'endCaptures']].forEach(function (pair) {
		if (node[pair[0]] && node[pair[1]]) {
			var groups = harness.captureCount(node[pair[0]]);
			Object.keys(node[pair[1]]).forEach(function (index) {
				check('capture ' + index + ' exists in ' + where, Number(index) <= groups, node[pair[0]]);
			});
		}
	});
	['match', 'begin', 'end'].forEach(function (key) {
		if (node[key]) {
			try {
				// Oniguruma is a superset for what's used here, only lookbehinds of a variable length would differ
				new RegExp(node[key]);
				checks.passed++;
			} catch (e) {
				check('pattern compiles: ' + where, false, e.message);
			}
		}
	});
});
Object.keys(grammar.repository).forEach(function (key) {
	check('#' + key + ' is used', reachable[key] === true);
});

// ------------------------------------------------------------------ tokenization

var FIXTURES = [
	{
		text: '#pragma target Resurrection\n#include "lib.asc"\n#if TARGET_WINDOWS\n#endif',
		expect: [
			['pragma', 1, 'keyword.control.directive.pragma'],
			['Resurrection', 1, 'constant.language.target'],
			['"lib.asc"', 2, 'string.quoted.include'],
			['TARGET_WINDOWS', 3, 'entity.name.function.preprocessor']
		]
	},
	{
		text: 'string s = f"Score: {player.score:05} {x=} {{lit}}";',
		expect: [
			['f', 1, 'storage.type.string.format'],
			['Score: ', 1, 'string.quoted.double.format'],
			['player', 1, 'meta.embedded.expression'],
			['05', 1, 'constant.other.format-spec'],
			['=', 1, 'keyword.operator.format-text'],
			['{{', 1, 'constant.character.escape.brace']
		]
	},
	{
		text: 'string s = f"{a ? "b" : "c"}"; int after = 1;',
		expect: [
			['b', 1, 'string.quoted.double'],
			['int', 1, 'storage.type.primitive']
		]
	},
	{
		text: 'mixin void Twice(Foo@ self, const string &in name) {}',
		expect: [
			['mixin', 1, 'storage.modifier.mixin'],
			['Twice', 1, 'entity.name.function'],
			['@', 1, 'keyword.operator.handle'],
			['&in', 1, 'storage.modifier.reference']
		]
	},
	{
		text: 'jjOBJ@ obj = jjObjects[0];\njjDebug("x");\nSTRING::SMALL;',
		expect: [
			['jjOBJ', 1, 'support.class.jj2plus'],
			['jjObjects', 1, 'support.variable.jj2plus'],
			['jjDebug', 2, 'support.function.jj2plus'],
			['STRING', 3, 'entity.name.namespace'],
			['SMALL', 3, 'constant.other.enum']
		]
	},
	{
		text: 'string h = """\n{not a field}\n""";\nint x = 0x1F + 1\'000 + 2.5f;',
		expect: [
			['{not a field}', 2, 'string.quoted.triple'],
			['0x1F', 4, 'constant.numeric.hex'],
			['1\'000', 4, 'constant.numeric'],
			['2.5f', 4, 'constant.numeric']
		]
	},
	{
		text: 'class Foo : Bar { int n { get const { return 1; } set { } } }',
		expect: [
			['Foo', 1, 'entity.name.type.class'],
			['get', 1, 'storage.modifier.accessor'],
			['set', 1, 'storage.modifier.accessor']
		]
	}
];

function tokenizeText(compiled, engine, text) {
	var lines = text.split(/\r\n|\r|\n/);
	var stack = engine.textmate.INITIAL;
	var tokens = [];
	for (var i = 0; i < lines.length; i++) {
		var result = compiled.tokenizeLine(lines[i], stack);
		result.tokens.forEach(function (token) {
			tokens.push({ line: i + 1, text: lines[i].substring(token.startIndex, token.endIndex), scopes: token.scopes });
		});
		stack = result.ruleStack;
	}
	return { tokens: tokens, stack: stack };
}

function finish() {
	process.exit(checks.summary() === 0 ? 0 : 1);
}

var engine = harness.loadEngine();
if (!engine) {
	console.log('SKIP: tokenization (no vscode-textmate - run it by the Electron of VS Code, see the header)');
	finish();
} else {
	harness.loadGrammar(engine, grammarText, GRAMMAR_RELATIVE, grammar.scopeName).then(function (compiled) {
		FIXTURES.forEach(function (fixture, f) {
			var tokens = tokenizeText(compiled, engine, fixture.text).tokens;
			fixture.expect.forEach(function (want) {
				// The same text can be on the line more times, one of them is enough
				var same = tokens.filter(function (t) { return t.line === want[1] && t.text === want[0]; });
				var found = same.filter(function (t) { return t.scopes.join(' ').indexOf(want[2] + SUFFIX) >= 0; })[0];
				check('fixture ' + f + ': ' + JSON.stringify(want[0]) + ' is ' + want[2], !!found,
					(same.length !== 0 ? same.map(function (t) { return t.scopes.join(' '); }).join(' | ') : '(no such token)'));
			});
		});

		// Every level script of the repository: nothing may stay open at the end of a file
		var roots = ['x64/Debug/Source', 'x64/Debug/Cache/Episodes', 'Docs/Scripting'].map(function (p) { return path.join(__dirname, '..', '..', '..', '..', p); });
		var files = [];
		var collect = function (dir) {
			try {
				fs.readdirSync(dir).forEach(function (name) {
					var full = path.join(dir, name);
					if (fs.statSync(full).isDirectory()) {
						collect(full);
					} else if (/\.(j2as|asc|as)$/i.test(name)) {
						files.push(full);
					}
				});
			} catch (e) { /* not there */ }
		};
		roots.forEach(collect);
		if (files.length === 0) {
			console.log('SKIP: no level scripts next to the game in the repository');
		} else {
			var open = [];
			files.forEach(function (file) {
				var result = tokenizeText(compiled, engine, fs.readFileSync(file, 'latin1'));
				// Back at the depth of the start, unless a comment of more lines is left open, which a file may end with
				if (result.stack.depth !== engine.textmate.INITIAL.depth) {
					var last = result.tokens[result.tokens.length - 1];
					if (!last || !/comment/.test(last.scopes.join(' '))) {
						open.push(path.basename(file) + ':' + (last ? last.line + ' ' + last.scopes.slice(1).join(' ') : '?'));
					}
				}
			});
			check('the ' + files.length + ' scripts of the repository end with no string left open', open.length === 0, open.slice(0, 5).join('; '));
		}
		finish();
	}).catch(function (e) {
		check('tokenization ran', false, e && e.stack);
		finish();
	});
}
