# Contributing to Jazz² Resurrection

## The Critical Rule

**You must understand the code you submit.** Before opening a pull request, you
should be able to explain, in your own words and without the help of AI tools,
what your changes do and how they affect the rest of the game. If you can't,
the changes are not ready to be submitted.

Writing code with AI is fine, and so is using it to learn. Keep questioning an
agent with access to the codebase until you understand the changes, their side
effects and their edge cases.

## Use of AI

AI-assisted contributions are welcome if you did the work of understanding them. Say in the pull request which
tool you used and for what.

Pull requests that are mostly generated, untested or not understood by their author will be closed without review.
Repeated ones may lead to a block.

## Reporting Bugs and Suggesting Features

Search the [existing issues](https://github.com/deathkiller/jazz2-native/issues) first, then open a new one using
the template. For questions, join us on [Discord](https://discord.gg/Y7SBvkD).

## Pull Requests

* Open an issue before any large change, so we can agree on the approach first.
* Keep it small and focused, with one topic per pull request.
* [Build it](https://de4th.dev/jazz2/docs/building.html), test it in the game, and say on which platform.
* Follow the style of the surrounding code. Formatting rules are in `.editorconfig`.
* Mass refactoring, rewrites and conversions to other programming languages are not accepted.

Every contribution is appreciated, but not every one can be merged. Maintainers have the final say on what becomes part
of the game and may decline any pull request at their discretion, even a well-made one, and may not always be able to
give a detailed reason.

Maintainers don't have to open an issue first or disclose their use of AI.

## Translations

**You must understand the language you translate to.** AI and machine translation can help with a draft, but you
have to read every text you add or change and correct it yourself. Having it checked only by another AI tool is
not enough. If you don't know the language well enough to spot a wrong or unnatural translation, please leave it
to someone who does.

Translations are in `Content/Translations`, one `.po` file per language:

* **To update a translation,** edit its `.po` file, for example in [Poedit](https://poedit.net/). Change only texts
  that are missing, wrong or unnatural, and keep the terms already used in the translation.
* **To create a translation,** copy the `.po` file of another language, name it after the code of the new one (for
  example `sv.po` or `pt_BR.po`), set the language and plural forms in its header, and replace all translated texts.
  It doesn't have to be complete, texts left empty are shown in English.
* Keep placeholders such as `{}`, formatting codes and line breaks as they are in the original text.
* Compile the `.po` file to a `.mo` file, which is the one the game reads, and include both in the pull request.
* Select the language in the game and check that the texts fit and make sense where they are shown.
* Say in the pull request how well you know the language, and whether you used AI or machine translation.

## License

Contributions are licensed under the [GNU General Public License v3.0](./LICENSE). Submit only code and assets you
have the right to share, and never include files from the original game.