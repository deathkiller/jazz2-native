// What the tests of the VS Code extensions in Sources/Utilities share, loaded by its relative path; it requires nothing
// at load time, so a JS engine without `require` (gjs) can evaluate it too.

'use strict';

/** Counts checks, a failed one is printed by @p log; summary() prints the counts and returns the failed ones */
function createChecks(log) {
	var counts = { passed: 0, failed: 0 };
	counts.check = function (name, condition, extra) {
		if (condition) {
			counts.passed++;
		} else {
			counts.failed++;
			log('FAIL: ' + name + (extra !== undefined ? ' -- ' + extra : ''));
		}
	};
	counts.equal = function (name, actual, expected, extra) {
		counts.check(name, actual === expected, 'expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(actual) + (extra !== undefined ? ' -- ' + extra : ''));
	};
	counts.summary = function () {
		log(counts.passed + ' passed, ' + counts.failed + ' failed');
		return counts.failed;
	};
	return counts;
}

/** Calls @p visit with every rule of @p grammar and where it is, the root patterns and the repository alike */
function eachRule(grammar, visit) {
	var seen = [];
	var walk = function (node, where) {
		if (!node || typeof node !== 'object' || seen.indexOf(node) >= 0) {
			return;
		}
		seen.push(node);
		if (node.match || node.begin || node.include || node.name) {
			visit(node, where);
		}
		['patterns', 'captures', 'beginCaptures', 'endCaptures'].forEach(function (key) {
			var child = node[key];
			if (!child) {
				return;
			}
			Object.keys(child).forEach(function (k) {
				walk(child[k], where + '/' + key + '[' + k + ']');
			});
		});
	};
	(grammar.patterns || []).forEach(function (p, i) {
		walk(p, 'patterns[' + i + ']');
	});
	Object.keys(grammar.repository || {}).forEach(function (key) {
		walk(grammar.repository[key], '#' + key);
	});
}

/** Number of capturing groups of an Oniguruma pattern: a '(' outside a character class that doesn't open a '(?...' */
function captureCount(pattern) {
	var count = 0;
	var inClass = false;
	for (var i = 0; i < pattern.length; i++) {
		var c = pattern.charAt(i);
		if (c === '\\') {
			i++;
		} else if (inClass) {
			inClass = (c !== ']');
		} else if (c === '[') {
			inClass = true;
		} else if (c === '(' && pattern.charAt(i + 1) !== '?') {
			count++;
		}
	}
	return count;
}

/** The TextMate engine from npm, @p appDirectories (`resources/app`) or the VS Code running this as Node, or null */
function loadEngine(appDirectories) {
	if (typeof require !== 'function') {
		return null;
	}
	var fs = require('fs');
	var path = require('path');
	var roots = [null];
	var candidates = (appDirectories || []).filter(Boolean);
	// The app directory is next to the executable, or in the versioned directory a staged update leaves behind
	var near = path.dirname(process.execPath);
	var installs = [near];
	try {
		fs.readdirSync(near).forEach(function (entry) {
			installs.push(path.join(near, entry));
		});
	} catch (e) {
		// the npm path may still work
	}
	installs.forEach(function (install) {
		candidates.push(path.join(install, 'resources', 'app'));
	});
	candidates.forEach(function (app) {
		roots.push(path.join(app, 'node_modules.asar'));
		roots.push(path.join(app, 'node_modules'));
	});
	for (var r = 0; r < roots.length; r++) {
		try {
			var root = roots[r];
			var textmate = require(root === null ? 'vscode-textmate' : path.join(root, 'vscode-textmate'));
			var oniguruma = require(root === null ? 'vscode-oniguruma' : path.join(root, 'vscode-oniguruma'));
			var wasmCandidates = (root === null
				? [path.join(path.dirname(require.resolve('vscode-oniguruma')), 'onig.wasm')]
				: [path.join(root, 'vscode-oniguruma', 'release', 'onig.wasm'), path.join(root + '.unpacked', 'vscode-oniguruma', 'release', 'onig.wasm')]);
			for (var w = 0; w < wasmCandidates.length; w++) {
				try {
					return { textmate: textmate, oniguruma: oniguruma, wasm: fs.readFileSync(wasmCandidates[w]) };
				} catch (e) {
					// the next layout
				}
			}
		} catch (e) {
			// the next root
		}
	}
	return null;
}

/** Resolves with @p grammarText compiled by the engine from loadEngine(), as the grammar of @p scopeName */
function loadGrammar(engine, grammarText, relativePath, scopeName) {
	var wasm = engine.wasm;
	return engine.oniguruma.loadWASM(wasm.buffer.slice(wasm.byteOffset, wasm.byteOffset + wasm.byteLength)).then(function () {
		var registry = new engine.textmate.Registry({
			onigLib: Promise.resolve({
				createOnigScanner: function (sources) {
					return new engine.oniguruma.OnigScanner(sources);
				},
				createOnigString: function (s) {
					return new engine.oniguruma.OnigString(s);
				}
			}),
			loadGrammar: function () {
				return Promise.resolve(engine.textmate.parseRawGrammar(grammarText, relativePath));
			}
		});
		return registry.loadGrammar(scopeName);
	});
}

/** The files of @p names that differ from the sibling extension, line endings aside; null without the sibling */
function differencesFromSibling(extensionDirectory, siblingName, names) {
	var fs = require('fs');
	var path = require('path');
	var sibling = path.join(extensionDirectory, '..', siblingName);
	if (!fs.existsSync(sibling)) {
		return null;
	}
	var read = function (directory, name) {
		try {
			return fs.readFileSync(path.join(directory, name), 'utf8').replace(/\r\n/g, '\n');
		} catch (e) {
			return null;
		}
	};
	return names.filter(function (name) {
		var mine = read(extensionDirectory, name);
		return (mine === null || mine !== read(sibling, name));
	});
}

module.exports = {
	createChecks: createChecks,
	eachRule: eachRule,
	captureCount: captureCount,
	loadEngine: loadEngine,
	loadGrammar: loadGrammar,
	differencesFromSibling: differencesFromSibling
};
