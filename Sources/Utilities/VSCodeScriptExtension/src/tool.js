'use strict';

/**
 * Locating and running the game for the two tools it has for editors: `/script-check <script> <output>` compiles a
 * script as a level would, without starting the game, and writes the messages of the compiler as JSON, and
 * `/script-api <output>` writes the API it registers for scripts (see LevelScriptLoader::CheckScript() and
 * WriteScriptApi() in Sources/Jazz2/Scripting/LevelScriptTools.cpp).
 *
 * No `vscode` import either - the caller passes plain paths and strings.
 */

var fs = require('fs');
var os = require('os');
var path = require('path');

var processes = require('./process.js');

var EXECUTABLE_NAMES = (processes.IS_WINDOWS ? ['Jazz2.exe'] : ['jazz2', 'Jazz2']);

/** Infix of the temporary copies this extension writes, also used to sweep up leftovers */
var TEMP_INFIX = '.vscode-jazz2-script-tmp.';

var temps = processes.temporaryCopies({ infix: TEMP_INFIX, directoryPrefix: 'jazz2-script-', extension: '.j2as' });

/** The original game is a `Jazz2.exe` too, often in `Source` right next to a script - ours has `Content` beside it */
function isGameExecutable(candidate) {
	if (!processes.isExecutableFile(candidate)) {
		return false;
	}
	try {
		return fs.statSync(path.join(path.dirname(candidate), 'Content')).isDirectory();
	} catch (e) {
		return false;
	}
}

function executablesIn(directory) {
	return EXECUTABLE_NAMES.map(function (name) {
		return path.join(directory, name);
	});
}

/**
 * Where the game is expected, in priority order:
 *   - next to the script or above it - a level script usually sits in `Cache/Episodes` or `Source` of the game
 *   - the build outputs of the repository in the workspace (`x64/Release`, `x64/Debug`, CMake trees)
 */
function candidates(workspaceRoots, documentPath) {
	var out = [];
	if (documentPath) {
		var directory = path.dirname(documentPath);
		for (var up = 0; up < 8; up++) {
			out = out.concat(executablesIn(directory));
			var parent = path.dirname(directory);
			if (parent === directory) {
				break;
			}
			directory = parent;
		}
	}
	workspaceRoots.forEach(function (root) {
		out = out.concat(executablesIn(root));
		['Release', 'Debug'].forEach(function (configuration) {
			out = out.concat(executablesIn(path.join(root, 'x64', configuration)));
		});
		processes.subdirectories(root).forEach(function (dir) {
			var base = path.basename(dir);
			if (base.indexOf('build') === 0 || base.indexOf('cmake-build') === 0) {
				out = out.concat(executablesIn(dir), executablesIn(path.join(dir, 'Release')), executablesIn(path.join(dir, 'Debug')));
			}
		});
		processes.subdirectories(path.join(root, 'out', 'build')).forEach(function (dir) {
			out = out.concat(executablesIn(dir));
		});
	});
	return out;
}

/**
 * Resolves the game to run.
 * @param {string} configuredPath the `jazz2Script.gamePath` setting ('' when unset)
 * @param {Array<string>} workspaceRoots absolute workspace folder paths
 * @param {string|null} documentPath the script, the game is searched for above it too
 * @returns {{path: (string|null), origin: string}}
 */
function locate(configuredPath, workspaceRoots, documentPath) {
	var i;
	if (typeof configuredPath === 'string' && configuredPath.length !== 0) {
		var explicit = (path.isAbsolute(configuredPath) ? [configuredPath] : workspaceRoots.map(function (root) {
			return path.join(root, configuredPath);
		}));
		for (i = 0; i < explicit.length; i++) {
			if (processes.isExecutableFile(explicit[i])) {
				return { path: explicit[i], origin: 'the jazz2Script.gamePath setting' };
			}
			// A directory of the game is fine too
			var inside = executablesIn(explicit[i]).filter(processes.isExecutableFile);
			if (inside.length !== 0) {
				return { path: inside[0], origin: 'the jazz2Script.gamePath setting' };
			}
		}
		return { path: null, origin: "the jazz2Script.gamePath setting ('" + configuredPath + "'), which doesn't name the game" };
	}
	// The game the script lives in first, then the newest build of the workspace - an older one may lack the tools
	var above = candidates([], documentPath).filter(isGameExecutable);
	if (above.length !== 0) {
		return { path: above[0], origin: 'the folders above the script' };
	}
	var newest = null;
	var newestTime = -1;
	candidates(workspaceRoots, null).filter(isGameExecutable).forEach(function (candidate) {
		var time = fs.statSync(candidate).mtimeMs;
		if (time > newestTime) {
			newest = candidate;
			newestTime = time;
		}
	});
	if (newest !== null) {
		return { path: newest, origin: 'the newest build in the workspace' };
	}
	var onPath = processes.findOnPath(EXECUTABLE_NAMES, isGameExecutable);
	if (onPath !== null) {
		return { path: onPath, origin: 'PATH' };
	}
	return { path: null, origin: 'nothing - the game is neither above the script, in the workspace, nor on PATH' };
}

/** Whether the game has `/script-check` and `/script-api`, the switch is a literal in it: {supported, reason} */
function probeTools(executable) {
	try {
		return (fs.readFileSync(executable).indexOf('/script-check') >= 0
			? { supported: true, reason: null }
			: { supported: false, reason: 'it has no /script-check, it\'s older or built without AngelScript' });
	} catch (e) {
		return { supported: false, reason: 'it can\'t be read: ' + e.message };
	}
}

/** Runs the game in its directory, where it finds its `Content` and `Source` */
function run(executable, args, timeoutMs) {
	return processes.run(executable, args, { cwd: path.dirname(executable), timeoutMs: timeoutMs, name: 'the game' });
}

function tempOutput(kind) {
	return path.join(os.tmpdir(), 'jazz2-script-' + kind + '-' + process.pid + '-' + Date.now() + '-' + Math.floor(Math.random() * 1e6) + '.json');
}

function readJsonAndRemove(file) {
	try {
		var text = fs.readFileSync(file, 'utf8');
		return JSON.parse(text);
	} catch (e) {
		return null;
	} finally {
		try {
			fs.unlinkSync(file);
		} catch (e) {
			// never written
		}
	}
}

/**
 * Compiles a script with the game; `timedOut` is set when the game didn't end in time.
 * @returns {Promise<{result: ({context: string, success: boolean, messages: Array}|null), error: (string|null), timedOut: boolean}>}
 */
function check(executable, scriptPath, timeoutMs) {
	var output = tempOutput('check');
	return run(executable, ['/script-check', scriptPath, output], timeoutMs).then(function (outcome) {
		var result = readJsonAndRemove(output);
		if (result === null) {
			return { result: null, error: outcome.error || ('the game wrote no result (exit code ' + outcome.code + '), it may be too old for /script-check'), timedOut: outcome.timedOut };
		}
		return { result: result, error: null, timedOut: false };
	});
}

/** Writes the API of the game into a file, resolves with the parsed API or null and an error */
function dumpApi(executable, timeoutMs) {
	var output = tempOutput('api');
	return run(executable, ['/script-api', output], timeoutMs).then(function (outcome) {
		var result = readJsonAndRemove(output);
		return { result: result, error: (result === null ? (outcome.error || 'the game wrote no API (exit code ' + outcome.code + ')') : null), timedOut: (result === null && outcome.timedOut) };
	});
}

/**
 * Writes @p text next to the original, so its `#include` lines still find their files, as a stand-in for a buffer that
 * isn't saved. The caller must call removeTemp().
 */
function writeTempCopy(originalPath, text) {
	return temps.write(originalPath, text, true);
}

module.exports = {
	EXECUTABLE_NAMES: EXECUTABLE_NAMES,
	TEMP_INFIX: TEMP_INFIX,
	isGameExecutable: isGameExecutable,
	candidates: candidates,
	locate: locate,
	probeTools: probeTools,
	run: run,
	check: check,
	dumpApi: dumpApi,
	writeTempCopy: writeTempCopy,
	removeTemp: temps.remove,
	sweepStaleTemps: temps.sweep,
	pathKey: processes.pathKey,
	samePath: processes.samePath
};
