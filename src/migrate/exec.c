/*
 * minimoni: zero-dependency system monitoring
 *
 * Copyright (C) 2026 Javier Beaumont <noreply@javier.beaumont.eus>
 *
 * This file is part of minimoni.
 *
 * minimoni is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * minimoni is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with minimoni. If not, see <https://www.gnu.org/licenses/>.
 */

#define _POSIX_C_SOURCE 200809L

#include "exec.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* One captured stream: up to cap-1 bytes are kept, the rest is read and dropped. */
typedef struct sink {
    char  *buf;
    size_t cap;
    size_t len;
} sink_t;

/* Closes the ends pipe() opened; the others still hold -1. */
static void close_pipe(const int fds[2])
{
    for (int i = 0; i < 2; i++) {
        if (fds[i] >= 0)
            close(fds[i]);
    }
}

/* One read into `s`. Returns 0 at end of stream or on an error, 1 otherwise. */
static int sink_read(int fd, sink_t *s)
{
    char    scratch[1024];
    int     keep = s->len + 1 < s->cap;
    ssize_t n =
        keep ? read(fd, s->buf + s->len, s->cap - 1 - s->len) : read(fd, scratch, sizeof(scratch));

    if (n <= 0)
        return 0;

    if (keep)
        s->len += (size_t)n;

    return 1;
}

/* Both pipes at once, each until its end of stream: reading one to the end first deadlocks when
 * the child fills the other and blocks writing to it. */
static void drain_both(int out_fd, sink_t *out, int err_fd, sink_t *err)
{
    struct pollfd pfd[2] = {{out_fd, POLLIN, 0}, {err_fd, POLLIN, 0}};
    sink_t       *sink[2] = {out, err};

    /* poll skips an fd set to -1, which is how a finished stream leaves the loop. */
    while (pfd[0].fd >= 0 || pfd[1].fd >= 0) {
        if (poll(pfd, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }

        for (int i = 0; i < 2; i++)
            if (pfd[i].revents && !sink_read(pfd[i].fd, sink[i]))
                pfd[i].fd = -1;
    }

    for (int i = 0; i < 2; i++)
        if (sink[i]->cap > 0)
            sink[i]->buf[sink[i]->len] = '\0';
}

int migrate_exec(const char *minimoni_exec, const char *db_path, const char *sql, const char *value,
                 char *stdout_text, size_t stdout_size, char *stderr_text, size_t stderr_size)
{
    if (stdout_size > 0)
        stdout_text[0] = '\0';
    if (stderr_size > 0)
        stderr_text[0] = '\0';

    /* A successful exec closes exec_pipe's write end; a failed one writes its errno there. */
    int stdout_pipe[2] = {-1, -1};
    int stderr_pipe[2] = {-1, -1};
    int exec_pipe[2] = {-1, -1};

    if (pipe(stdout_pipe) != 0 || pipe(stderr_pipe) != 0 || pipe(exec_pipe) != 0 ||
        fcntl(exec_pipe[1], F_SETFD, FD_CLOEXEC) != 0) {
        close_pipe(stdout_pipe);
        close_pipe(stderr_pipe);
        close_pipe(exec_pipe);

        return -1;
    }

    pid_t pid = fork();

    if (pid < 0) {
        close_pipe(stdout_pipe);
        close_pipe(stderr_pipe);
        close_pipe(exec_pipe);

        return -1;
    }

    if (pid == 0) {
        dup2(stdout_pipe[1], STDOUT_FILENO);
        dup2(stderr_pipe[1], STDERR_FILENO);
        close_pipe(stdout_pipe);
        close_pipe(stderr_pipe);
        close(exec_pipe[0]);

        char *argv[7];
        int   argc = 0;
        argv[argc++] = (char *)minimoni_exec;
        argv[argc++] = (char *)"db";
        argv[argc++] = (char *)"exec";
        argv[argc++] = (char *)db_path;
        argv[argc++] = (char *)sql;
        if (value)
            argv[argc++] = (char *)value;
        argv[argc] = NULL;

        execvp(minimoni_exec, argv);

        int     exec_errno = errno;
        ssize_t written = write(exec_pipe[1], &exec_errno, sizeof(exec_errno));
        (void)written;

        _exit(127);
    }

    close(stdout_pipe[1]);
    close(stderr_pipe[1]);
    close(exec_pipe[1]);

    struct sink stdout_sink = {stdout_text, stdout_size, 0};
    struct sink stderr_sink = {stderr_text, stderr_size, 0};
    drain_both(stdout_pipe[0], &stdout_sink, stderr_pipe[0], &stderr_sink);

    int     exec_errno = 0;
    ssize_t errno_len = read(exec_pipe[0], &exec_errno, sizeof(exec_errno));

    close(stdout_pipe[0]);
    close(stderr_pipe[0]);
    close(exec_pipe[0]);

    int   status = 0;
    pid_t waited_pid = waitpid(pid, &status, 0);

    if (errno_len == (ssize_t)sizeof(exec_errno))
        return -2;

    if (waited_pid < 0)
        return -1;

    if (!WIFEXITED(status))
        return -3;

    return WEXITSTATUS(status);
}
