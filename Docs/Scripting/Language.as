// Documentation only, never compiled by the game

/** @page language Language extensions
@brief What scripts can use beyond the AngelScript language

The game compiles scripts with its own build of AngelScript, which adds a few things to the language. Scripts written
for JJ2+ compile the same as before, none of the additions changes the meaning of existing code.

@section language-format-strings Format strings

@code{.as}
string text = f"Score: {score}, {lives - 1} lives left";
jjDebug(f"{x=}, {y=}");                 // x=12, y=34
jjDebug(f"Time: {minutes:02}:{seconds:02}");
@endcode

A string literal prefixed with `f` is a format string. The expressions between braces are evaluated and written into
the string, numbers, booleans and strings as they would be added to a string with `+`. Any expression can be used,
also one with strings and calls, e.g. `f"{names[i] + "!"}"`.

- `{expr=}` writes the expression itself before its value, the spaces around `=` are kept
- `{expr:spec}` formats the value by a specification, the same as calling @ref format() with it, e.g. `{speed:.2}`
	for two decimal places, `{id:#x}` for hexadecimal or `{name:>12}` to align to the right
- `{{` and `}}` write a single brace
- `f"""..."""` is a format string over more lines, like a heredoc string

A value that is neither a number, a boolean nor a string is written by a function
`string format(T value, const string &in spec)`, which a script can declare for its own classes:

@code{.as}
class Point { int x, y; }
string format(const Point &in p, const string &in spec) { return f"({p.x}, {p.y})"; }

Point p;
jjDebug(f"Position: {p}");              // Position: (0, 0)
@endcode

@section language-mixins Mixin functions

@code{.as}
#pragma target Resurrection

mixin bool IsNear(ActorBase@ self, float x, float y, float distance = 32.0f) {
	return (self.X - x) * (self.X - x) + (self.Y - y) * (self.Y - y) < distance * distance;
}

// Called as if it was a method of the object
if (enemy.IsNear(playerX, playerY)) { ... }
@endcode

A global function declared with `mixin` can be called as a method of the object it takes as its first parameter, also
of a type of the game, which can't get new methods otherwise. It's found for the type of the parameter, the types
derived from it and the classes implementing it, if the type has no method or property of the same name itself. A mixin
function can still be called as an ordinary function. Mixin functions are available only to scripts with
`#pragma target Resurrection`, see @ref preprocessor-pragma, `mixin class` keeps its meaning everywhere.

@section language-hot-reload Hot reload

When a file of the level script, or a file it includes, is saved while the level runs, the game builds the script again
and the level continues with the new code, without being restarted:

- Changed functions, methods, constructors and anonymous functions run the new code from their next call, also those
	the game, objects or function handles hold
- Global variables and objects keep their values, so the state of the level stays as it was
- New global functions and global variables can be added, a new global variable is initialized right away
- A removed global function isn't found anymore, so a removed hook stops being called, but what still holds the
	function (e.g. a behavior of an object) keeps running its old code
- The in-game console shows whether the script was reloaded, or the first errors if it can't be compiled

A change of a class, an interface, an enum or a funcdef, or of the type of a global variable, can't be applied to a
running level, the console asks for a restart of the level then and the script keeps running the code it had.
Initializers of existing global variables don't run again. Hot reload is available in local games on Windows, Linux
and macOS, not in online multiplayer.

@section language-editor Editor support

The extension for Visual Studio Code in `Sources/Utilities/VSCodeScriptExtension` of the repository knows both APIs
with this reference, completes members and hooks, and reports the errors of a script as the game compiles it. The game
checks a script without starting with `/script-check <script> <output.json>`, and writes its whole API with
`/script-api <output.json>`, for other editors too.

@section language-debugger Debugger

Started with `/script-debug[:port]`, the game listens on `127.0.0.1` (port 29170 by default) for an editor that speaks
the Debug Adapter Protocol - the extension above does, so does any other DAP client that can connect to a port. Scripts
can then be stopped at breakpoints and where they raise an exception, stepped through line by line, and their
variables, the variables of the game and paths like `jjP.xPos` or `jjLocalPlayers[0].health` inspected. The output of
`jjDebug()` and of the compiler goes to the editor too. With `/script-debug-wait`, the game waits up to 15 seconds
for the editor to set its breakpoints, so even @ref onLevelLoad() can be stopped in. While a script is stopped, the
whole game waits. The debugger is available on Windows, Linux and macOS.
*/
