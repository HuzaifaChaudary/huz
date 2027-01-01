# huz in your editor

Colours, comments and indentation for the files of huz. Take a copy of this repository, go into it, and then:

| editor | |
|---|---|
| **VS Code**, Cursor, VSCodium | `python3 editors/pack.py && code --install-extension build/huz.vsix` (or `cursor`, `codium`) |
| **Vim** | `mkdir -p ~/.vim/pack/huz/start && cp -R editors/vim ~/.vim/pack/huz/start/huz` |
| **Neovim** | `mkdir -p ~/.local/share/nvim/site/pack/huz/start && cp -R editors/vim ~/.local/share/nvim/site/pack/huz/start/huz` |
| **Emacs** | copy `editors/emacs/huz-mode.el` to `~/.emacs.d/lisp`, and add `(add-to-list 'load-path "~/.emacs.d/lisp")` and `(require 'huz-mode)` to your settings |
| **Sublime Text** | `python3 editors/pack.py`, then copy `build/huz.sublime-package` into `Installed Packages`, the folder next to the one that *Preferences, Browse Packages* opens |

Others that read TextMate grammars, as many editors and web pages do, can use [huz.tmLanguage.json](huz.tmLanguage.json).

In Vim and Neovim, `:make` checks the file and `:copen` lists the mistakes. In Emacs, `M-x compile` does both.
Where a block ends is nowhere else than in the indentation. So an editor cannot know it: the line after `ret`, `break` or
`continue` comes out by itself, others with the backspace key (Tab in Emacs).

Tried with Cursor 1.128, Vim 9.1, Neovim 0.9 and Emacs 29. Nobody has tried the files in Sublime Text yet.

## Change something

`huz.tmLanguage.json` is the grammar for VS Code, Sublime Text and others. `python3 tests/editors/run.py` colours every program of
this repository with it, and says when the compiler has got a new word that one of the files here does not know.
