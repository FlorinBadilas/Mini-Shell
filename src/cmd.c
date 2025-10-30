// SPDX-License-Identifier: BSD-3-Clause

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmd.h"
#include "utils.h"
#include "../util/parser/parser.h"

#define READ  0
#define WRITE 1

static bool is_assignment(const char *str)
{
	if (!str)
		return false;

	const char *eq = strchr(str, '=');

	if (!eq)
		return false;

	return (eq > str);
}

static void do_assignment(const char *str)
{
	const char *eq = strchr(str, '=');

	if (!eq)
		return;

	size_t namelen = (size_t)(eq - str);

	if (namelen == 0)
		return;

	char name[256];

	if (namelen >= sizeof(name))
		return;

	memcpy(name, str, namelen);
	name[namelen] = '\0';

	const char *val = eq + 1;

	setenv(name, val, 1);
}

static void do_redirections(simple_command_t *s)
{
	if (s->in) {
		char *file_in = get_word(s->in);

		if (file_in) {
			int fd_in = open(file_in, O_RDONLY);

			if (fd_in >= 0) {
				dup2(fd_in, STDIN_FILENO);
				close(fd_in);
			}
		}
	}

	{
		bool same_out_err = false;

		if (s->out && s->err && (s->out == s->err))
			same_out_err = true;

		if (same_out_err) {
			char *file_both = get_word(s->out);

			if (file_both) {
				int flags = O_WRONLY | O_CREAT;

				if ((s->io_flags & IO_OUT_APPEND) ||
				    (s->io_flags & IO_ERR_APPEND))
					flags |= O_APPEND;
				else
					flags |= O_TRUNC;

				int fd_both = open(file_both, flags, 0644);

				if (fd_both >= 0) {
					dup2(fd_both, STDOUT_FILENO);
					dup2(fd_both, STDERR_FILENO);
					close(fd_both);
				}
			}
			return;
		}
	}

	if (s->out) {
		char *file_out = get_word(s->out);

		if (file_out) {
			int flags = O_WRONLY | O_CREAT;

			if (s->io_flags & IO_OUT_APPEND)
				flags |= O_APPEND;
			else
				flags |= O_TRUNC;

			int fd_out = open(file_out, flags, 0644);

			if (fd_out >= 0) {
				dup2(fd_out, STDOUT_FILENO);
				close(fd_out);
			}
		}
	}

	if (s->err) {
		char *file_err = get_word(s->err);

		if (file_err) {
			int flags = O_WRONLY | O_CREAT;

			if (s->io_flags & IO_ERR_APPEND)
				flags |= O_APPEND;
			else
				flags |= O_TRUNC;

			int fd_err = open(file_err, flags, 0644);

			if (fd_err >= 0) {
				dup2(fd_err, STDERR_FILENO);
				close(fd_err);
			}
		}
	}
}

static bool shell_cd(word_t *dir)
{
	if (!dir || dir->next_word)
		return true;

	char *path = get_word(dir);

	if (!path)
		return true;

	if (chdir(path) < 0) {
		fprintf(stderr, "no such file or directory\n");
		return false;
	}

	return true;
}

static bool shell_pwd(void)
{
	char buff[4096];

	if (!getcwd(buff, sizeof(buff)))
		return false;

	printf("%s\n", buff);
	return true;
}

static int shell_exit(void)
{
	return SHELL_EXIT;
}

static bool is_in_pipe(command_t *father)
{
	while (father) {
		if (father->op == OP_PIPE)
			return true;
		father = father->up;
	}
	return false;
}

static int parse_simple(simple_command_t *s, int level, command_t *father)
{
	if (!s || !s->verb)
		return 0;

	char *cmd = get_word(s->verb);

	if (!cmd)
		return 0;

	bool is_builtin_cmd = false;

	if (!strcmp(cmd, "cd")   || !strcmp(cmd, "pwd")  ||
	    !strcmp(cmd, "exit") || !strcmp(cmd, "quit") ||
	    !strcmp(cmd, "true") || !strcmp(cmd, "false"))
		is_builtin_cmd = true;

	bool in_pipe = is_in_pipe(father);

	if (is_builtin_cmd && !in_pipe) {
		int old_stdin  = dup(STDIN_FILENO);
		int old_stdout = dup(STDOUT_FILENO);
		int old_stderr = dup(STDERR_FILENO);

		do_redirections(s);

		int builtin_ret = 0;

		if (!strcmp(cmd, "cd")) {
			bool ok = shell_cd(s->params);

			builtin_ret = ok ? 0 : 1;
		} else if (!strcmp(cmd, "pwd")) {
			bool ok = shell_pwd();

			builtin_ret = ok ? 0 : 1;
		} else if (!strcmp(cmd, "exit") || !strcmp(cmd, "quit")) {
			builtin_ret = shell_exit();
		} else if (!strcmp(cmd, "true")) {
			builtin_ret = 0;
		} else if (!strcmp(cmd, "false")) {
			builtin_ret = 1;
		}

		dup2(old_stdin, STDIN_FILENO);
		close(old_stdin);
		dup2(old_stdout, STDOUT_FILENO);
		close(old_stdout);
		dup2(old_stderr, STDERR_FILENO);
		close(old_stderr);

		return builtin_ret;
	}

	if (is_assignment(cmd)) {
		do_assignment(cmd);
		return 0;
	}

	pid_t pid = fork();

	if (pid < 0) {
		perror("fork");
		return -1;
	}

	if (pid == 0) {
		do_redirections(s);

		int argc = 0;
		char **argv = get_argv(s, &argc);

		if (is_builtin_cmd) {
			if (!strcmp(cmd, "cd")) {
				bool ok = shell_cd(s->params);

				_exit(ok ? 0 : 1);
			} else if (!strcmp(cmd, "pwd")) {
				bool ok = shell_pwd();

				_exit(ok ? 0 : 1);
			} else if (!strcmp(cmd, "exit") || !strcmp(cmd, "quit")) {
				_exit(SHELL_EXIT);
			} else if (!strcmp(cmd, "true")) {
				_exit(0);
			} else if (!strcmp(cmd, "false")) {
				_exit(1);
			}
			_exit(0);
		}

		execvp(argv[0], argv);
		fprintf(stderr, "Execution failed for '%s'\n", argv[0]);
		_exit(127);
	}

	int status;

	waitpid(pid, &status, 0);

	return WEXITSTATUS(status);
}

static bool run_in_parallel(command_t *cmd1, command_t *cmd2,
			    int level, command_t *father)
{
	pid_t pid1 = fork();

	if (pid1 < 0) {
		perror("fork");
		return false;
	}

	if (pid1 == 0) {
		int ret1 = parse_command(cmd1, level + 1, father);

		_exit(ret1);
	}

	pid_t pid2 = fork();

	if (pid2 < 0) {
		perror("fork");
		return false;
	}

	if (pid2 == 0) {
		int ret2 = parse_command(cmd2, level + 1, father);

		_exit(ret2);
	}

	int status1, status2;

	waitpid(pid1, &status1, 0);
	waitpid(pid2, &status2, 0);

	bool ok1 = (WIFEXITED(status1) && WEXITSTATUS(status1) == 0);
	bool ok2 = (WIFEXITED(status2) && WEXITSTATUS(status2) == 0);

	return (ok1 && ok2);
}

static bool run_on_pipe(command_t *cmd1, command_t *cmd2,
			int level, command_t *father)
{
	int pipefd[2];

	if (pipe(pipefd) < 0) {
		perror("pipe");
		return false;
	}

	pid_t pid1 = fork();

	if (pid1 < 0) {
		perror("fork");
		close(pipefd[0]);
		close(pipefd[1]);
		return false;
	}

	if (pid1 == 0) {
		dup2(pipefd[WRITE], STDOUT_FILENO);
		close(pipefd[READ]);
		close(pipefd[WRITE]);

		int r1 = parse_command(cmd1, level + 1, father);

		_exit(r1);
	}

	pid_t pid2 = fork();

	if (pid2 < 0) {
		perror("fork");
		close(pipefd[0]);
		close(pipefd[1]);
		return false;
	}

	if (pid2 == 0) {
		dup2(pipefd[READ], STDIN_FILENO);
		close(pipefd[READ]);
		close(pipefd[WRITE]);

		int r2 = parse_command(cmd2, level + 1, father);

		_exit(r2);
	}

	close(pipefd[READ]);
	close(pipefd[WRITE]);

	int status1, status2;

	waitpid(pid1, &status1, 0);
	waitpid(pid2, &status2, 0);

	bool ok1 = (WIFEXITED(status1) && (WEXITSTATUS(status1) == 0));
	bool ok2 = (WIFEXITED(status2) && (WEXITSTATUS(status2) == 0));

	return (ok1 && ok2);
}

int parse_command(command_t *c, int level, command_t *father)
{
	if (!c)
		return 0;

	c->up = father;

	if (c->op == OP_NONE)
		return parse_simple(c->scmd, level, c);

	int ret = 0;

	switch (c->op) {
	case OP_SEQUENTIAL:
		ret = parse_command(c->cmd1, level + 1, c);
		ret = parse_command(c->cmd2, level + 1, c);
		break;
	case OP_PARALLEL:
		run_in_parallel(c->cmd1, c->cmd2, level + 1, c);
		ret = 0;
		break;
	case OP_CONDITIONAL_ZERO: {
		int rc = parse_command(c->cmd1, level + 1, c);

		if (rc == 0)
			ret = parse_command(c->cmd2, level + 1, c);
		else
			ret = rc;
		break;
	}
	case OP_CONDITIONAL_NZERO: {
		int rc = parse_command(c->cmd1, level + 1, c);

		if (rc != 0)
			ret = parse_command(c->cmd2, level + 1, c);
		else
			ret = rc;
		break;
	}
	case OP_PIPE:
		run_on_pipe(c->cmd1, c->cmd2, level + 1, c);
		ret = 0;
		break;
	default:
		ret = SHELL_EXIT;
		break;
	}

	return ret;
}
