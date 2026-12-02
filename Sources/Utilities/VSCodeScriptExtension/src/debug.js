'use strict';

/**
 * Debugging of level scripts: the game itself is the debug adapter. Started with `/script-debug:<port>`, it listens on
 * 127.0.0.1 and speaks the Debug Adapter Protocol (see Sources/Jazz2/Scripting/ScriptDebugger.cpp), so VS Code only
 * connects to it. This file prepares the launch and waits for the port, without a `vscode` import.
 */

var childProcess = require('child_process');
var fs = require('fs');
var net = require('net');
var path = require('path');

var DEFAULT_PORT = 29170;

/**
 * The level of a script as `/level` takes it - `episode/level` for a script in `Episodes/<episode>` of `Cache` or
 * `Content`. A level of the original game in `Source` is converted into `Cache/Episodes/<episode>` of the game in
 * @p gameDirectory, its episode is looked up there; the bare name is looked up as `unknown/<name>` by the game.
 * @returns {string|null}
 */
function levelOfScript(scriptPath, gameDirectory) {
	if (!scriptPath) {
		return null;
	}
	var parts = path.resolve(scriptPath).split(/[\\/]+/);
	var file = parts[parts.length - 1];
	var dot = file.lastIndexOf('.');
	var name = (dot > 0 ? file.substring(0, dot) : file).toLowerCase();
	if (name.length === 0 || name.indexOf('.') >= 0) {
		return null;
	}
	if (parts.length >= 3 && parts[parts.length - 3].toLowerCase() === 'episodes') {
		return parts[parts.length - 2].toLowerCase() + '/' + name;
	}
	if (parts.length >= 2 && parts[parts.length - 2].toLowerCase() === 'source') {
		var episodes = (gameDirectory ? path.join(gameDirectory, 'Cache', 'Episodes') : null);
		var found = null;
		if (episodes) {
			try {
				fs.readdirSync(episodes).some(function (episode) {
					try {
						var hit = fs.readdirSync(path.join(episodes, episode)).some(function (entry) {
							return entry.toLowerCase() === name + '.j2l';
						});
						if (hit) {
							found = episode.toLowerCase() + '/' + name;
						}
						return hit;
					} catch (e) {
						return false;
					}
				});
			} catch (e) {
				// not converted yet
			}
		}
		return found || name;
	}
	return null;
}

/** Arguments of the game for a launch configuration */
function launchArguments(config) {
	var port = Number(config.port) || DEFAULT_PORT;
	var args = ['/script-debug:' + port, '/script-debug-wait'];
	if (typeof config.level === 'string' && config.level.length !== 0) {
		args.push('/level', config.level);
	}
	if (Array.isArray(config.args)) {
		config.args.forEach(function (arg) {
			args.push(String(arg));
		});
	}
	return args;
}

/** A port nothing listens on, as the system gives it */
function freePort() {
	return new Promise(function (resolve, reject) {
		var server = net.createServer();
		server.once('error', reject);
		server.listen(0, '127.0.0.1', function () {
			var port = server.address().port;
			server.close(function () {
				resolve(port);
			});
		});
	});
}

/** Resolves true once nothing listens on the port (a game may still be ending), false after @p timeoutMs */
function waitForFreePort(port, timeoutMs) {
	var started = Date.now();
	return new Promise(function (resolve) {
		function attempt() {
			var server = net.createServer();
			server.once('error', function () {
				if (Date.now() - started >= timeoutMs) {
					resolve(false);
				} else {
					setTimeout(attempt, 150);
				}
			});
			server.listen(port, '127.0.0.1', function () {
				server.close(function () {
					resolve(true);
				});
			});
		}
		attempt();
	});
}

/** Resolves true once something accepts connections on the port, false after @p timeoutMs */
function waitForPort(port, host, timeoutMs, isCancelled) {
	var started = Date.now();
	return new Promise(function (resolve) {
		function attempt() {
			if (isCancelled && isCancelled()) {
				resolve(false);
				return;
			}
			var socket = net.connect({ port: port, host: host });
			var done = false;
			function finish(connected) {
				if (done) {
					return;
				}
				done = true;
				socket.destroy();
				if (connected) {
					resolve(true);
				} else if (Date.now() - started >= timeoutMs) {
					resolve(false);
				} else {
					setTimeout(attempt, 150);
				}
			}
			socket.once('connect', function () {
				finish(true);
			});
			socket.once('error', function () {
				finish(false);
			});
			socket.setTimeout(1000, function () {
				finish(false);
			});
		}
		attempt();
	});
}

/**
 * Starts the game for a launch, resolves with the process once it listens for the debugger. Without `port` in
 * @p config a free one is picked and set there, a given one must be free first, so only this game answers on it.
 * The game takes only one editor, so the probe of the port must not be taken for it - the game closes a connection
 * without any DAP frame and accepts the next one.
 * @returns {Promise<{process: (ChildProcess|null), port: number, error: (string|null)}>}
 */
function startGame(executable, config, onOutput) {
	var given = Number(config.port) || 0;
	var portReady = (given > 0 ? waitForFreePort(given, 5000).then(function (free) {
		return (free ? given : 0);
	}) : freePort());
	return portReady.then(function (port) {
		if (port === 0) {
			return { process: null, port: given, error: 'port ' + given + ' is in use, another game may still be listening on it' };
		}
		config.port = port;
		return spawnGame(executable, config, port, onOutput);
	}, function (e) {
		return { process: null, port: given, error: 'no free port: ' + String(e && e.message ? e.message : e) };
	});
}

function spawnGame(executable, config, port, onOutput) {
	var args = launchArguments(config);
	var child;
	try {
		child = childProcess.spawn(executable, args, {
			cwd: config.cwd || path.dirname(executable),
			detached: false,
			windowsHide: false,
			stdio: ['ignore', 'pipe', 'pipe']
		});
	} catch (e) {
		return Promise.resolve({ process: null, port: port, error: String(e && e.message ? e.message : e) });
	}
	var exited = null;
	child.on('exit', function (code) {
		exited = code;
	});
	child.on('error', function (e) {
		exited = -1;
		if (onOutput) {
			onOutput(String(e && e.message ? e.message : e));
		}
	});
	if (onOutput) {
		child.stdout.on('data', function (data) {
			onOutput(String(data));
		});
		child.stderr.on('data', function (data) {
			onOutput(String(data));
		});
	}
	return waitForPort(port, '127.0.0.1', 20000, function () {
		return exited !== null;
	}).then(function (listening) {
		if (listening) {
			return { process: child, port: port, error: null };
		}
		if (exited === null) {
			child.kill();
		}
		return { process: null, port: port, error: (exited !== null ? 'the game ended (exit code ' + exited + ') before it listened for the debugger, it may be built without WITH_ANGELSCRIPT_DEBUGGER' : 'the game didn\'t listen on port ' + port + ' in 20 s') };
	});
}

module.exports = {
	DEFAULT_PORT: DEFAULT_PORT,
	levelOfScript: levelOfScript,
	launchArguments: launchArguments,
	freePort: freePort,
	waitForFreePort: waitForFreePort,
	waitForPort: waitForPort,
	startGame: startGame
};
