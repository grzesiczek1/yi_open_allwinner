#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>

/* Commands received on <prefix>/cmnd/... (see validate.c) */
int mqtt_dump(const char *page);
int mqtt_command(const char *file, const char *param, const char *value);
