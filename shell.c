/*
 * ginsh - a small Unix shell.
 *
 * The loop is: print a prompt, read a line, split it on whitespace, then run
 * either a builtin or an external program.
 */
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <ftw.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define GINSH_TOK_BUFSIZE 64
#define GINSH_TOK_DELIM " \t\r\n\a"
#define GINSH_MAX_OPEN_DIRS 16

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

/* nftw callback: report a failure, but carry on with the rest of the tree. */
static int remove_entry(const char *path, const struct stat *st, int type,
                        struct FTW *ftw)
{
  (void)st;
  (void)type;
  (void)ftw;

  if (remove(path) != 0) {
    ginsh_perror(path);
  }
  return 0;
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
  } else if (nftw(path, remove_entry, GINSH_MAX_OPEN_DIRS,
                  FTW_DEPTH | FTW_PHYS) != 0) {
    ginsh_perror(path);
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
  if (!recursive && paths[0][0] == '-') {
    fprintf(stderr, "ginsh: rm: unknown option %s\n", paths[0]);
    return 1;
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

static int ginsh_loop(int interactive)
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
  int interactive = isatty(STDIN_FILENO);

  if (interactive) {
    /* Ctrl-C should stop the running program, not the shell. */
    signal(SIGINT, SIG_IGN);
    printf("\n\nSHELL BY ROKO DUGUM\n\n");
  }
  return ginsh_loop(interactive);
}
