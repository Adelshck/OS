#include "scheduler.h"

#include "config.h"
#include "graph.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NO_JOB SIZE_MAX

struct job_state {
    size_t remaining;
    size_t next_ready;
};

struct active_job {
    pid_t pid;
    size_t index;
};

struct scheduler {
    const struct config *config;
    const struct graph *graph;
    struct job_state *jobs;
    bool *mutex_busy;
    size_t ready_head;
    size_t ready_tail;
    struct active_job *active;
    size_t active_count;
    size_t peak_active;
    size_t limit;
};

struct ready_job {
    size_t index;
    size_t previous;
};

static int64_t monotonic_ns(void)
{
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) == -1) {
        perror("clock_gettime CLOCK_MONOTONIC");
        return -1;
    }
    return (int64_t)time.tv_sec * INT64_C(1000000000) + (int64_t)time.tv_nsec;
}

static void log_finish(const struct job_config *job, pid_t pid, const char *kind, int code)
{
    fprintf(stderr, "scheduler finish time_ns=%" PRId64 " pid=%jd status=%s:%d job=%s\n",
            monotonic_ns(), (intmax_t)pid, kind, code, job->name);
}

static void enqueue_job(struct scheduler *scheduler, size_t index)
{
    scheduler->jobs[index].next_ready = NO_JOB;
    if (scheduler->ready_tail == NO_JOB) {
        scheduler->ready_head = index;
    } else {
        scheduler->jobs[scheduler->ready_tail].next_ready = index;
    }
    scheduler->ready_tail = index;
}

static struct ready_job find_runnable(const struct scheduler *scheduler)
{
    size_t previous = NO_JOB;
    size_t index = scheduler->ready_head;
    while (index != NO_JOB) {
        size_t mutex = scheduler->graph->jobs[index].mutex_index;
        if (mutex == GRAPH_NO_MUTEX || !scheduler->mutex_busy[mutex]) {
            break;
        }
        previous = index;
        index = scheduler->jobs[index].next_ready;
    }
    return (struct ready_job){.index = index, .previous = previous};
}

static void remove_ready_job(struct scheduler *scheduler, struct ready_job ready)
{
    size_t next = scheduler->jobs[ready.index].next_ready;
    if (ready.previous == NO_JOB) {
        scheduler->ready_head = next;
    } else {
        scheduler->jobs[ready.previous].next_ready = next;
    }
    if (next == NO_JOB) {
        scheduler->ready_tail = ready.previous;
    }
}

static void set_mutex_busy(struct scheduler *scheduler, size_t index, bool busy)
{
    size_t mutex = scheduler->graph->jobs[index].mutex_index;
    if (mutex != GRAPH_NO_MUTEX) {
        scheduler->mutex_busy[mutex] = busy;
    }
}

static void report_error(const struct job_config *job, const char *operation, int error)
{
    fprintf(stderr, "job '%s': %s: %s\n", job->name, operation, strerror(error));
}

static int reap_job(pid_t pid, int *status)
{
    pid_t reaped;
    do {
        reaped = waitpid(pid, status, 0);
    } while (reaped == -1 && errno == EINTR);
    return reaped == -1 ? errno : 0;
}

static pid_t start_job(const struct job_config *job)
{
    pid_t pid = fork();
    if (pid == -1) {
        report_error(job, "fork", errno);
    }
    if (pid == 0) {
        if (setpgid(0, 0) == -1) {
            report_error(job, "setpgid", errno);
            _exit(125);
        }
        execl("/bin/sh", "sh", "-c", job->command, (char *)NULL);
        report_error(job, "cannot execute /bin/sh", errno);
        _exit(127);
    }
    return pid;
}

static void cancel_jobs(struct scheduler *scheduler)
{
    for (size_t i = 0; i < scheduler->active_count; ++i) {
        const struct active_job *active = &scheduler->active[i];
        const struct job_config *job = &scheduler->config->jobs[active->index];

        /* A freshly forked child might not have created its process group yet. */
        if (kill(active->pid, SIGKILL) == -1 && errno != ESRCH) {
            report_error(job, "cannot stop child process", errno);
        }
        if (kill(-active->pid, SIGKILL) == -1 && errno != ESRCH) {
            report_error(job, "cannot stop process group", errno);
        }
    }

    for (size_t i = 0; i < scheduler->active_count; ++i) {
        const struct active_job *active = &scheduler->active[i];
        const struct job_config *job = &scheduler->config->jobs[active->index];
        int status;
        int error = reap_job(active->pid, &status);
        if (error != 0) {
            report_error(job, "waitpid", error);
        } else if (WIFEXITED(status)) {
            log_finish(job, active->pid, "exit", WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            log_finish(job, active->pid, "signal", WTERMSIG(status));
        }
        set_mutex_busy(scheduler, active->index, false);
    }
}

static bool complete_job(struct scheduler *scheduler, const siginfo_t *event)
{
    size_t slot = 0;
    while (slot < scheduler->active_count && scheduler->active[slot].pid != event->si_pid) {
        ++slot;
    }
    if (slot == scheduler->active_count) {
        fprintf(stderr, "waitid returned an unknown child PID\n");
        return false;
    }

    size_t index = scheduler->active[slot].index;
    const struct job_config *job = &scheduler->config->jobs[index];
    if (event->si_code != CLD_EXITED) {
        fprintf(stderr, "job '%s': terminated by signal %d\n", job->name, event->si_status);
        return false;
    }
    if (event->si_status != 0) {
        fprintf(stderr, "job '%s': exited with status %d\n", job->name, event->si_status);
        return false;
    }

    int error = reap_job(event->si_pid, NULL);
    if (error == 0 || error == ECHILD) {
        scheduler->active[slot] = scheduler->active[--scheduler->active_count];
        set_mutex_busy(scheduler, index, false);
    }
    if (error != 0) {
        report_error(job, "waitpid", error);
        return false;
    }
    log_finish(job, event->si_pid, "exit", event->si_status);

    const struct graph_job *vertex = &scheduler->graph->jobs[index];
    for (size_t i = 0; i < vertex->successor_count; ++i) {
        size_t successor = vertex->successors[i];
        if (--scheduler->jobs[successor].remaining == 0) {
            enqueue_job(scheduler, successor);
        }
    }
    return true;
}

static int run_jobs(struct scheduler *scheduler)
{
    while (scheduler->ready_head != NO_JOB || scheduler->active_count > 0) {
        struct ready_job ready = {.index = NO_JOB};
        if (scheduler->active_count < scheduler->limit) {
            ready = find_runnable(scheduler);
        }
        if (scheduler->active_count > 0) {
            siginfo_t event = {0};
            /* Keep failed leaders waitable so cancellation can safely address their groups. */
            int options = WEXITED | WNOWAIT;
            if (ready.index != NO_JOB) {
                options |= WNOHANG;
            }
            int observed;
            do {
                observed = waitid(P_ALL, 0, &event, options);
            } while (observed == -1 && errno == EINTR);
            if (observed == -1) {
                if (errno == ECHILD) {
                    scheduler->active_count = 0;
                }
                perror("waitid");
                return EXIT_FAILURE;
            }
            if (event.si_pid != 0) {
                if (!complete_job(scheduler, &event)) {
                    return EXIT_FAILURE;
                }
                continue;
            }
        }

        if (ready.index == NO_JOB) {
            fprintf(stderr, "no runnable job and no active process to release a mutex\n");
            return EXIT_FAILURE;
        }

        size_t index = ready.index;
        const struct job_config *job = &scheduler->config->jobs[index];
        remove_ready_job(scheduler, ready);
        set_mutex_busy(scheduler, index, true);
        int64_t started = monotonic_ns();
        pid_t pid = start_job(job);
        if (pid == -1) {
            set_mutex_busy(scheduler, index, false);
            return EXIT_FAILURE;
        }
        scheduler->active[scheduler->active_count++] = (struct active_job){pid, index};
        if (scheduler->active_count > scheduler->peak_active) {
            scheduler->peak_active = scheduler->active_count;
        }
        fprintf(stderr, "scheduler start time_ns=%" PRId64 " pid=%jd job=%s\n",
                started, (intmax_t)pid, job->name);
    }
    return EXIT_SUCCESS;
}

int scheduler_run(const struct config *config, const struct graph *graph)
{
    /* A caller may have inherited SIG_IGN for SIGCHLD across exec. */
    struct sigaction action = {.sa_handler = SIG_DFL};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGCHLD, &action, NULL) == -1) {
        perror("sigaction SIGCHLD");
        return EXIT_FAILURE;
    }

    int64_t started = monotonic_ns();
    size_t limit = config->max_jobs < graph->job_count ? config->max_jobs : graph->job_count;
    struct scheduler scheduler = {
        .config = config,
        .graph = graph,
        .jobs = calloc(graph->job_count, sizeof(*scheduler.jobs)),
        .ready_head = NO_JOB,
        .ready_tail = NO_JOB,
        .active = calloc(limit, sizeof(*scheduler.active)),
        .limit = limit,
    };
    if (config->mutex_count > 0) {
        scheduler.mutex_busy = calloc(config->mutex_count, sizeof(*scheduler.mutex_busy));
    }

    int result = EXIT_FAILURE;
    if (scheduler.jobs == NULL || scheduler.active == NULL ||
        (config->mutex_count > 0 && scheduler.mutex_busy == NULL)) {
        fprintf(stderr, "not enough memory to schedule jobs\n");
    } else {
        for (size_t i = 0; i < graph->job_count; ++i) {
            scheduler.jobs[i].remaining = graph->jobs[i].predecessor_count;
            if (scheduler.jobs[i].remaining == 0) {
                enqueue_job(&scheduler, i);
            }
        }
        result = run_jobs(&scheduler);
        if (result != EXIT_SUCCESS) {
            cancel_jobs(&scheduler);
        }
    }

    int64_t finished = monotonic_ns();
    int64_t elapsed = started >= 0 && finished >= started ? finished - started : -1;
    fprintf(stderr, "scheduler summary status=%s elapsed_ns=%" PRId64 " peak_active=%zu\n",
            result == EXIT_SUCCESS ? "ok" : "error", elapsed, scheduler.peak_active);

    free(scheduler.active);
    free(scheduler.mutex_busy);
    free(scheduler.jobs);
    return result;
}
