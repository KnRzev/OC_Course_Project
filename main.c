#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    char *name;
    char *command;
    char *depends;
} Job;

typedef struct {
    Job *jobs;
    size_t count;
} JobList;

static char *trim(char *text) {
    while (isspace((unsigned char)*text)) {
        text++;
    }

    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) {
        end--;
    }
    *end = '\0';
    return text;
}

static bool valid_job_name(const char *name) {
    if (*name == '\0') {
        return false;
    }

    for (const char *character = name; *character != '\0'; character++) {
        if (!isalnum((unsigned char)*character) &&
            *character != '_' && *character != '-' && *character != '.') {
            return false;
        }
    }
    return true;
}

static void config_error(const char *path, size_t line, const char *message) {
    fprintf(stderr, "%s:%zu: %s\n", path, line, message);
}

static Job *add_job(JobList *jobs, char *section, const char *path, size_t line) {
    size_t length = strlen(section);
    if (section[length - 1] != ']') {
        config_error(path, line, "Ожидается заголовок [имя_задачи].");
        return NULL;
    }

    section[length - 1] = '\0';
    char *name = trim(section + 1);
    if (!valid_job_name(name)) {
        config_error(path, line, "Некорректное имя задачи.");
        return NULL;
    }

    for (size_t index = 0; index < jobs->count; index++) {
        if (strcmp(jobs->jobs[index].name, name) == 0) {
            config_error(path, line, "Имя задачи уже используется.");
            return NULL;
        }
    }

    if (jobs->count >= SIZE_MAX / sizeof(*jobs->jobs)) {
        config_error(path, line, "Слишком много задач.");
        return NULL;
    }

    Job *expanded = realloc(jobs->jobs, (jobs->count + 1) * sizeof(*expanded));
    if (expanded == NULL) {
        perror("Не удалось выделить память для задач");
        return NULL;
    }
    jobs->jobs = expanded;

    char *copy = strdup(name);
    if (copy == NULL) {
        perror("Не удалось сохранить имя задачи");
        return NULL;
    }

    Job *job = &jobs->jobs[jobs->count++];
    *job = (Job){.name = copy};
    return job;
}

static bool read_field(Job *job, char *text, const char *path, size_t line) {
    if (job == NULL) {
        config_error(path, line, "Поле должно находиться внутри секции задачи.");
        return false;
    }

    char *equals = strchr(text, '=');
    if (equals == NULL) {
        config_error(path, line, "Ожидается запись имя=значение.");
        return false;
    }

    *equals = '\0';
    const char *key = trim(text);
    const char *value = trim(equals + 1);
    char **field;
    if (strcmp(key, "command") == 0) {
        field = &job->command;
        if (*value == '\0') {
            config_error(path, line, "Команда задачи пуста.");
            return false;
        }
    } else if (strcmp(key, "depends") == 0) {
        field = &job->depends;
    } else {
        config_error(path, line, "Ожидается поле command или depends.");
        return false;
    }

    if (*field != NULL) {
        config_error(path, line, "Поле задачи уже задано.");
        return false;
    }

    *field = strdup(value);
    if (*field == NULL) {
        perror("Не удалось сохранить поле задачи");
        return false;
    }
    return true;
}

static bool read_config(const char *path, JobList *jobs) {
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        perror(path);
        return false;
    }

    char *line = NULL;
    size_t capacity = 0;
    size_t line_number = 0;
    Job *job = NULL;
    bool ok = true;

    for (;;) {
        ssize_t length = getline(&line, &capacity, file);
        if (length < 0) {
            if (!feof(file)) {
                perror(path);
                ok = false;
            }
            break;
        }

        line_number++;
        if (memchr(line, '\0', (size_t)length) != NULL) {
            config_error(path, line_number, "Конфиг содержит нулевой байт.");
            ok = false;
            break;
        }

        char *text = trim(line);
        if (*text == '\0' || *text == '#' || *text == ';') {
            continue;
        }

        if (*text == '[') {
            job = add_job(jobs, text, path, line_number);
            ok = job != NULL;
        } else {
            ok = read_field(job, text, path, line_number);
        }
        if (!ok) {
            break;
        }
    }

    free(line);
    fclose(file);

    if (ok && jobs->count == 0) {
        fprintf(stderr, "%s: в конфиге нет задач.\n", path);
        return false;
    }

    for (size_t index = 0; ok && index < jobs->count; index++) {
        if (jobs->jobs[index].command == NULL) {
            fprintf(stderr, "%s: задача \"%s\" без поля command.\n",
                    path, jobs->jobs[index].name);
            return false;
        }
    }

    return ok;
}

static void free_jobs(JobList *jobs) {
    for (size_t index = 0; index < jobs->count; index++) {
        free(jobs->jobs[index].name);
        free(jobs->jobs[index].command);
        free(jobs->jobs[index].depends);
    }
    free(jobs->jobs);
}

typedef struct {
    size_t outgoing;
    size_t incoming;
    size_t prerequisites;
} Vertex;

typedef struct {
    size_t from;
    size_t to;
    size_t next_outgoing;
    size_t next_incoming;
} Edge;

typedef struct {
    Vertex *vertices;
    Edge *edges;
    size_t vertex_count;
    size_t edge_count;
} Graph;

static size_t count_dependencies(const JobList *jobs) {
    size_t total = 0;
    for (size_t index = 0; index < jobs->count; index++) {
        const char *depends = jobs->jobs[index].depends;
        if (depends == NULL || *depends == '\0') {
            continue;
        }
        total++;
        for (const char *character = depends; *character != '\0'; character++) {
            if (*character == ',') {
                total++;
            }
        }
    }
    return total;
}

static size_t find_job(const JobList *jobs, const char *name, size_t length) {
    for (size_t index = 0; index < jobs->count; index++) {
        const char *candidate = jobs->jobs[index].name;
        if (strlen(candidate) == length && strncmp(candidate, name, length) == 0) {
            return index;
        }
    }
    return SIZE_MAX;
}

static bool add_dependencies(Graph *graph, const JobList *jobs, size_t to) {
    const Job *job = &jobs->jobs[to];
    const char *entry = job->depends;
    if (entry == NULL || *entry == '\0') {
        return true;
    }

    Vertex *target = &graph->vertices[to];
    for (;;) {
        const char *comma = strchr(entry, ',');
        const char *end = comma == NULL ? entry + strlen(entry) : comma;
        const char *start = entry;
        while (start < end && isspace((unsigned char)*start)) {
            start++;
        }
        while (start < end && isspace((unsigned char)end[-1])) {
            end--;
        }

        if (start == end) {
            fprintf(stderr, "Задача \"%s\": пустое имя в списке depends.\n", job->name);
            return false;
        }

        size_t from = find_job(jobs, start, (size_t)(end - start));
        if (from == SIZE_MAX) {
            fprintf(stderr, "Задача \"%s\": неизвестная зависимость в depends=%s.\n",
                    job->name, job->depends);
            return false;
        }

        for (size_t edge = target->incoming; edge != SIZE_MAX;
             edge = graph->edges[edge].next_incoming) {
            if (graph->edges[edge].from == from) {
                fprintf(stderr, "Задача \"%s\": зависимость \"%s\" указана повторно.\n",
                        job->name, jobs->jobs[from].name);
                return false;
            }
        }

        Vertex *source = &graph->vertices[from];
        size_t index = graph->edge_count++;
        graph->edges[index] = (Edge){
            .from = from,
            .to = to,
            .next_outgoing = source->outgoing,
            .next_incoming = target->incoming
        };
        source->outgoing = index;
        target->incoming = index;
        target->prerequisites++;

        if (comma == NULL) {
            return true;
        }
        entry = comma + 1;
    }
}

static bool build_graph(const JobList *jobs, Graph *graph) {
    graph->vertex_count = jobs->count;
    size_t edge_capacity = count_dependencies(jobs);
    if (edge_capacity > SIZE_MAX / sizeof(*graph->edges)) {
        fputs("Слишком много зависимостей.\n", stderr);
        return false;
    }

    graph->vertices = calloc(jobs->count, sizeof(*graph->vertices));
    if (graph->vertices == NULL) {
        perror("Не удалось выделить память для графа");
        return false;
    }

    if (edge_capacity > 0) {
        graph->edges = malloc(edge_capacity * sizeof(*graph->edges));
        if (graph->edges == NULL) {
            perror("Не удалось выделить память для зависимостей");
            return false;
        }
    }

    for (size_t index = 0; index < jobs->count; index++) {
        graph->vertices[index].outgoing = SIZE_MAX;
        graph->vertices[index].incoming = SIZE_MAX;
    }

    for (size_t index = 0; index < jobs->count; index++) {
        if (!add_dependencies(graph, jobs, index)) {
            return false;
        }
    }
    return true;
}

static bool check_connected(const Graph *graph, size_t *queue) {
    bool *seen = calloc(graph->vertex_count, sizeof(*seen));
    if (seen == NULL) {
        perror("Не удалось выделить память для обхода графа");
        return false;
    }

    size_t count = 1;
    queue[0] = 0;
    seen[0] = true;
    for (size_t head = 0; head < count; head++) {
        const Vertex *vertex = &graph->vertices[queue[head]];

        for (size_t edge = vertex->outgoing; edge != SIZE_MAX;
             edge = graph->edges[edge].next_outgoing) {
            size_t neighbor = graph->edges[edge].to;
            if (!seen[neighbor]) {
                seen[neighbor] = true;
                queue[count++] = neighbor;
            }
        }

        for (size_t edge = vertex->incoming; edge != SIZE_MAX;
             edge = graph->edges[edge].next_incoming) {
            size_t neighbor = graph->edges[edge].from;
            if (!seen[neighbor]) {
                seen[neighbor] = true;
                queue[count++] = neighbor;
            }
        }
    }

    free(seen);
    if (count != graph->vertex_count) {
        fputs("Граф содержит несколько компонент связности.\n", stderr);
        return false;
    }
    return true;
}

static bool topological_order(Graph *graph, size_t *order) {
    size_t count = 0;
    bool has_finish = false;
    for (size_t index = 0; index < graph->vertex_count; index++) {
        if (graph->vertices[index].prerequisites == 0) {
            order[count++] = index;
        }
        if (graph->vertices[index].outgoing == SIZE_MAX) {
            has_finish = true;
        }
    }
    bool has_start = count > 0;

    for (size_t head = 0; head < count; head++) {
        size_t job = order[head];
        for (size_t edge = graph->vertices[job].outgoing; edge != SIZE_MAX;
             edge = graph->edges[edge].next_outgoing) {
            size_t next = graph->edges[edge].to;
            graph->vertices[next].prerequisites--;
            if (graph->vertices[next].prerequisites == 0) {
                order[count++] = next;
            }
        }
    }

    if (count != graph->vertex_count) {
        fputs("Граф содержит цикл зависимостей.\n", stderr);
        return false;
    }
    if (!has_start || !has_finish) {
        fputs("Граф должен содержать стартовые и завершающие задачи.\n", stderr);
        return false;
    }
    return true;
}

static bool build_order(const JobList *jobs, size_t *order) {
    Graph graph = {0};
    bool ok = build_graph(jobs, &graph) &&
              check_connected(&graph, order) &&
              topological_order(&graph, order);
    free(graph.edges);
    free(graph.vertices);
    return ok;
}

static bool wait_for_job(const Job *job, pid_t pid) {
    int status;
    pid_t finished;
    do {
        finished = waitpid(pid, &status, 0);
    } while (finished == -1 && errno == EINTR);

    if (finished == -1) {
        perror("Не удалось дождаться дочернего процесса");
        return false;
    }

    if (WIFEXITED(status)) {
        int code = WEXITSTATUS(status);
        if (code == 0) {
            printf("Задача %s: выполнена.\n", job->name);
            return true;
        }

        fprintf(stderr, "Задача %s: завершилась с кодом %d.\n", job->name, code);
        return false;
    }

    if (WIFSIGNALED(status)) {
        fprintf(stderr, "Задача %s: завершилась по сигналу %d.\n",
                job->name, WTERMSIG(status));
        return false;
    }

    fprintf(stderr, "Задача %s: неожиданное состояние процесса.\n", job->name);
    return false;
}

static bool run_jobs(const JobList *jobs, const size_t *order) {
    for (size_t index = 0; index < jobs->count; index++) {
        const Job *job = &jobs->jobs[order[index]];
        printf("Задача %s: запуск.\n", job->name);
        fflush(stdout);

        pid_t pid = fork();
        if (pid == -1) {
            perror("Не удалось создать дочерний процесс");
            return false;
        }
        if (pid == 0) {
            execl("/bin/sh", "sh", "-c", job->command, (char *)NULL);
            perror("Не удалось запустить /bin/sh");
            _exit(127);
        }

        if (!wait_for_job(job, pid)) {
            return false;
        }
    }

    return true;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "Использование: %s путь_к_конфигу.ini\n", argv[0]);
        return EXIT_FAILURE;
    }

    JobList jobs = {0};
    if (!read_config(argv[1], &jobs)) {
        free_jobs(&jobs);
        return EXIT_FAILURE;
    }

    size_t *order = calloc(jobs.count, sizeof(*order));
    if (order == NULL) {
        perror("Не удалось выделить память для порядка запуска");
        free_jobs(&jobs);
        return EXIT_FAILURE;
    }

    bool ok = build_order(&jobs, order);
    if (ok) {
        ok = run_jobs(&jobs, order);
        if (ok) {
            puts("Граф выполнен успешно.");
        } else {
            fputs("Выполнение графа остановлено.\n", stderr);
        }
    }

    free(order);
    free_jobs(&jobs);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
