'use strict';

/**
 * Running the tool of an extension and the temporary copies of buffers it reads. The extensions in Sources/Utilities
 * keep identical copies of this file (their tests compare them), so no tool is named here and nothing imports `vscode`.
 */

var childProcess = require('child_process');
var fs = require('fs');
var os = require('os');
var path = require('path');

var IS_WINDOWS = (process.platform === 'win32');
var CASE_INSENSITIVE_PATHS = (IS_WINDOWS || process.platform === 'darwin');

/** A file that can be run - on Windows any file */
function isExecutableFile(candidate) {
	try {
		var stat = fs.statSync(candidate);
		if (!stat.isFile()) {
			return false;
		}
		if (!IS_WINDOWS) {
			fs.accessSync(candidate, fs.constants.X_OK);
		}
		return true;
	} catch (e) {
		return false;
	}
}

/** Subdirectories of @p parent, or [] when it can't be read */
function subdirectories(parent) {
	try {
		return fs.readdirSync(parent).map(function (name) {
			return path.join(parent, name);
		}).filter(function (full) {
			try {
				return fs.statSync(full).isDirectory();
			} catch (e) {
				return false;
			}
		});
	} catch (e) {
		return [];
	}
}

/** The first `<PATH entry>/<one of names>` that @p accept (isExecutableFile() by default) takes, or null */
function findOnPath(names, accept) {
	var entries = (process.env.PATH || process.env.Path || '').split(path.delimiter);
	for (var i = 0; i < entries.length; i++) {
		if (entries[i].length === 0) {
			continue;
		}
		for (var j = 0; j < names.length; j++) {
			var candidate = path.join(entries[i], names[j]);
			if ((accept || isExecutableFile)(candidate)) {
				return candidate;
			}
		}
	}
	return null;
}

/** Resolves with {code, stdout, stderr, error, timedOut}, never rejects; a failed start or a timeout is in `error` */
function run(executable, args, options) {
	var settings = options || {};
	var name = settings.name || path.basename(executable);
	var timeout = (settings.timeoutMs === undefined ? 30000 : settings.timeoutMs);
	return new Promise(function (resolve) {
		var child;
		try {
			child = childProcess.execFile(executable, args, {
				cwd: settings.cwd,
				timeout: timeout,
				maxBuffer: settings.maxBuffer || 8 * 1024 * 1024,
				windowsHide: true
			}, function (error, stdout, stderr) {
				var code = 0;
				var message = null;
				var timedOut = false;
				if (error) {
					// A process killed on Windows has an exit code too, so the timeout is told by `killed`
					if (error.killed === true && typeof error.code !== 'string') {
						code = -1;
						timedOut = true;
						message = name + ' timed out after ' + timeout + ' ms';
					} else if (typeof error.code === 'number') {
						code = error.code;
					} else {
						code = -1;
						message = String(error.message || error);
					}
				}
				resolve({ code: code, stdout: String(stdout || ''), stderr: String(stderr || ''), error: message, timedOut: timedOut });
			});
		} catch (e) {
			resolve({ code: -1, stdout: '', stderr: '', error: String(e && e.message ? e.message : e), timedOut: false });
			return;
		}
		if (!child) {
			resolve({ code: -1, stdout: '', stderr: '', error: 'could not start ' + name, timedOut: false });
		}
	});
}

/** The temporary copies of buffers for a tool, named with @p kind.infix so leftovers can be swept up */
function temporaryCopies(kind) {
	return {
		/** Writes a copy next to the original (its #include lines resolve) or into a new temp directory */
		write: function (originalPath, text, nextToOriginal) {
			var extension = (originalPath ? path.extname(originalPath) : '') || kind.extension;
			var base = (originalPath ? path.basename(originalPath, extension) : 'untitled');
			var sibling = !!(nextToOriginal && originalPath);
			var directory = (sibling ? path.dirname(originalPath) : fs.mkdtempSync(path.join(os.tmpdir(), kind.directoryPrefix)));
			var target = path.join(directory, (sibling ? '.' : '') + base + kind.infix + process.pid + extension);
			fs.writeFileSync(target, text, { encoding: 'utf8' });
			return target;
		},

		/** Deletes a copy and the directory write() made for it. Never throws. */
		remove: function (tempPath) {
			if (typeof tempPath !== 'string' || tempPath.length === 0) {
				return;
			}
			try {
				fs.unlinkSync(tempPath);
			} catch (e) {
				// already gone
			}
			var directory = path.dirname(tempPath);
			if (path.basename(directory).indexOf(kind.directoryPrefix) === 0) {
				try {
					fs.rmdirSync(directory);
				} catch (e) {
					// not empty or already gone
				}
			}
		},

		/** Removes the copies of an earlier session from @p directories, only files with the infix; returns how many */
		sweep: function (directories) {
			var removed = 0;
			directories.forEach(function (directory) {
				var names;
				try {
					names = fs.readdirSync(directory);
				} catch (e) {
					return;
				}
				names.forEach(function (name) {
					if (name.indexOf(kind.infix) >= 0) {
						try {
							fs.unlinkSync(path.join(directory, name));
							removed++;
						} catch (e) {
							// leave it
						}
					}
				});
			});
			return removed;
		}
	};
}

/** A path as a key of a map, the same for every spelling of one file where the file system ignores case */
function pathKey(file) {
	var normalized = path.normalize(path.resolve(file));
	return (CASE_INSENSITIVE_PATHS ? normalized.toLowerCase() : normalized);
}

function samePath(a, b) {
	return (!!a && !!b && pathKey(a) === pathKey(b));
}

module.exports = {
	IS_WINDOWS: IS_WINDOWS,
	isExecutableFile: isExecutableFile,
	subdirectories: subdirectories,
	findOnPath: findOnPath,
	run: run,
	temporaryCopies: temporaryCopies,
	pathKey: pathKey,
	samePath: samePath
};
