#ifndef DAG_GRAPH_H
#define DAG_GRAPH_H

#include <stddef.h>
#include <stdint.h>

struct config;

#define GRAPH_NO_MUTEX SIZE_MAX

struct graph_job {
    size_t *predecessors;
    size_t predecessor_count;
    size_t *successors;
    size_t successor_count;
    size_t mutex_index;
};

struct graph {
    /* Job and mutex indexes match their positions in the configuration. */
    struct graph_job *jobs;
    size_t job_count;
};

enum graph_status {
    GRAPH_OK = 0,
    GRAPH_SYSTEM_ERROR = 1,
    GRAPH_INVALID = 2,
};

/* Build into an empty graph. Report errors to stderr and leave it empty on failure. */
enum graph_status graph_build(const char *path, const struct config *config, struct graph *graph);
void graph_free(struct graph *graph);

#endif
