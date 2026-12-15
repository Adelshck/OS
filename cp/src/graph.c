#include "graph.h"

#include "config.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static enum graph_status out_of_memory(const char *path)
{
    fprintf(stderr, "%s: not enough memory to build or validate the graph\n", path);
    return GRAPH_SYSTEM_ERROR;
}

static size_t find_job(const struct config *config, const char *name)
{
    for (size_t i = 0; i < config->job_count; ++i) {
        if (strcmp(config->jobs[i].name, name) == 0) {
            return i;
        }
    }
    return config->job_count;
}

static size_t find_mutex(const struct config *config, const char *name)
{
    for (size_t i = 0; i < config->mutex_count; ++i) {
        if (strcmp(config->mutexes[i], name) == 0) {
            return i;
        }
    }
    return GRAPH_NO_MUTEX;
}

static enum graph_status resolve_references(const char *path, const struct config *config,
                                            struct graph *graph)
{
    for (size_t i = 0; i < graph->job_count; ++i) {
        const struct job_config *job = &config->jobs[i];
        struct graph_job *vertex = &graph->jobs[i];
        vertex->mutex_index = GRAPH_NO_MUTEX;
        if (job->mutex != NULL) {
            vertex->mutex_index = find_mutex(config, job->mutex);
            if (vertex->mutex_index == GRAPH_NO_MUTEX) {
                fprintf(stderr, "%s:%zu: job '%s' refers to undeclared mutex '%s'\n",
                        path, job->mutex_line, job->name, job->mutex);
                return GRAPH_INVALID;
            }
        }

        vertex->predecessor_count = job->dependency_count;
        if (vertex->predecessor_count == 0) {
            continue;
        }
        vertex->predecessors = calloc(vertex->predecessor_count, sizeof(*vertex->predecessors));
        if (vertex->predecessors == NULL) {
            return out_of_memory(path);
        }

        for (size_t j = 0; j < vertex->predecessor_count; ++j) {
            const char *name = job->dependencies[j];
            size_t predecessor = find_job(config, name);
            if (predecessor == graph->job_count) {
                fprintf(stderr, "%s:%zu: job '%s' depends on unknown job '%s'\n",
                        path, job->depends_line, job->name, name);
                return GRAPH_INVALID;
            }
            if (predecessor == i) {
                fprintf(stderr, "%s:%zu: job '%s' depends on itself (cycle)\n",
                        path, job->depends_line, job->name);
                return GRAPH_INVALID;
            }
            vertex->predecessors[j] = predecessor;
            ++graph->jobs[predecessor].successor_count;
        }
    }
    return GRAPH_OK;
}

static enum graph_status build_successors(const char *path, struct graph *graph)
{
    for (size_t i = 0; i < graph->job_count; ++i) {
        struct graph_job *vertex = &graph->jobs[i];
        if (vertex->successor_count > 0) {
            vertex->successors = calloc(vertex->successor_count, sizeof(*vertex->successors));
            if (vertex->successors == NULL) {
                return out_of_memory(path);
            }
            /* Count populated entries while filling the allocated list below. */
            vertex->successor_count = 0;
        }
    }

    for (size_t i = 0; i < graph->job_count; ++i) {
        const struct graph_job *vertex = &graph->jobs[i];
        for (size_t j = 0; j < vertex->predecessor_count; ++j) {
            struct graph_job *predecessor = &graph->jobs[vertex->predecessors[j]];
            predecessor->successors[predecessor->successor_count++] = i;
        }
    }
    return GRAPH_OK;
}

static enum graph_status check_acyclic(const char *path, const struct graph *graph,
                                       size_t *queue)
{
    size_t tail = 0;
    bool has_finish = false;
    for (size_t i = 0; i < graph->job_count; ++i) {
        const struct graph_job *vertex = &graph->jobs[i];
        if (vertex->predecessor_count == 0) {
            queue[tail++] = i;
        }
        if (vertex->successor_count == 0) {
            has_finish = true;
        }
    }
    if (tail == 0 || !has_finish) {
        fprintf(stderr, "%s: graph contains a cycle and has no %s job\n",
                path, tail == 0 ? "starting" : "finishing");
        return GRAPH_INVALID;
    }

    size_t *remaining = calloc(graph->job_count, sizeof(*remaining));
    if (remaining == NULL) {
        return out_of_memory(path);
    }
    for (size_t i = 0; i < graph->job_count; ++i) {
        remaining[i] = graph->jobs[i].predecessor_count;
    }

    for (size_t head = 0; head < tail; ++head) {
        const struct graph_job *vertex = &graph->jobs[queue[head]];
        for (size_t i = 0; i < vertex->successor_count; ++i) {
            size_t successor = vertex->successors[i];
            if (--remaining[successor] == 0) {
                queue[tail++] = successor;
            }
        }
    }
    free(remaining);

    if (tail != graph->job_count) {
        fprintf(stderr, "%s: graph contains a cycle\n", path);
        return GRAPH_INVALID;
    }
    return GRAPH_OK;
}

static void enqueue_neighbors(const size_t *neighbors, size_t count, bool *visited,
                              size_t *queue, size_t *tail)
{
    for (size_t i = 0; i < count; ++i) {
        size_t neighbor = neighbors[i];
        if (!visited[neighbor]) {
            visited[neighbor] = true;
            queue[(*tail)++] = neighbor;
        }
    }
}

static enum graph_status check_connected(const char *path, const struct config *config,
                                         const struct graph *graph, size_t *queue)
{
    bool *visited = calloc(graph->job_count, sizeof(*visited));
    if (visited == NULL) {
        return out_of_memory(path);
    }

    queue[0] = 0;
    visited[0] = true;
    size_t tail = 1;
    for (size_t head = 0; head < tail; ++head) {
        const struct graph_job *vertex = &graph->jobs[queue[head]];
        enqueue_neighbors(vertex->predecessors, vertex->predecessor_count, visited, queue, &tail);
        enqueue_neighbors(vertex->successors, vertex->successor_count, visited, queue, &tail);
    }

    if (tail != graph->job_count) {
        size_t other = 0;
        while (visited[other]) {
            ++other;
        }
        fprintf(stderr, "%s:%zu: graph is disconnected (jobs '%s' and '%s' are in different components)\n",
                path, config->jobs[other].line, config->jobs[0].name, config->jobs[other].name);
        free(visited);
        return GRAPH_INVALID;
    }

    free(visited);
    return GRAPH_OK;
}

static enum graph_status validate_graph(const char *path, const struct config *config,
                                        const struct graph *graph)
{
    size_t *queue = calloc(graph->job_count, sizeof(*queue));
    if (queue == NULL) {
        return out_of_memory(path);
    }

    enum graph_status status = check_acyclic(path, graph, queue);
    if (status == GRAPH_OK) {
        status = check_connected(path, config, graph, queue);
    }
    free(queue);
    return status;
}

void graph_free(struct graph *graph)
{
    for (size_t i = 0; i < graph->job_count; ++i) {
        free(graph->jobs[i].predecessors);
        free(graph->jobs[i].successors);
    }
    free(graph->jobs);
    *graph = (struct graph){0};
}

enum graph_status graph_build(const char *path, const struct config *config, struct graph *graph)
{
    if (config->job_count == 0) {
        fprintf(stderr, "%s: graph must contain at least one job\n", path);
        return GRAPH_INVALID;
    }

    graph->jobs = calloc(config->job_count, sizeof(*graph->jobs));
    if (graph->jobs == NULL) {
        return out_of_memory(path);
    }
    graph->job_count = config->job_count;

    enum graph_status status = resolve_references(path, config, graph);
    if (status == GRAPH_OK) {
        status = build_successors(path, graph);
    }
    if (status == GRAPH_OK) {
        status = validate_graph(path, config, graph);
    }
    if (status != GRAPH_OK) {
        graph_free(graph);
    }
    return status;
}
