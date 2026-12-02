'use strict';

/**
 * Locating and running the offline ShaderCompiler executable.
 *
 * The tool is the extension's source of truth for diagnostics and for every transform preview: its
 * `--check`, `--hlsl`, `--cg`, `--vulkan`, `--msl` and `--essl100-check` modes print to stdout and write
 * nothing, so they are safe to run on an editor buffer. Diagnostics come from stderr in the three
 * shapes analysis.parseDiagnostics() knows.
 *
 * No `vscode` import here either - the caller passes plain paths and strings.
 */

var path = require('path');

var processes = require('./process.js');

var EXECUTABLE_NAME = (processes.IS_WINDOWS ? 'ShaderCompiler.exe' : 'ShaderCompiler');

/** Infix of the temporary copies this extension writes, also used to sweep up leftovers */
var TEMP_INFIX = '.vscode-death-shader-tmp.';

var temps = processes.temporaryCopies({ infix: TEMP_INFIX, directoryPrefix: 'death-shader-', extension: '.shader' });

/**
 * The places the executable normally lands, in priority order, for one workspace root:
 *   - the MSBuild output of the bundled ShaderCompiler.vcxproj (what GenerateAll.ps1 expects)
 *   - a CMake build tree at the repository root (`build`, `build-*`, ...)
 *   - the Visual Studio CMake integration's `out/build/<preset>` trees
 */
function candidatesForRoot(root) {
	var out = [];
	var toolDir = path.join(root, 'Sources', 'Utilities', 'ShaderCompiler');
	var configurations = ['Release', 'Debug'];
	var msbuildPlatforms = ['x64', 'ARM64EC', 'Win32', ''];
	var i, j;
	for (i = 0; i < msbuildPlatforms.length; i++) {
		for (j = 0; j < configurations.length; j++) {
			out.push(path.join(toolDir, msbuildPlatforms[i], configurations[j], EXECUTABLE_NAME));
		}
	}
	// A standalone `cmake -S Sources/Utilities/ShaderCompiler -B <dir>` tree, and the in-tree target
	var buildRoots = [];
	var rootEntries = processes.subdirectories(root);
	for (i = 0; i < rootEntries.length; i++) {
		var base = path.basename(rootEntries[i]);
		if (base === 'build' || base.indexOf('build') === 0 || base.indexOf('cmake-build') === 0) {
			buildRoots.push(rootEntries[i]);
		}
	}
	var outBuild = path.join(root, 'out', 'build');
	var presets = processes.subdirectories(outBuild);
	for (i = 0; i < presets.length; i++) {
		buildRoots.push(presets[i]);
	}
	for (i = 0; i < buildRoots.length; i++) {
		out.push(path.join(buildRoots[i], 'Utilities', 'ShaderCompiler', EXECUTABLE_NAME));
		for (j = 0; j < configurations.length; j++) {
			out.push(path.join(buildRoots[i], 'Utilities', 'ShaderCompiler', configurations[j], EXECUTABLE_NAME));
		}
		out.push(path.join(buildRoots[i], EXECUTABLE_NAME));
	}
	return out;
}

/**
 * Resolves the executable to use.
 * @param {string} configuredPath the `deathShader.compilerPath` setting ('' when unset)
 * @param {Array<string>} workspaceRoots absolute workspace folder paths
 * @returns {{path: string, origin: string}|{path: null, origin: string}}
 */
function locate(configuredPath, workspaceRoots) {
	var i;
	if (typeof configuredPath === 'string' && configuredPath.length !== 0) {
		// A relative setting must resolve against the workspace, never against the extension host's
		// working directory - the runs below pass an unrelated cwd, so a CWD-relative hit would break
		var explicit = [];
		if (path.isAbsolute(configuredPath)) {
			explicit.push(configuredPath);
		} else {
			for (i = 0; i < workspaceRoots.length; i++) {
				explicit.push(path.join(workspaceRoots[i], configuredPath));
			}
			explicit.push(path.resolve(configuredPath));
		}
		for (i = 0; i < explicit.length; i++) {
			if (processes.isExecutableFile(explicit[i])) {
				return { path: explicit[i], origin: 'the deathShader.compilerPath setting' };
			}
		}
		return { path: null, origin: "the deathShader.compilerPath setting ('" + configuredPath + "'), which does not name an executable file" };
	}

	for (i = 0; i < workspaceRoots.length; i++) {
		var candidates = candidatesForRoot(workspaceRoots[i]);
		for (var j = 0; j < candidates.length; j++) {
			if (processes.isExecutableFile(candidates[j])) {
				return { path: candidates[j], origin: 'a build output in the workspace' };
			}
		}
	}

	var onPath = processes.findOnPath([EXECUTABLE_NAME]);
	if (onPath !== null) {
		return { path: onPath, origin: 'PATH' };
	}
	return { path: null, origin: 'nothing - no build output found and no ShaderCompiler on PATH' };
}

/**
 * Runs the executable and resolves with its exit code and captured output. Never rejects: a failure to
 * spawn is reported through `error`, so the caller has one code path.
 * @param {string} executable
 * @param {Array<string>} args
 * @param {{cwd?: string, timeoutMs?: number}} [options]
 * @returns {Promise<{code: number, stdout: string, stderr: string, error: (string|null)}>}
 */
function run(executable, args, options) {
	var settings = options || {};
	return processes.run(executable, args, {
		cwd: settings.cwd,
		timeoutMs: (settings.timeoutMs === undefined ? 20000 : settings.timeoutMs),
		maxBuffer: 32 * 1024 * 1024,			// a --vulkan dump of a big shader is not small
		name: 'ShaderCompiler'
	});
}

/**
 * Writes @p text where the compiler can read it as a stand-in for a dirty buffer.
 *
 * A document with `#include` lines must be validated from a copy in its own directory, because the
 * compiler resolves include paths relative to the input file. Without includes the OS temp directory
 * is used instead, which keeps the source tree untouched.
 *
 * @param {string|null} originalPath the document's path, or null for an untitled buffer
 * @param {string} text
 * @param {boolean} needsSiblingDirectory
 * @returns {string} the temporary file's path (the caller must call removeTemp())
 */
function writeTempCopy(originalPath, text, needsSiblingDirectory) {
	return temps.write(originalPath, text, needsSiblingDirectory);
}

module.exports = {
	EXECUTABLE_NAME: EXECUTABLE_NAME,
	TEMP_INFIX: TEMP_INFIX,
	isExecutableFile: processes.isExecutableFile,
	candidatesForRoot: candidatesForRoot,
	locate: locate,
	run: run,
	writeTempCopy: writeTempCopy,
	removeTemp: temps.remove,
	sweepStaleTemps: temps.sweep
};
