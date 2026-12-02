# Jazz² Resurrection Scripts — Visual Studio Code extension

Editor support for the AngelScript level scripts of Jazz² Resurrection (`.j2as`, `.asc`): highlighting, completion,
hovers with the documentation of the API, signature help, go to definition, an outline, `#include` links,
**diagnostics from the compiler of the game itself** and a **debugger** served by the game. Both APIs are known — the JJ2+ one, and the native one a script
switches to with `#pragma target Resurrection` — and the extension follows the `#pragma` of each script.

There is no build step and no npm dependency — the extension is plain CommonJS JavaScript that the VS Code extension
host runs directly, like the [shader extension](../VSCodeShaderExtension/README.md) next to it.

## Installing

**From the tree.** Open this directory in VS Code and press <kbd>F5</kbd>, a second window opens with the extension
loaded and the repository as its workspace. Or symlink/copy the directory into your extensions folder and restart:

| Platform | Extensions folder |
| --- | --- |
| Windows | `%USERPROFILE%\.vscode\extensions\jazz2-angelscript` |
| Linux, macOS | `~/.vscode/extensions/jazz2-angelscript` |

**As a `.vsix`** (needs Node, only for packaging):

```
npx @vscode/vsce package
code --install-extension jazz2-angelscript-1.0.0.vsix
```

## What it does

### Completion, hovers, signature help

The extension reads the declarations of the script and of the files it includes (classes, functions, variables,
parameters and locals with the range they are visible in) and resolves the type of an expression before `.`, so
`jjObjects[obj.creatorID].` offers the members of `jjOBJ`, `jjPlayers[0].` those of `jjPLAYER`, and `auto x = …`
takes the type of what it's initialized with. `NS::` offers the values of the enums in a namespace (`STRING::`,
`GAME::`). Accessors (`get_x`/`set_x`) are properties, as in scripts. Where a function can be declared, the hooks the
script doesn't define yet are offered with their signature (`onMain`, `onPlayer`, `onLevelLoad`, …), those of the
API of the script.

Hovers show the declaration and the documentation of the API, taken from the same comments the scripting reference
is generated from. Signature help covers functions, methods, constructors and the overloads of each.

The extensions of the language the game adds are understood as well: format strings (`f"{x}"`, `{x=}`,
`{x:spec}` — completion works between the braces) and, with `#pragma target Resurrection`, mixin functions, which
are offered as members of the type of their first parameter.

### Diagnostics

The game compiles the script when it's opened and saved (or while typing, see the settings) — the same compiler,
API, includes and `#if` symbols as a level uses, so what the editor reports is exactly what the game would say:

```
Jazz2 /script-check <script> <output.json>
```

It doesn't start the game, it takes a fraction of a second. Errors in included files are reported on those files,
together with what the checks of the other open scripts report there. The game is looked for above the script first (a
level script usually sits in `Cache/Episodes` or `Source` of the game), then in the build outputs of the workspace
(`x64/Release`, `x64/Debug`, `build*`) and on `PATH`; the status bar shows which API the script uses and whether the
game was found, a click shows where. Set `jazz2Script.gamePath` if it isn't found. A build of the game without
`/script-check` (an older one, or one without AngelScript) isn't run, the extension tells it once per build. The game
is only run in trusted workspaces.

### Debugging

Breakpoints, stepping (over, into, out), pause, the call stack, variables and watches, and stopping where a script
raises an exception. The game is the debug adapter itself: started with `/script-debug[:port]` it listens on
`127.0.0.1` (port `29170` by default) and speaks the Debug Adapter Protocol, so nothing else runs in between.

Press <kbd>F5</kbd> in a level script without a `launch.json`, the game starts with the level of the script and waits
until the breakpoints are set. Or add a configuration:

```json
{
	"type": "jazz2-angelscript",
	"request": "launch",
	"name": "Debug level script",
	"level": "${file}"
}
```

| Attribute | |
| --- | --- |
| `program` | The game, empty to use the one the diagnostics use |
| `level` | `episode/level`, or `${file}` to take it from a script in `Cache/Episodes`, `Content/Episodes` or `Source` - only debug builds of the game start a level from the command line |
| `args` | More arguments for the game |
| `port` | Port the game listens on, a free one by default |
| `cwd` | Working directory, the folder of the game by default |

`"request": "attach"` with a `port` connects to a game that's already running with `/script-debug`. Ending a launched
session ends the game, detaching from an attached one lets it go on.

The scopes of a stopped script are its locals, `this`, the globals of the script and the globals of the game - the
accessors of the API (`jjP`, `jjGameTicks`) included, and members of objects of the game are read through their
`get_` accessors. Watches and hovers take paths like `jjP.xPos`, `values[2]` or `jjLocalPlayers[0].health`. The
messages of `jjDebug()`, `print()` and of the compiler go to the Debug Console.

While a script is stopped, the whole game waits - everything runs on the main thread. In release builds, scripts carry
the information about lines only when the game was started with `/script-debug`, so the debugger costs nothing
otherwise. Scripts that a hot reload changed can be debugged right away. The game must be built with
`NCINE_WITH_ANGELSCRIPT_DEBUGGER`, on by default on Windows, Linux and macOS.

### Highlighting

A self-contained TextMate grammar: AngelScript, the preprocessor of the game (`#include`, `#pragma target
Resurrection`, `#if` symbols), format strings with highlighted fields and specifications, heredoc strings, `mixin`,
and the conventions of the JJ2+ API (`jjOBJ`, `jjDebug(`, `STRING::SMALL`). Semantic highlighting adds what a grammar
can't know: which names are types, functions, enum values and namespaces of the API or of the script.

## Settings

| Setting | Default | |
| --- | --- | --- |
| `jazz2Script.gamePath` | `""` | The game or its folder, empty to look for it |
| `jazz2Script.api.fromGame` | `true` | Read the API from the game once per build of it, so it matches exactly |
| `jazz2Script.validate.enable` | `true` | Diagnostics from the game |
| `jazz2Script.validate.run` | `onSave` | `onType` checks while typing too, from a copy next to the script |
| `jazz2Script.validate.delay` | `600` | Pause of typing before a check, in milliseconds |
| `jazz2Script.timeout` | `30000` | Time the game may take, in milliseconds |
| `jazz2Script.semanticHighlighting` | `true` | Colors by what names are |

Commands: **Check Script Now**, **Read Script API from the Game** and **Show Game Used for Checks**.

## The API data

`api/api.json` is the API the extension knows without the game: what the game registers for both contexts, written
by the game itself, with the documentation merged in. Regenerate it after the API changes:

```
node tools/generate-api.js --game ../../../x64/Release/Jazz2.exe
```

The game writes the API with `/script-api <file>` (see `LevelScriptLoader::WriteScriptApi()` in
`Sources/Jazz2/Scripting/LevelScriptTools.cpp`), the generator then adds the Doxygen comments above the `Register*`
calls in `Sources/Jazz2/Scripting` — or of the C++ symbol they bind, declared in a header — and the hooks of JJ2+
marked with `@callback` in `Docs/Scripting`. It's written one entry per line, so a regeneration changes only the lines
of what changed. When the extension finds a newer game, it reads the API from it and keeps the documentation of the
bundled one.

## Layout

| File | |
| --- | --- |
| `src/extension.js` | Adapts everything below to the `vscode` API — the only file that imports it |
| `src/model.js` | Types of expressions, members, scopes; completion, hover, signature and definition results |
| `src/analysis.js` | Declarations of a script, includes, the expression before the cursor, the call it's in |
| `src/api.js` | The API index: types, members, accessors, namespaces, enums |
| `src/language.js` | Keywords, primitive types, the preprocessor and the extensions of the language |
| `src/tool.js` | Finding and running the game |
| `src/process.js` | Running a tool, temporary copies of buffers - the same file as in the shader extension |
| `src/validator.js` | When documents are checked - the same file as in the shader extension |
| `src/debug.js` | Starting the game for a debug session, the level of a script |
| `tools/generate-api.js` | Generates `api/api.json` |

## Tests

```
node test/run-tests.js            # analysis, API and model, also over every script in x64/Debug
node test/run-grammar-tests.js    # grammar structure, and tokenization by the TextMate engine of VS Code
node test/run-provider-tests.js   # the providers against a mock vscode, diagnostics against the built game
```

Without Node, the Electron of an installed VS Code runs them too: set `ELECTRON_RUN_AS_NODE=1` and use `Code.exe` in
place of `node`. The tokenization tests need it anyway, the TextMate engine is taken from VS Code.
