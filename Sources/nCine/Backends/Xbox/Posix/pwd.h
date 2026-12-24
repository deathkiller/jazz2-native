#pragma once

#include <sys/types.h>

struct passwd {
	char* pw_name;
	char* pw_dir;
};

/* The console has no users */
static inline struct passwd* getpwuid(uid_t uid)
{
	(void)uid;
	return NULL;
}
