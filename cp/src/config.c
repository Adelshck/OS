#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum section {
    SECTION_NONE,
    SECTION_SCHEDULER,
    SECTION_MUTEXES,
    SECTION_JOB,
};

struct parser {
    const char *path;
    struct config *config;
    size_t line;
    enum section section;
    bool seen_scheduler;
    bool seen_mutexes;
    size_t job_capacity;
    size_t mutex_capacity;
};

static char *trim(char *text)
{
    while (isspace((unsigned char)*text)) {
        ++text;
    }

    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) {
        --end;
    }
    *end = '\0';
    return text;
}

static enum config_status invalid(const struct parser *parser, const char *message)
{
    fprintf(stderr, "%s:%zu: %s\n", parser->path, parser->line, message);
    return CONFIG_INVALID;
}

static enum config_status out_of_memory(const struct parser *parser)
{
    fprintf(stderr, "%s:%zu: not enough memory to load configuration\n",
            parser->path, parser->line);
    return CONFIG_SYSTEM_ERROR;
}

static void *reserve_one(void *items, size_t count, size_t *capacity, size_t item_size)
{
    if (count < *capacity) {
        return items;
    }

    size_t limit = SIZE_MAX / item_size;
    if (count == limit) {
        return NULL;
    }

    size_t new_capacity = 1;
    if (*capacity > 0) {
        new_capacity = *capacity > limit / 2 ? limit : *capacity * 2;
    }

    void *grown = realloc(items, new_capacity * item_size);
    if (grown != NULL) {
        *capacity = new_capacity;
    }
    return grown;
}

static enum config_status add_job(struct parser *parser, const char *name)
{
    struct config *config = parser->config;
    if (*name == '\0' || strchr(name, ',') != NULL) {
        return invalid(parser, "expected a nonempty job name without commas");
    }
    for (size_t i = 0; i < config->job_count; ++i) {
        if (strcmp(config->jobs[i].name, name) == 0) {
            return invalid(parser, "duplicate job section");
        }
    }

    struct job_config *jobs = reserve_one(config->jobs, config->job_count,
                                          &parser->job_capacity, sizeof(*jobs));
    if (jobs == NULL) {
        return out_of_memory(parser);
    }
    config->jobs = jobs;

    char *copy = strdup(name);
    if (copy == NULL) {
        return out_of_memory(parser);
    }

    config->jobs[config->job_count++] = (struct job_config){
        .name = copy,
        .line = parser->line,
    };
    parser->section = SECTION_JOB;
    return CONFIG_OK;
}

static enum config_status read_section(struct parser *parser, char *line)
{
    char *end = strchr(line + 1, ']');
    if (end == NULL || end[1] != '\0') {
        return invalid(parser, "expected a section header in square brackets");
    }
    *end = '\0';
    char *name = trim(line + 1);

    if (strcmp(name, "scheduler") == 0) {
        if (parser->seen_scheduler) {
            return invalid(parser, "duplicate [scheduler] section");
        }
        parser->seen_scheduler = true;
        parser->section = SECTION_SCHEDULER;
        return CONFIG_OK;
    }
    if (strcmp(name, "mutexes") == 0) {
        if (parser->seen_mutexes) {
            return invalid(parser, "duplicate [mutexes] section");
        }
        parser->seen_mutexes = true;
        parser->section = SECTION_MUTEXES;
        return CONFIG_OK;
    }
    if (strncmp(name, "job", 3) == 0 && isspace((unsigned char)name[3])) {
        return add_job(parser, trim(name + 3));
    }
    return invalid(parser, "unknown section, expected [scheduler], [mutexes] or [job name]");
}

static enum config_status read_max_jobs(struct parser *parser, const char *key,
                                        const char *value)
{
    if (strcmp(key, "max_jobs") != 0) {
        return invalid(parser, "unknown key in [scheduler], expected max_jobs");
    }
    if (parser->config->max_jobs != 0) {
        return invalid(parser, "duplicate max_jobs key");
    }

    char *end;
    errno = 0;
    long limit = strtol(value, &end, 10);
    if (end == value || *end != '\0' || errno == ERANGE || limit <= 0 ||
        (uintmax_t)limit > SIZE_MAX) {
        return invalid(parser, "max_jobs must be a positive integer in range");
    }
    parser->config->max_jobs = (size_t)limit;
    return CONFIG_OK;
}

static enum config_status add_mutex(struct parser *parser, const char *name,
                                    const char *value)
{
    if (strcmp(value, "1") != 0) {
        return invalid(parser, "a mutex declaration must have value 1");
    }
    struct config *config = parser->config;
    for (size_t i = 0; i < config->mutex_count; ++i) {
        if (strcmp(config->mutexes[i], name) == 0) {
            return invalid(parser, "duplicate mutex name");
        }
    }

    char **mutexes = reserve_one(config->mutexes, config->mutex_count,
                                &parser->mutex_capacity, sizeof(*mutexes));
    if (mutexes == NULL) {
        return out_of_memory(parser);
    }
    config->mutexes = mutexes;

    char *copy = strdup(name);
    if (copy == NULL) {
        return out_of_memory(parser);
    }
    config->mutexes[config->mutex_count++] = copy;
    return CONFIG_OK;
}

static enum config_status read_dependencies(struct parser *parser,
                                            struct job_config *job, char *value)
{
    if (job->depends_line != 0) {
        return invalid(parser, "duplicate depends key");
    }
    job->depends_line = parser->line;
    if (*value == '\0') {
        return CONFIG_OK;
    }

    size_t capacity = 0;
    for (;;) {
        char *comma = strchr(value, ',');
        if (comma != NULL) {
            *comma = '\0';
        }
        char *name = trim(value);
        if (*name == '\0') {
            return invalid(parser, "empty job name in depends list");
        }
        for (size_t i = 0; i < job->dependency_count; ++i) {
            if (strcmp(job->dependencies[i], name) == 0) {
                return invalid(parser, "duplicate job name in depends list");
            }
        }

        char **dependencies = reserve_one(job->dependencies, job->dependency_count,
                                         &capacity, sizeof(*dependencies));
        if (dependencies == NULL) {
            return out_of_memory(parser);
        }
        job->dependencies = dependencies;

        char *copy = strdup(name);
        if (copy == NULL) {
            return out_of_memory(parser);
        }
        job->dependencies[job->dependency_count++] = copy;
        if (comma == NULL) {
            return CONFIG_OK;
        }
        value = comma + 1;
    }
}

static enum config_status read_job_field(struct parser *parser, const char *key,
                                         char *value)
{
    struct config *config = parser->config;
    struct job_config *job = &config->jobs[config->job_count - 1];
    if (strcmp(key, "depends") == 0) {
        return read_dependencies(parser, job, value);
    }

    char **field;
    if (strcmp(key, "command") == 0) {
        field = &job->command;
    } else if (strcmp(key, "mutex") == 0) {
        field = &job->mutex;
        job->mutex_line = parser->line;
    } else {
        return invalid(parser, "unknown job key, expected command, depends or mutex");
    }

    if (*field != NULL || *value == '\0') {
        fprintf(stderr, "%s:%zu: key '%s' must occur once with a nonempty value\n",
                parser->path, parser->line, key);
        return CONFIG_INVALID;
    }
    *field = strdup(value);
    return *field == NULL ? out_of_memory(parser) : CONFIG_OK;
}

static enum config_status read_line(struct parser *parser, char *line)
{
    line = trim(line);
    if (*line == '\0' || *line == '#' || *line == ';') {
        return CONFIG_OK;
    }
    if (*line == '[') {
        return read_section(parser, line);
    }

    char *equals = strchr(line, '=');
    if (equals == NULL) {
        return invalid(parser, "expected key=value");
    }
    *equals = '\0';
    char *key = trim(line);
    char *value = trim(equals + 1);
    if (*key == '\0') {
        return invalid(parser, "empty key");
    }

    switch (parser->section) {
    case SECTION_SCHEDULER:
        return read_max_jobs(parser, key, value);
    case SECTION_MUTEXES:
        return add_mutex(parser, key, value);
    case SECTION_JOB:
        return read_job_field(parser, key, value);
    case SECTION_NONE:
        return invalid(parser, "key outside a section");
    }
    return CONFIG_INVALID;
}

void config_free(struct config *config)
{
    for (size_t i = 0; i < config->job_count; ++i) {
        struct job_config *job = &config->jobs[i];
        free(job->name);
        free(job->command);
        free(job->mutex);
        for (size_t j = 0; j < job->dependency_count; ++j) {
            free(job->dependencies[j]);
        }
        free(job->dependencies);
    }
    for (size_t i = 0; i < config->mutex_count; ++i) {
        free(config->mutexes[i]);
    }
    free(config->jobs);
    free(config->mutexes);
    *config = (struct config){0};
}

enum config_status config_load(const char *path, struct config *config)
{
    FILE *input = fopen(path, "r");
    if (input == NULL) {
        int error = errno;
        fprintf(stderr, "%s: %s\n", path, strerror(error));
        return error == ENOENT || error == ENOTDIR || error == EACCES
                   ? CONFIG_INVALID : CONFIG_SYSTEM_ERROR;
    }

    struct parser parser = {.path = path, .config = config};
    enum config_status status = CONFIG_OK;
    char *line = NULL;
    size_t capacity = 0;
    for (;;) {
        errno = 0;
        ssize_t length = getline(&line, &capacity, input);
        if (length < 0) {
            if (ferror(input) || !feof(input)) {
                fprintf(stderr, "%s: cannot read configuration: %s\n", path,
                        errno != 0 ? strerror(errno) : "input error");
                status = CONFIG_SYSTEM_ERROR;
            }
            break;
        }
        ++parser.line;
        if (memchr(line, '\0', (size_t)length) != NULL) {
            status = invalid(&parser, "NUL byte in configuration");
            break;
        }
        status = read_line(&parser, line);
        if (status != CONFIG_OK) {
            break;
        }
    }
    free(line);
    if (fclose(input) == EOF && status == CONFIG_OK) {
        fprintf(stderr, "%s: cannot close configuration: %s\n", path, strerror(errno));
        status = CONFIG_SYSTEM_ERROR;
    }

    if (status == CONFIG_OK && config->max_jobs == 0) {
        fprintf(stderr, "%s: missing [scheduler] max_jobs\n", path);
        status = CONFIG_INVALID;
    }
    for (size_t i = 0; status == CONFIG_OK && i < config->job_count; ++i) {
        const struct job_config *job = &config->jobs[i];
        if (job->command == NULL) {
            fprintf(stderr, "%s:%zu: job '%s' is missing command\n",
                    path, job->line, job->name);
            status = CONFIG_INVALID;
        }
    }
    if (status != CONFIG_OK) {
        config_free(config);
    }
    return status;
}
