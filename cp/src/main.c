#include "config.h"
#include "graph.h"
#include "scheduler.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <config.ini>\n", argv[0]);
        return 2;
    }

    struct config config = {0};
    enum config_status status = config_load(argv[1], &config);
    if (status != CONFIG_OK) {
        return status;
    }

    struct graph graph = {0};
    enum graph_status graph_status = graph_build(argv[1], &config, &graph);
    if (graph_status != GRAPH_OK) {
        config_free(&config);
        return graph_status;
    }

    printf("Loaded configuration with %zu job(s), %zu mutex(es), max_jobs=%zu\n",
           graph.job_count, config.mutex_count, config.max_jobs);
    int result = EXIT_FAILURE;
    if (fflush(stdout) == EOF) {
        perror("flush configuration summary");
    } else {
        result = scheduler_run(&config, &graph);
    }

    graph_free(&graph);
    config_free(&config);
    return result;
}
