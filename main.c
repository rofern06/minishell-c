/*
 * minishell - a small Unix shell written in C.
 *
 * What it does:
 *   - prints a prompt and reads a line with getline()
 *   - splits the line into commands separated by pipes (|)
 *   - parses arguments, honouring simple 'single' and "double" quotes
 *   - builtins: cd, pwd, exit (they must run in the shell process itself)
 *   - external commands run with fork() + execvp() + waitpid()
 *   - redirections:  > file   (stdout to file)   and   < file (stdin from file)
 *
 * It is a learning project, so the code favours clarity over completeness.
 * See README.md for the known limitations.
 */

#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_COMMANDS 16   /* max commands in one pipeline  */
#define MAX_ARGS     64   /* max arguments per command     */

/* One simple command: its argument vector plus optional redirections. */
typedef struct {
    char *argv[MAX_ARGS + 1];
    int argc;
    char *in_file;    /* file after '<', or NULL */
    char *out_file;   /* file after '>', or NULL */
} Command;

/*
 * Split a line into tokens. Whitespace separates tokens, but text inside
 * single or double quotes is kept together (the quotes are removed).
 * The operators |, < and > are always tokens of their own, even when
 * they touch other characters, e.g. "echo hi>file".
 *
 * Each token is a freshly allocated string; the caller frees them.
 * Returns the number of tokens, or -1 on an unterminated quote.
 */
static int tokenize(const char *line, char **tokens, int max_tokens)
{
    int n = 0;
    const char *p = line;

    while (*p && n < max_tokens) {
        while (*p == ' ' || *p == '\t' || *p == '\n')
            p++;
        if (*p == '\0')
            break;

        if (*p == '|' || *p == '<' || *p == '>') {
            tokens[n++] = strndup(p, 1);
            p++;
            continue;
        }

        /* Regular word, possibly containing quoted parts. */
        char buf[1024];
        size_t len = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' &&
               *p != '|' && *p != '<' && *p != '>') {
            if (*p == '\'' || *p == '"') {
                char quote = *p++;
                while (*p && *p != quote) {
                    if (len < sizeof buf - 1)
                        buf[len++] = *p;
                    p++;
                }
                if (*p == '\0') {
                    for (int i = 0; i < n; i++)
                        free(tokens[i]);
                    return -1; /* unterminated quote */
                }
                p++; /* skip closing quote */
            } else {
                if (len < sizeof buf - 1)
                    buf[len++] = *p;
                p++;
            }
        }
        buf[len] = '\0';
        tokens[n++] = strdup(buf);
    }
    return n;
}

/*
 * Group tokens into commands separated by '|', extracting redirections.
 * Returns the number of commands, or -1 on a syntax error.
 */
static int parse(char **tokens, int ntokens, Command *cmds)
{
    int ncmd = 0;
    Command *cur = &cmds[0];
    cur->argc = 0;
    cur->in_file = NULL;
    cur->out_file = NULL;

    for (int i = 0; i < ntokens; i++) {
        char *tok = tokens[i];
        if (strcmp(tok, "|") == 0) {
            if (cur->argc == 0)
                return -1; /* pipe with nothing before it */
            cur->argv[cur->argc] = NULL;
            if (++ncmd >= MAX_COMMANDS)
                return -1;
            cur = &cmds[ncmd];
            cur->argc = 0;
            cur->in_file = NULL;
            cur->out_file = NULL;
        } else if (strcmp(tok, "<") == 0 || strcmp(tok, ">") == 0) {
            if (i + 1 >= ntokens)
                return -1; /* redirection without a file */
            if (tok[0] == '<')
                cur->in_file = tokens[++i];
            else
                cur->out_file = tokens[++i];
        } else {
            if (cur->argc >= MAX_ARGS)
                return -1;
            cur->argv[cur->argc++] = tok;
        }
    }
    if (cur->argc == 0)
        return -1; /* empty command (e.g. trailing pipe) */
    cur->argv[cur->argc] = NULL;
    return ncmd + 1;
}

/* Builtins run in the shell process: cd must change *our* directory,
 * and exit must end *our* loop. Returns 1 if the command was a builtin. */
static int run_builtin(Command *cmd, int *should_exit)
{
    if (strcmp(cmd->argv[0], "exit") == 0) {
        *should_exit = 1;
        return 1;
    }
    if (strcmp(cmd->argv[0], "cd") == 0) {
        const char *dir = cmd->argc > 1 ? cmd->argv[1] : getenv("HOME");
        if (dir == NULL || chdir(dir) != 0)
            perror("cd");
        return 1;
    }
    if (strcmp(cmd->argv[0], "pwd") == 0) {
        char cwd[4096];
        if (getcwd(cwd, sizeof cwd) != NULL)
            printf("%s\n", cwd);
        else
            perror("pwd");
        return 1;
    }
    return 0;
}

/* Apply a command's redirections in the child, before exec. */
static int apply_redirections(Command *cmd)
{
    if (cmd->in_file != NULL) {
        int fd = open(cmd->in_file, O_RDONLY);
        if (fd < 0) {
            perror(cmd->in_file);
            return -1;
        }
        dup2(fd, STDIN_FILENO);
        close(fd);
    }
    if (cmd->out_file != NULL) {
        int fd = open(cmd->out_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            perror(cmd->out_file);
            return -1;
        }
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }
    return 0;
}

/*
 * Run a pipeline of ncmd commands. Command i writes into a pipe that
 * command i+1 reads from. The parent closes every pipe end it does not
 * use (otherwise readers never see EOF) and waits for all children.
 */
static void run_pipeline(Command *cmds, int ncmd)
{
    pid_t pids[MAX_COMMANDS];
    int prev_read = -1; /* read end of the pipe feeding this command */

    for (int i = 0; i < ncmd; i++) {
        int pipefd[2] = {-1, -1};
        if (i < ncmd - 1 && pipe(pipefd) < 0) {
            perror("pipe");
            return;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            return;
        }
        if (pid == 0) {
            /* Child: wire stdin/stdout, then replace ourselves. */
            if (prev_read != -1) {
                dup2(prev_read, STDIN_FILENO);
                close(prev_read);
            }
            if (pipefd[1] != -1) {
                dup2(pipefd[1], STDOUT_FILENO);
                close(pipefd[0]);
                close(pipefd[1]);
            }
            if (apply_redirections(&cmds[i]) < 0)
                _exit(1);
            execvp(cmds[i].argv[0], cmds[i].argv);
            perror(cmds[i].argv[0]); /* only reached if exec fails */
            _exit(127);
        }

        pids[i] = pid;
        if (prev_read != -1)
            close(prev_read);
        if (pipefd[1] != -1) {
            close(pipefd[1]);       /* parent never writes to the pipe */
            prev_read = pipefd[0];  /* next command reads from here    */
        }
    }

    for (int i = 0; i < ncmd; i++) {
        int status;
        while (waitpid(pids[i], &status, 0) < 0)
            ; /* retry if interrupted by a signal */
    }
}

int main(void)
{
    char *line = NULL;
    size_t cap = 0;

    for (;;) {
        if (isatty(STDIN_FILENO)) {
            printf("minishell$ ");
            fflush(stdout);
        }
        if (getline(&line, &cap, stdin) < 0) {
            if (isatty(STDIN_FILENO))
                printf("\n");
            break; /* EOF (Ctrl-D) */
        }

        char *tokens[MAX_COMMANDS * (MAX_ARGS + 2)];
        int ntokens = tokenize(line, tokens,
                               (int)(sizeof tokens / sizeof tokens[0]));
        if (ntokens < 0) {
            fprintf(stderr, "minishell: unterminated quote\n");
            continue;
        }
        if (ntokens == 0) /* empty line */
            continue;

        Command cmds[MAX_COMMANDS];
        int ncmd = parse(tokens, ntokens, cmds);
        if (ncmd < 0) {
            fprintf(stderr, "minishell: syntax error\n");
            for (int i = 0; i < ntokens; i++)
                free(tokens[i]);
            continue;
        }

        int should_exit = 0;
        /* A lone builtin runs here; builtins inside a pipeline are not
         * supported and would be looked up as external commands. */
        if (ncmd == 1 && run_builtin(&cmds[0], &should_exit)) {
            for (int i = 0; i < ntokens; i++)
                free(tokens[i]);
            if (should_exit)
                break;
            continue;
        }

        run_pipeline(cmds, ncmd);
        for (int i = 0; i < ntokens; i++)
            free(tokens[i]);
    }

    free(line);
    return 0;
}
