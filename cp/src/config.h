#ifndef DAG_CONFIG_H
#define DAG_CONFIG_H

#include <stddef.h>

struct job_config {
    char *name;
    char *command;
    char **dependencies;
    size_t dependency_count;
    char *mutex;
    size_t line;
    size_t depends_line;
    size_t mutex_line;
};

struct config {
    size_t max_jobs;
    struct job_config *jobs;
    size_t job_count;
    char **mutexes;
    size_t mutex_count;
};

enum config_status {
    CONFIG_OK = 0,
    CONFIG_SYSTEM_ERROR = 1,
    CONFIG_INVALID = 2,
};

/* Load into an empty config. Report errors to stderr and leave it empty on failure. */
enum config_status config_load(const char *path, struct config *config);
void config_free(struct config *config);

#endif
