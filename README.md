# ginsh

It's a shell. A small one, in a single C file, that started as a college
project in 2023.

It reads a line, splits it into words, and either runs a builtin or launches
the program you named. That makes it a compact example of how `fork`, `exec`
and `wait` fit together.

```
$ ./ginsh

SHELL BY ROKO DUGUM

/home/you/ginsh>echo hello there
hello there
/home/you/ginsh>cd /usr
/usr>expr 6 * 7
42
/usr>exit
```

## Build and run

You need a C compiler, `make` and a Unix-like system. There are no other
dependencies. It has been tested on Linux.

```bash
make run
```

| Command      | What it does                        |
| ------------ | ----------------------------------- |
| `make`       | Builds `./ginsh`                    |
| `make run`   | Builds it and starts the shell      |
| `make test`  | Builds it and runs the test script  |
| `make clean` | Deletes the binary                  |

You can also pipe commands in. The banner and prompt are left out when input
doesn't come from a terminal:

```bash
echo "echo hello" | ./ginsh
```

## Builtins

| Command             | What it does                                      |
| ------------------- | ------------------------------------------------- |
| `cd <dir>`          | Changes directory                                 |
| `echo [words...]`   | Prints its arguments                              |
| `rm [-r] <path...>` | Deletes files, or whole directories with `-r`     |
| `help`              | Lists the builtins                                |
| `exit`              | Leaves the shell (Ctrl-D works too)               |

Anything else is looked up on your `PATH`. Ctrl-C stops the running program and
leaves the shell open.

> [!WARNING]
> `rm` really deletes things. In a terminal it asks before deleting a directory,
> but not before deleting a file, and it never asks when commands are piped in.

`rm` refuses `/`, your home directory, the current directory, and any directory
that contains one of those. It removes symlinks without following them.

## What it doesn't do

Words are split on whitespace and nothing else. A line using any of the
following is rejected without running, because treating it as plain words could
do something you didn't mean. Piped input stops there, with exit status 2.

- quotes, backslashes and backticks
- pipes, redirection, `&&`, `;`, `&` and parentheses
- `#` comments

Wildcards and variables aren't expanded either: `*` and `$HOME` are passed along
as they are. There are no background jobs, history or line editing.

ginsh isn't a sandbox. It can run any program you can, so don't use it to limit
what someone is able to do.

## How it works

Everything is in [`shell.c`](shell.c):

1. `ginsh_loop` prints the prompt and reads a line.
2. `ginsh_unsupported` rejects lines with syntax ginsh doesn't have, and
   `ginsh_split_line` cuts the rest into words.
3. `ginsh_execute` checks the `builtins` table, and runs the match if there is one.
4. Otherwise `ginsh_launch` forks, the child calls `execvp`, and the parent
   waits for it to finish.

`cd` and `exit` have to be builtins, because a child process can't change its
parent's directory or end its parent's loop.

To add a builtin, write a function that takes `char **args` and returns `1`
(return `0` to quit the shell), then add it to the `builtins` table. Tests are
in [`tests/run.sh`](tests/run.sh).

## Credits

The structure follows Stephen Brennan's
[Write a Shell in C](https://brennan.io/2015/01/16/write-a-shell-in-c/) tutorial.

## License

[MIT](LICENSE)
