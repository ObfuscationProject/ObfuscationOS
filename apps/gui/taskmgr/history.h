/* Keep missing counters and resets distinct from idle periods. */
#ifndef OK_TASKS_HISTORY_H
#define OK_TASKS_HISTORY_H
#include <limits.h>
#include <stdio.h>
#include <string.h>

void tasks_parse_processors(const char* text, tasks_totals* totals)
{
    for (const char* line = text; line && *line;)
    {
        const char* end = strchr(line, '\n');
        if (!end)
        {
            break;
        }
        unsigned id;
        int start = 0;
        if (line[0] == 'c' && line[1] == 'p' && line[2] == 'u' && line[3] >= '0' && line[3] <= '9'
            && sscanf(line, "cpu%u%n", &id, &start) == 1 && id < TASKS_CPUS && line[start] == ' ')
        {
            char data[256] = "cpu";
            size_t size = (size_t)(end - line) - (size_t)start;
            if (size < sizeof(data) - 3)
            {
                memcpy(data + 3, line + start, size);
                tasks_parse_cpu(data, &totals->busy[id], &totals->all[id]);
            }
        }
        line = end + 1;
    }
}

void tasks_parse_traffic(const char* text, int disk, tasks_totals* totals)
{
    for (const char* line = text; line && *line;)
    {
        const char* end = strchr(line, '\n');
        if (!end)
        {
            break;
        }
        size_t size = (size_t)(end - line);
        char data[512];
        if (size < sizeof(data))
        {
            memcpy(data, line, size);
            data[size] = 0;
            unsigned long long a, b;
            if (disk)
            {
                char device[64];
                if (sscanf(data, "%*u %*u %63s %*u %*u %llu %*u %*u %*u %llu", device, &a, &b) == 3)
                {
                    /* Avoid counting partitions as well as the whole device. */
                    size_t n = strlen(device);
                    int numbered =
                        !strncmp(device, "nvme", 4) || !strncmp(device, "mmcblk", 6) || !strncmp(device, "dm-", 3);
                    if (device[n - 1] < '0' || device[n - 1] > '9' || (numbered && !strchr(device, 'p')))
                    {
                        totals->disk += (a + b) * 512;
                        totals->have_disk = 1;
                    }
                }
            }
            else
            {
                char* fields = strchr(data, ':');
                if (fields && sscanf(fields + 1, "%llu %*u %*u %*u %*u %*u %*u %*u %llu", &a, &b) == 2)
                {
                    totals->network += a + b;
                    totals->have_network = 1;
                }
            }
        }
        line = end + 1;
    }
}

static int rate(int valid, unsigned long long before, unsigned long long now, unsigned long long elapsed)
{
    if (!valid || !elapsed || now < before)
    {
        return -1;
    }
    unsigned long long delta = now - before;
    if (delta > ULLONG_MAX / 100)
    {
        return INT_MAX;
    }
    unsigned long long value = delta * 100 / elapsed;
    return value > INT_MAX ? INT_MAX : (int)value;
}

void tasks_history_add(tasks_history* h, const tasks_snapshot* sample, unsigned long long elapsed)
{
    const tasks_totals* t = &sample->totals;
    int at = h->next;
    for (int i = 0; i < TASKS_CPUS; i++)
    {
        unsigned long long span = t->all[i] - h->last.all[i], busy = t->busy[i] - h->last.busy[i];
        int valid =
            elapsed && h->last.all[i] && t->all[i] > h->last.all[i] && t->busy[i] >= h->last.busy[i] && busy <= span;
        h->values[i][at] = valid ? (int)(busy * 1000 / span) : -1;
    }
    unsigned long total = sample->total_kb, free_kb = sample->free_kb;
    h->values[TASKS_MEMORY_GRAPH][at] =
        total && total >= free_kb ? (int)((unsigned long long)(total - free_kb) * 1000 / total) : -1;
    h->values[TASKS_NET_GRAPH][at] =
        rate(h->last.have_network && t->have_network, h->last.network, t->network, elapsed);
    h->values[TASKS_DISK_GRAPH][at] = rate(h->last.have_disk && t->have_disk, h->last.disk, t->disk, elapsed);
    h->last = *t;
    h->next = (at + 1) % TASKS_POINTS;
    if (h->count < TASKS_POINTS)
    {
        ++h->count;
    }
}

int tasks_interval(int requested, unsigned long long cost_us, int focused)
{
    /* At most 0.8 percent, with four times the headroom in the background. */
    unsigned long long budget = cost_us / 8 + 1;
    unsigned long long delay = budget > (unsigned)requested ? budget : (unsigned)requested;
    if (!focused)
    {
        delay *= 4;
    }
    return delay > INT_MAX ? INT_MAX : (int)delay;
}
#endif
