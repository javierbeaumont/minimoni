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

/* Captures what a module logs. */

#ifndef MINIMONI_TEST_CAPTURE_H
#define MINIMONI_TEST_CAPTURE_H

#include <stdio.h>
#include <unistd.h>

#include "runner.h"

static FILE *g_captured;

/* Sends stderr to an empty file. */
static void capture(void)
{
    fflush(stderr); /* glibc buffers a reopened stderr */
    g_captured = tmpfile();

    if (!g_captured || dup2(fileno(g_captured), STDERR_FILENO) < 0)
        fail("stderr not captured");
}

/* Returns what went to stderr since capture(), up to 1023 bytes, and sends stderr to /dev/null. */
static const char *captured(void)
{
    static char text[1024];

    fflush(stderr);
    rewind(g_captured);
    size_t len = fread(text, 1, sizeof(text) - 1, g_captured);
    text[len] = '\0';
    fclose(g_captured);

    if (!freopen("/dev/null", "w", stderr))
        fail("stderr not sent to /dev/null");

    return text;
}

#endif /* MINIMONI_TEST_CAPTURE_H */
