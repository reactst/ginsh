/*
 * ginsh - a small Unix shell.
 *
 * The loop is: print a prompt, read a line, split it on whitespace, then run
 * either a builtin or an external program.
 */
#define _XOPEN_SOURCE 700

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define GINSH_TOK_BUFSIZE 64
#define GINSH_TOK_DELIM " \t\r\n\a"

/* True when a person is typing, rather than a file or pipe. */
static int interactive;

/* Builtins return 1 to keep the shell running and 0 to leave it. */
static int ginsh_cd(char **args);
static int ginsh_help(char **args);
static int ginsh_exit(char **args);
static int ginsh_echo(char **args);
static int ginsh_rm(char **args);

/* Name and function live side by side so the two can't get out of step. */
static const struct {
  const char *name;
  int (*func)(char **args);
} builtins[] = {
  {"cd", ginsh_cd},
  {"help", ginsh_help},
  {"exit", ginsh_exit},
  {"echo", ginsh_echo},
  {"rm", ginsh_rm},
};

#define GINSH_NUM_BUILTINS (sizeof(builtins) / sizeof(builtins[0]))

/* Print "ginsh: <what>: <reason for errno>". */
static void ginsh_perror(const char *what)
{
  fprintf(stderr, "ginsh: %s: %s\n", what, strerror(errno));
}

static int ginsh_cd(char **args)
{
  if (args[1] == NULL) {
    fprintf(stderr, "ginsh: expected argument to \"cd\"\n");
  } else if (chdir(args[1]) != 0) {
    ginsh_perror(args[1]);
  }
  return 1;
}

static int ginsh_help(char **args)
{
  (void)args;

  printf("ginsh\n");
  printf("Type program names and arguments, and hit enter.\n");
  printf("The following are built in:\n");
  for (size_t i = 0; i < GINSH_NUM_BUILTINS; i++) {
    printf("  %s\n", builtins[i].name);
  }
  printf("Use the man command for information on other programs.\n");
  return 1;
}

static int ginsh_exit(char **args)
{
  (void)args;
  return 0;
}

static int ginsh_echo(char **args)
{
  for (int i = 1; args[i] != NULL; i++) {
    printf("%s%s", i > 1 ? " " : "", args[i]);
  }
  printf("\n");
  return 1;
}

static int same_file(const struct stat *a, const struct stat *b)
{
  return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

/* Is dir the same directory as start, or one that contains it? */
static int contains(const struct stat *dir, const char *start)
{
  char path[PATH_MAX];
  struct stat here, below;
  int len = snprintf(path, sizeof(path), "%s", start);

  if (len < 0 || (size_t)len >= sizeof(path) || stat(path, &here) != 0) {
    return 0;
  }
  for (;;) {
    if (same_file(dir, &here)) {
      return 1;
    }
    below = here;
    if ((size_t)len + 4 > sizeof(path)) {
      return 0;
    }
    memcpy(path + len, "/..", 4);
    len += 3;
    if (stat(path, &here) != 0 || same_file(&here, &below)) {
      return 0; /* The root directory is its own parent. */
    }
  }
}

/* Never delete /, the home or current directory, or anything around them. */
static int is_protected(const struct stat *dir)
{
  const char *home = getenv("HOME");

  return contains(dir, "/") || contains(dir, ".") ||
         (home != NULL && contains(dir, home));
}

/* Ask before deleting a directory. Scripts can't answer, so don't ask them. */
static int confirm(const char *path)
{
  if (!interactive) {
    return 1;
  }

  char *answer = NULL;
  size_t size = 0;

  tcflush(STDIN_FILENO, TCIFLUSH); /* Don't take pasted text as the answer. */
  printf("rm: delete %s and everything in it? [y/N] ", path);
  fflush(stdout);
  int yes = getline(&answer, &size, stdin) != -1 &&
            (strcmp(answer, "y\n") == 0 || strcmp(answer, "yes\n") == 0);
  free(answer);
  return yes;
}

/*
 * Open a directory without following a symlink. Working from open directories
 * instead of path names means that nobody can redirect rm -r by swapping a
 * directory for a symlink while it runs.
 */
static int open_dir(int parent, const char *name)
{
  return openat(parent, name,
                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

/* Delete everything inside the directory fd, and close it. */
static void empty_dir(int fd)
{
  DIR *dir = fdopendir(fd);
  if (dir == NULL) {
    ginsh_perror("rm");
    close(fd);
    return;
  }

  struct dirent *entry;
  while ((entry = readdir(dir)) != NULL) {
    const char *name = entry->d_name;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
      continue;
    }

    int flags = 0;
    int child = open_dir(fd, name);
    if (child != -1) {
      empty_dir(child);
      flags = AT_REMOVEDIR;
    } else if (errno != ENOTDIR && errno != ELOOP) {
      ginsh_perror(name);
      continue;
    }
    if (unlinkat(fd, name, flags) != 0) {
      ginsh_perror(name);
    }
  }
  closedir(dir);
}

static void remove_dir(const char *path)
{
  struct stat st;
  int fd = open_dir(AT_FDCWD, path);

  if (fd == -1 || fstat(fd, &st) != 0) {
    ginsh_perror(path);
  } else if (is_protected(&st)) {
    fprintf(stderr, "ginsh: rm: refusing to remove %s\n", path);
  } else if (confirm(path)) {
    empty_dir(fd);
    if (rmdir(path) != 0) {
      ginsh_perror(path);
    }
    return;
  }
  if (fd != -1) {
    close(fd);
  }
}

static void remove_path(char *path, int recursive)
{
  /* Drop trailing slashes, so "rm -r link/" removes the link, not its target. */
  size_t len = strlen(path);
  while (len > 1 && path[len - 1] == '/') {
    path[--len] = '\0';
  }

  /* The base name is empty only for the root directory. */
  const char *slash = strrchr(path, '/');
  const char *base = slash ? slash + 1 : path;
  if (*base == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) {
    fprintf(stderr, "ginsh: rm: refusing to remove %s\n", path);
    return;
  }

  struct stat st;
  if (lstat(path, &st) != 0) {
    ginsh_perror(path);
  } else if (!S_ISDIR(st.st_mode)) {
    if (unlink(path) != 0) {
      ginsh_perror(path);
    }
  } else if (!recursive) {
    fprintf(stderr, "ginsh: rm: %s is a directory (use rm -r)\n", path);
  } else {
    remove_dir(path);
  }
}

/* rm [-r] path... */
static int ginsh_rm(char **args)
{
  int recursive = args[1] != NULL && strcmp(args[1], "-r") == 0;
  char **paths = args + 1 + recursive;

  if (*paths == NULL) {
    fprintf(stderr, "ginsh: usage: rm [-r] path...\n");
    return 1;
  }
  /* Check every argument before deleting anything. */
  for (char **path = paths; *path != NULL; path++) {
    if (**path == '-') {
      fprintf(stderr, "ginsh: rm: unexpected option %s\n", *path);
      return 1;
    }
  }
  for (; *paths != NULL; paths++) {
    remove_path(*paths, recursive);
  }
  return 1;
}

/* Run an external program and wait for it to finish. */
static int ginsh_launch(char **args)
{
  /* Otherwise the child inherits, and may repeat, our unwritten output. */
  fflush(stdout);

  pid_t pid = fork();
  if (pid < 0) {
    ginsh_perror("fork");
  } else if (pid == 0) {
    signal(SIGINT, SIG_DFL);
    execvp(args[0], args);
    ginsh_perror(args[0]);
    /* _exit, not exit: the parent's stdio buffers are not ours to clean up. */
    _exit(127);
  } else {
    while (waitpid(pid, NULL, 0) == -1) {
      if (errno != EINTR) {
        ginsh_perror("waitpid");
        break;
      }
    }
  }
  return 1;
}

static int ginsh_execute(char **args)
{
  if (args[0] == NULL) {
    return 1; /* An empty command was entered. */
  }

  for (size_t i = 0; i < GINSH_NUM_BUILTINS; i++) {
    if (strcmp(args[0], builtins[i].name) == 0) {
      return builtins[i].func(args);
    }
  }
  return ginsh_launch(args);
}

/*
 * Find shell syntax that ginsh doesn't have. Running such a line anyway would
 * turn it into plain arguments: "rm -r a && ls b" would delete b.
 * Returns the offending character, or 0.
 */
static char ginsh_unsupported(const char *line)
{
  const char *found = strpbrk(line, "&;|<>()\"'\\`");
  if (found != NULL) {
    return *found;
  }
  /* As in other shells, # is only special at the start of a word. */
  for (const char *c = line; *c != '\0'; c++) {
    if (*c == '#' && (c == line || strchr(GINSH_TOK_DELIM, c[-1]) != NULL)) {
      return '#';
    }
  }
  return 0;
}

/* Split line in place. The caller frees the array; tokens point into line. */
static char **ginsh_split_line(char *line)
{
  size_t capacity = 0, count = 0;
  char **tokens = NULL;
  char *token = strtok(line, GINSH_TOK_DELIM);

  for (;;) {
    if (count >= capacity) {
      capacity += GINSH_TOK_BUFSIZE;
      char **grown = realloc(tokens, capacity * sizeof(*tokens));
      if (grown == NULL) {
        fprintf(stderr, "ginsh: allocation error\n");
        exit(EXIT_FAILURE);
      }
      tokens = grown;
    }
    tokens[count++] = token;
    if (token == NULL) {
      return tokens;
    }
    token = strtok(NULL, GINSH_TOK_DELIM);
  }
}

static void ginsh_prompt(void)
{
  char cwd[PATH_MAX];

  printf("%s>", getcwd(cwd, sizeof(cwd)) != NULL ? cwd : "?");
  fflush(stdout);
}

static int ginsh_loop(void)
{
  char *line = NULL;
  size_t bufsize = 0;
  int running = 1;
  int result = EXIT_SUCCESS;

  while (running) {
    if (interactive) {
      ginsh_prompt();
    }
    if (getline(&line, &bufsize, stdin) == -1) {
      if (!feof(stdin)) {
        ginsh_perror("getline");
        result = EXIT_FAILURE;
      } else if (interactive) {
        printf("\n"); /* Ctrl-D: leave the terminal on a fresh line. */
      }
      break;
    }

    char bad = ginsh_unsupported(line);
    if (bad != 0) {
      fprintf(stderr, "ginsh: %c is not supported, nothing was run\n", bad);
      /* Later lines may depend on this one, so don't run those either. */
      if (!interactive) {
        result = 2;
        break;
      }
      tcflush(STDIN_FILENO, TCIFLUSH);
      continue;
    }

    char **args = ginsh_split_line(line);
    running = ginsh_execute(args);
    free(args);
  }

  free(line);
  return result;
}

int main(void)
{
  /* Banner and prompts are for people; keep them out of piped output. */
  interactive = isatty(STDIN_FILENO);

  if (interactive) {
    /* Ctrl-C should stop the running program, not the shell. */
    signal(SIGINT, SIG_IGN);
    printf("\n\nSHELL BY ROKO DUGUM\n\n");
  }
  return ginsh_loop();
}
