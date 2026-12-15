/*
 * Copyright (c) 2026 roleo.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file lockrun.c
 * @brief lockrun - run a command holding the lock of a configuration file.
 *
 *   lockrun FILE COMMAND [ARG...]
 *
 * avd, dispatcher and talkd lock system.json while they rewrite it (config_save
 * in avd/src/config.c); the web scripts take the same lock with this tool, so a
 * save never overwrites another. The lock is config_lock() of config.c: the
 * directory /tmp/.\<file name\>.lck (flock() is missing in the camera kernel).
 * The pid in the lock is lockrun's, which waits for the command and then
 * removes the lock; exit status: the command's, 126/127 if it can't run.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "config.h"

/**
 * @brief Take the lock of FILE, run COMMAND, release the lock.
 * @param argc number of arguments
 * @param argv FILE, COMMAND and its arguments
 * @return the exit status of the command (128 + signal if killed), 126/127 if
 *         it can't be run, 2 on usage, lock or fork errors
 */
int main(int argc, char **argv)
{
    char lock[256];
    pid_t pid;
    int status;

    if (argc < 3) {
        fprintf(stderr, "usage: lockrun FILE COMMAND [ARG...]\n");
        return 2;
    }
    if (config_lock(argv[1], lock, sizeof(lock)) < 0) return 2;
    pid = fork();
    if (pid == 0) {
        execvp(argv[2], argv + 2);
        fprintf(stderr, "lockrun: %s: %s\n", argv[2], strerror(errno));
        _exit(errno == ENOENT ? 127 : 126);
    }
    if (pid < 0) {
        fprintf(stderr, "lockrun: fork: %s\n", strerror(errno));
        config_unlock(lock);
        return 2;
    }
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    config_unlock(lock);
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}
