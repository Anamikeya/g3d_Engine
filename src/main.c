#include "commands.h"
#include "mcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static const char usage[] =
    "g3d " G3D_VERSION ": a 3D modelling engine for AI agents that make mobile game assets\n\n"
    "  g3d run SCRIPT.json [--root DIR]  run a list of commands; '-' reads standard input\n"
    "  g3d mcp [--root DIR]              serve MCP over stdin and stdout; files stay in DIR\n"
    "  g3d help [COMMAND]                explain the commands\n\n"
    "Paths in commands start from DIR, which is the current folder by default.\n";

static bool read_script(const char *path, uint8_t **data, size_t *size)
{
    if (strcmp(path, "-"))
        return g3d_read_file(path, data, size);
    uint8_t *buffer = NULL;
    int used = 0, capacity = 0;
    size_t got;
    do {
        G3D_RESERVE(buffer, capacity, used + 4096);
        got = fread(buffer + used, 1, 4096, stdin);
        used += (int)got;
    } while (got);
    *data = buffer;
    *size = (size_t)used;
    return true;
}

static int run_script(const char *path, const char *root)
{
    uint8_t *data;
    size_t size;
    if (!read_script(path, &data, &size)) {
        fprintf(stderr, "g3d: %s\n", g3d_error());
        return 2;
    }
    const char *end = NULL;
    cJSON *script = cJSON_ParseWithLengthOpts((const char *)data, size, &end, false);
    if (!script) {
        int line = 1;
        for (const char *c = (const char *)data; end && c < end; c++)
            line += *c == '\n';
        fprintf(stderr, "g3d: '%s' is not valid JSON near line %d\n", path, line);
        free(data);
        return 2;
    }
    g3d_session session = g3d_session_new(root, false);
    cJSON *answer = g3d_run(&session, script);
    char *text = cJSON_Print(answer);
    puts(text);
    bool ok = cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok"));
    cJSON_free(text);
    cJSON_Delete(answer);
    cJSON_Delete(script);
    g3d_session_free(&session);
    free(data);
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    const char *words[2] = { "", NULL }, *root = ".";
    int count = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc)
            root = argv[++i];
        else if (count < 2 && strncmp(argv[i], "--", 2))
            words[count++] = argv[i];
        else
            words[0] = "", count = 2;
    }
    if (!strcmp(words[0], "run") && words[1])
        return run_script(words[1], root);
    if (!strcmp(words[0], "mcp") && !words[1])
        return g3d_mcp_serve(root);
    if (!strcmp(words[0], "help")) {
        char *text = g3d_help(words[1]);
        if (!text) {
            fprintf(stderr, "g3d: there is no command '%s'; run 'g3d help' for the list\n", words[1]);
            return 2;
        }
        printf("%s%s", words[1] ? "" : usage, words[1] ? "" : "\nCommands (* marks required parameters):\n");
        printf("%s", text);
        free(text);
        return 0;
    }
    fputs(usage, stderr);
    return 2;
}
