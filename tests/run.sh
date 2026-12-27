#!/bin/sh
# Feeds commands to ginsh on stdin and compares stdout+stderr.
# Usage: tests/run.sh path/to/ginsh
#
# Everything runs in a temporary directory. ginsh's rm really deletes, so only
# ever point it at paths that would be harmless to lose if a check failed.

shell=$(cd "$(dirname "${1:-./ginsh}")" && pwd)/$(basename "${1:-./ginsh}")
[ -x "$shell" ] || { echo "no such shell: $shell (run make first)" >&2; exit 1; }

tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 1
tmp=$(pwd -P)
failures=0

result() { # name, status
  if [ "$2" -eq 0 ]; then
    echo "ok   - $1"
  else
    echo "FAIL - $1"
    failures=$((failures + 1))
  fi
}

check() { # name, input (printf format), expected output, [exit status], [HOME]
  actual=$(printf "$2" | HOME=${5:-$HOME} "$shell" 2>&1)
  status=$?
  [ "$actual" = "$3" ] && [ "$status" -eq "${4:-0}" ]
  passed=$?
  result "$1" "$passed"
  [ "$passed" -eq 0 ] ||
    printf '  expected: %s\n  actual:   %s (exit %s)\n' "$3" "$actual" "$status"
}

exists() { [ -e "$2" ]; result "$1" $?; }
gone() { [ ! -e "$2" ] && [ ! -L "$2" ]; result "$1" $?; }

# Parsing and launching
check "runs external programs" 'expr 1 + 2\n' '3'
check "blank lines are ignored" '\n   \n\t\necho x\n' 'x'
check "last line needs no newline" 'echo x' 'x'
check "empty input" '' ''
check "output stays in order" 'echo a\nexpr 2\necho c\n' "a
2
c"
check "unknown command" 'nosuchcmd\necho next\n' "ginsh: nosuchcmd: No such file or directory
next"

printf 'echo a\nnosuchcmd\necho b\n' > script
actual=$("$shell" < script 2>/dev/null)
[ "$actual" = "a
b" ]
result "input from a file is read once" $?

many=$(awk 'BEGIN { for (i = 0; i < 1000; i++) printf "%sarg%d", (i ? " " : ""), i }')
check "1000 arguments" "echo $many\n" "$many"

# echo, help, exit
check "echo" 'echo  hello   world\n' 'hello world'
check "echo without arguments" 'echo\necho x\n' "
x"
check "echo does not interpret formats" 'echo %%s%%n\n' '%s%n'
check "exit stops the shell" 'exit\necho no\n' ''
[ "$(echo help | "$shell" | grep -c '^  ')" -eq 5 ]
result "help lists the builtins" $?

# cd
mkdir sub
check "cd" 'cd sub\npwd\n' "$tmp/sub"
check "cd without arguments" 'cd\n' 'ginsh: expected argument to "cd"'
check "cd to a missing directory" 'cd nope\n' 'ginsh: nope: No such file or directory'

# rm
touch one two
check "rm" 'rm one two\n' ''
gone "rm removed the first file" one
gone "rm removed the second file" two
check "rm without arguments" 'rm\n' 'ginsh: usage: rm [-r] path...'
check "rm -r without a path" 'rm -r\n' 'ginsh: usage: rm [-r] path...'
check "rm unknown option" 'rm -f x\n' 'ginsh: rm: unexpected option -f'
touch one
check "rm checks options first" 'rm one -r\n' 'ginsh: rm: unexpected option -r'
exists "nothing was removed before the bad option" one
check "rm a missing file" 'rm nope\n' 'ginsh: nope: No such file or directory'

mkdir -p tree/a/b keep
touch tree/file tree/a/b/.hidden keep/file
ln -s "$tmp/keep" tree/link
ln -s "$tmp/keep" link
check "rm keeps directories" 'rm tree\n' 'ginsh: rm: tree is a directory (use rm -r)'
exists "directory still there" tree/file
check "rm -r" 'rm -r tree/ link/\n' ''
gone "rm -r removed the tree" tree
gone "rm -r removed the symlink" link
exists "rm -r did not follow symlinks" keep/file

# Run from a nested directory, so that ".." is still inside $tmp.
mkdir -p outer/inner
touch outer/file outer/inner/file
check "rm -r refuses . and .." 'cd outer/inner\nrm -r . ..\n' "ginsh: rm: refusing to remove .
ginsh: rm: refusing to remove .."
exists "current directory was kept" outer/inner/file
exists "parent directory was kept" outer/file
check "rm -r refuses a parent by name" 'cd outer/inner\nrm -r ../../outer\n' \
  'ginsh: rm: refusing to remove ../../outer'
exists "named parent was kept" outer/file

mkdir -p homes/me
touch homes/me/file
check "rm -r refuses home and above" "rm -r homes/me homes\n" "ginsh: rm: refusing to remove homes/me
ginsh: rm: refusing to remove homes" 0 "$tmp/homes/me"
exists "home was kept" homes/me/file

# Unsupported syntax: the line is rejected, and so is the rest of the input
mkdir old photos
for line in 'rm -r old && ls photos' 'rm -r old ; ls photos' 'rm -r old # photos' \
  'rm -r old | cat photos' 'rm -r old > photos' 'rm -r "old" photos' \
  "rm -r 'old' photos" 'rm -r old\\ photos' 'rm -r `old` photos' 'rm -r (old) photos'; do
  printf '%s\nrm -r photos\n' "$line" | "$shell" 2>/dev/null
  [ $? -eq 2 ] && [ -d old ] && [ -d photos ]
  result "rejects: $line" $?
done
check "names the unsupported character" 'echo a;b\n' \
  'ginsh: ; is not supported, nothing was run' 2
check "# inside a word is fine" 'echo a#b\n' 'a#b'

echo
if [ "$failures" -ne 0 ]; then
  echo "$failures test(s) failed"
  exit 1
fi
echo "all tests passed"
