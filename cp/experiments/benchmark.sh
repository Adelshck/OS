#!/bin/sh
set -eu
export LC_ALL=C

if [ "$#" -gt 1 ]; then
    printf 'Usage: %s [samples.csv]\n' "$0" >&2
    exit 2
fi

project_dir=$(CDPATH= cd "$(dirname "$0")/.." && pwd)
scheduler="$project_dir/dag_scheduler"
if [ ! -x "$scheduler" ]; then
    printf 'Build dag_scheduler first with make -C cp.\n' >&2
    exit 1
fi

repeats=5
worker_seconds=0.2
work_dir=$(mktemp -d)
trap 'rm -rf -- "$work_dir"' EXIT
trap 'exit 1' HUP INT TERM
samples="$work_dir/samples.csv"
log="$work_dir/scheduler.log"

write_config() {
    printf '[scheduler]\nmax_jobs=%s\n' "$2"
    if [ "$1" = shared ]; then
        printf '\n[mutexes]\nshared=1\n'
    fi

    for worker in 1 2 3 4; do
        printf '\n[job worker%s]\ncommand=sleep %s\n' "$worker" "$worker_seconds"
        if [ "$1" = shared ] && [ "$worker" -le 2 ]; then
            printf 'mutex=shared\n'
        fi
    done
    printf '\n[job finish]\ncommand=true\ndepends=worker1,worker2,worker3,worker4\n'
}

read_metrics() {
    awk -v limit="$1" '
        $1 == "scheduler" && $2 == "summary" {
            count++
            if (NF == 5 && $3 == "status=ok" &&
                $4 ~ /^elapsed_ns=[0-9]+$/ && $5 ~ /^peak_active=[0-9]+$/) {
                elapsed = $4
                peak = $5
                sub(/^elapsed_ns=/, "", elapsed)
                sub(/^peak_active=/, "", peak)
            }
        }
        END {
            if (count != 1 || elapsed + 0 <= 0 || peak + 0 < 1 || peak + 0 > limit) {
                exit 1
            }
            printf "%s,%s\n", elapsed, peak
        }
    ' "$log"
}

run_sample() {
    config="$work_dir/case.ini"
    write_config "$1" "$2" > "$config"
    if ! timeout -k 1s 8s "$scheduler" "$config" > /dev/null 2> "$log" ||
       ! metrics=$(read_metrics "$2"); then
        printf 'Measurement failed (mutex=%s, max_jobs=%s, repeat=%s).\n' "$1" "$2" "$3" >&2
        cat "$log" >&2
        return 1
    fi
    printf '%s,%s,%s,%s\n' "$1" "$2" "$3" "$metrics" >> "$samples"
}

trial=1
while [ "$trial" -le "$repeats" ]; do
    for mode in none shared; do
        for limit in 1 2 4; do
            run_sample "$mode" "$limit" "$trial"
        done
    done
    trial=$((trial + 1))
done

sort -t, -k1,1 -k2,2n -k4,4n "$samples" > "$work_dir/sorted.csv"

printf 'Four workers sleeping %s s each. %s runs per configuration.\n\n' "$worker_seconds" "$repeats"
awk -F, -v repeats="$repeats" '
    {
        key = $1 SUBSEP $2
        if (++count[key] == (repeats + 1) / 2) {
            median[key] = $4
        }
        if ($5 + 0 > peak[key]) {
            peak[key] = $5 + 0
        }
    }
    END {
        split("none shared", modes, " ")
        split("1 2 4", limits, " ")
        print "| Mutex | max_jobs | Median, ms | Peak active jobs | Speedup |"
        print "| --- | ---: | ---: | ---: | ---: |"
        for (i = 1; i <= 2; i++) {
            baseline = median[modes[i] SUBSEP 1]
            for (j = 1; j <= 3; j++) {
                key = modes[i] SUBSEP limits[j]
                if (count[key] != repeats || median[key] <= 0 || baseline <= 0) {
                    exit 1
                }
                printf "| %s | %s | %.3f | %d | %.3f |\n",
                       modes[i], limits[j], median[key] / 1000000, peak[key], baseline / median[key]
            }
        }
    }
' "$work_dir/sorted.csv"

if [ "$#" -eq 1 ]; then
    { printf 'mutex,max_jobs,repeat,elapsed_ns,peak_active\n'; cat "$samples"; } > "$1"
fi
