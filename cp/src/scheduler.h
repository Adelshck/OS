#ifndef DAG_SCHEDULER_H
#define DAG_SCHEDULER_H

struct config;
struct graph;

/* Execute a validated graph. Return 0 on success or 1 after a job or system failure. */
int scheduler_run(const struct config *config, const struct graph *graph);

#endif
