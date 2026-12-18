# minishell-c

A small Unix shell written in C (POSIX), built as a learning project to
understand how a shell actually works under the hood: reading a line,
parsing it, and running programs with `fork`, `execvp` and `waitpid`.

## Features

- Prompt and line reading with `getline()` (works interactively and with
  piped input).
- Argument parsing with basic `'single'` and `"double"` quotes.
- Builtins: `cd`, `pwd`, `echo` (with `-n`), `help`, `history`, `exit`.
- In-memory command history (last 100 lines): `history` lists it and
  `!!` repeats the previous command.
- Variable expansion: `$HOME`, `${HOME}` and `$?` (exit status of the
  last command). No expansion inside `'single quotes'`, like bash.
- External commands found through `PATH` (`execvp`).
- Pipelines: `cmd1 | cmd2 | cmd3`.
- Redirections: `cmd > file` and `cmd < file` (they also work glued to a
  word, e.g. `echo hi>file`).

## Build and run

```sh
make
./minishell
```

Requires a POSIX system (Linux/macOS) and `gcc` (or any C11 compiler).

## Examples

```text
minishell$ echo hello world
hello world
minishell$ echo "hello   world" | tr a-z A-Z
HELLO   WORLD
minishell$ echo inside > out.txt
minishell$ cat < out.txt
inside
minishell$ ls | grep .c | wc -l
minishell$ echo -n "no newline"
no newlineminishell$ echo
minishell$ help
Builtins:
  cd [dir]     change directory (default: $HOME)
  ...
minishell$ history
   1  echo hello world
   2  history
minishell$ !!
   1  echo hello world
   2  history
   3  history
minishell$ echo $HOME
/home/you
minishell$ false
minishell$ echo $?
1
minishell$ cd /tmp
minishell$ pwd
/tmp
minishell$ exit
```

## How it works

1. **Tokenize** – the line is split into words and the operators
   `|`, `<`, `>`, honouring quotes.
2. **Parse** – tokens are grouped into commands separated by `|`, and
   redirections are pulled out of the argument list.
3. **Run** – a lone builtin runs in the shell process itself (`cd` has to
   change the shell's own directory). Everything else is executed by
   forking one child per command, wiring pipes between them with `dup2`,
   applying redirections, and calling `execvp`. The parent closes the
   pipe ends it does not use and waits for every child.

## Limitations

This is a study project, not a replacement for bash:

- No `&&`, `||`, `;`, background jobs (`&`), or job control.
- No globbing (`*.c`) or `~` expansion.
- No append redirection (`>>`) or stderr redirection (`2>`).
- History is in memory only (not saved to a file); no line editing
  or tab completion.
- Builtins do not run inside pipelines.
- Quoting is basic: no escape sequences inside quotes.
