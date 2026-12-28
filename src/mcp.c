#include "mcp.h"

#include "commands.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SCENES 16
#define MODERN "2026-07-28" /* first revision without a handshake */

static const char *const versions[] = { MODERN, "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05" };
enum { VERSION_COUNT = sizeof versions / sizeof *versions };

typedef struct { char name[G3D_NAME_MAX]; g3d_session session; } workspace;
static workspace scenes[MAX_SCENES];
static int scene_count;

static const char instructions[] =
    "g3d builds game-ready 3D assets for mobile games. Send lists of commands with the run tool; the scene is kept "
    "between calls. Units are metres, Y is up and the front faces +Z.\n"
    "Work like this: 1) Make one trim_sheet with a strip for every real material the asset or kit needs. 2) Build the "
    "main shapes with add, then render and compare with the request. 3) Add detail with inset, extrude and bevel. "
    "4) assign faces to strips. 5) render from iso, iso_back and front, and fix what looks wrong. 6) inspect, and solve "
    "the problems it lists. 7) export, and read the warnings. For several assets that share textures, export each with "
    "the same textures folder.\n"
    "Lists are all or nothing: if a command fails, none of the list applies. Call help before using a command for the "
    "first time.";

static bool known_version(const char *version)
{
    for (int i = 0; i < VERSION_COUNT; i++)
        if (!strcmp(versions[i], version))
            return true;
    return false;
}

static void add_property(cJSON *properties, const char *name, const char *type, const char *description)
{
    cJSON *property = cJSON_AddObjectToObject(properties, name);
    cJSON_AddStringToObject(property, "type", type);
    cJSON_AddStringToObject(property, "description", description);
}

static cJSON *tool(const char *name, const char *title, const char *description, cJSON **properties)
{
    cJSON *t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "name", name);
    cJSON_AddStringToObject(t, "title", title);
    cJSON_AddStringToObject(t, "description", description);
    cJSON *schema = cJSON_AddObjectToObject(t, "inputSchema");
    cJSON_AddStringToObject(schema, "type", "object");
    *properties = cJSON_AddObjectToObject(schema, "properties");
    return t;
}

static cJSON *tool_list(void)
{
    static const char intro[] =
        "Run a list of 3D modelling commands and get their results, plus any rendered images. Example: "
        "[{\"op\":\"add\",\"name\":\"body\",\"shape\":\"box\",\"size\":[1,1,1]},{\"op\":\"bevel\",\"object\":\"body\","
        "\"amount\":0.03},{\"op\":\"render\"}]. Commands (* marks required parameters; call help for details):\n";
    char *summary = g3d_help(NULL);
    size_t size = sizeof intro + strlen(summary);
    char *description = g3d_alloc(size, 1);
    snprintf(description, size, "%s%s", intro, summary);
    cJSON *tools = cJSON_CreateArray(), *properties;

    cJSON *run = tool("run", "Run modelling commands", description, &properties);
    cJSON *list = cJSON_AddObjectToObject(properties, "commands");
    cJSON_AddStringToObject(list, "type", "array");
    cJSON *item = cJSON_AddObjectToObject(list, "items");
    cJSON_AddStringToObject(item, "type", "object");
    cJSON *op = cJSON_AddObjectToObject(cJSON_AddObjectToObject(item, "properties"), "op");
    cJSON_AddStringToObject(op, "type", "string");
    cJSON_AddItemToObject(op, "enum", g3d_command_names());
    cJSON_AddItemToArray(cJSON_AddArrayToObject(item, "required"), cJSON_CreateString("op"));
    add_property(properties, "scene", "string",
                 "Name of the scene to work in, made on first use. Use different names for unrelated work. Default: main.");
    cJSON_AddItemToArray(cJSON_AddArrayToObject(cJSON_GetObjectItem(run, "inputSchema"), "required"),
                         cJSON_CreateString("commands"));
    cJSON_AddItemToArray(tools, run);

    cJSON *help = tool("help", "Command reference", "Explain every parameter of one or more commands.", &properties);
    list = cJSON_AddObjectToObject(properties, "commands");
    cJSON_AddStringToObject(list, "type", "array");
    item = cJSON_AddObjectToObject(list, "items");
    cJSON_AddStringToObject(item, "type", "string");
    cJSON_AddItemToObject(item, "enum", g3d_command_names());
    cJSON_AddItemToArray(cJSON_AddArrayToObject(cJSON_GetObjectItem(help, "inputSchema"), "required"),
                         cJSON_CreateString("commands"));
    cJSON_AddBoolToObject(cJSON_AddObjectToObject(help, "annotations"), "readOnlyHint", true);
    cJSON_AddItemToArray(tools, help);
    free(description);
    free(summary);
    return tools;
}

static char *base64(const uint8_t *data, size_t size)
{
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = g3d_alloc((size + 2) / 3 * 4 + 1, 1), *end = out;
    for (size_t i = 0; i < size; i += 3) {
        uint32_t bits = (uint32_t)data[i] << 16 | (i + 1 < size ? (uint32_t)data[i + 1] << 8 : 0) |
                        (i + 2 < size ? data[i + 2] : 0);
        *end++ = digits[bits >> 18];
        *end++ = digits[bits >> 12 & 63];
        *end++ = i + 1 < size ? digits[bits >> 6 & 63] : '=';
        *end++ = i + 2 < size ? digits[bits & 63] : '=';
    }
    return out;
}

static cJSON *text_result(const char *text, bool failed)
{
    cJSON *result = cJSON_CreateObject(), *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "type", "text");
    cJSON_AddStringToObject(item, "text", text);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(result, "content"), item);
    if (failed)
        cJSON_AddBoolToObject(result, "isError", true);
    return result;
}

static g3d_session *find_scene(const char *name, const char *root)
{
    for (int i = 0; i < scene_count; i++)
        if (!strcmp(scenes[i].name, name))
            return &scenes[i].session;
    if (!*name || strlen(name) >= G3D_NAME_MAX || scene_count == MAX_SCENES)
        return NULL;
    workspace *space = &scenes[scene_count++];
    snprintf(space->name, sizeof space->name, "%s", name);
    space->session = g3d_session_new(root, true);
    return &space->session;
}

static cJSON *call_run(const cJSON *arguments, const char *root)
{
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(arguments, "scene");
    if (name && !cJSON_IsString(name))
        return text_result("'scene' must be text", true);
    g3d_session *session = find_scene(name ? name->valuestring : "main", root);
    if (!session)
        return text_result("the scene name is not valid, or 16 scenes are already open", true);
    cJSON *answer = g3d_run(session, cJSON_GetObjectItemCaseSensitive(arguments, "commands"));
    char *text = cJSON_PrintUnformatted(answer);
    cJSON *result = text_result(text, !cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    for (int i = 0; i < session->preview_count; i++) {
        char *data = base64(session->previews[i].png, session->previews[i].size);
        cJSON *image = cJSON_CreateObject();
        cJSON_AddStringToObject(image, "type", "image");
        cJSON_AddStringToObject(image, "data", data);
        cJSON_AddStringToObject(image, "mimeType", "image/png");
        cJSON_AddItemToArray(cJSON_GetObjectItem(result, "content"), image);
        free(data);
    }
    cJSON_free(text);
    cJSON_Delete(answer);
    return result;
}

static cJSON *call_help(const cJSON *arguments)
{
    const cJSON *name, *names = cJSON_GetObjectItemCaseSensitive(arguments, "commands");
    cJSON *result = NULL;
    if (!cJSON_IsArray(names) || !cJSON_GetArraySize(names))
        return text_result("'commands' must be a list of command names", true);
    cJSON_ArrayForEach(name, names)
    {
        char *text = cJSON_IsString(name) ? g3d_help(name->valuestring) : NULL;
        if (!text) {
            cJSON_Delete(result);
            return text_result("there is no such command; the run tool's description lists them all", true);
        }
        if (result) {
            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "type", "text");
            cJSON_AddStringToObject(item, "text", text);
            cJSON_AddItemToArray(cJSON_GetObjectItem(result, "content"), item);
        } else {
            result = text_result(text, false);
        }
        free(text);
    }
    return result;
}

static cJSON *server_info(void)
{
    cJSON *info = cJSON_CreateObject();
    cJSON_AddStringToObject(info, "name", "g3d");
    cJSON_AddStringToObject(info, "version", G3D_VERSION);
    return info;
}

static cJSON *capabilities(void)
{
    cJSON *object = cJSON_CreateObject();
    cJSON_AddObjectToObject(object, "tools");
    return object;
}

static void reply(const cJSON *id, const char *key, cJSON *value)
{
    cJSON *message = cJSON_CreateObject();
    cJSON_AddStringToObject(message, "jsonrpc", "2.0");
    cJSON_AddItemToObject(message, "id", id ? cJSON_Duplicate(id, true) : cJSON_CreateNull());
    cJSON_AddItemToObject(message, key, value);
    char *text = cJSON_PrintUnformatted(message);
    puts(text);
    fflush(stdout);
    cJSON_free(text);
    cJSON_Delete(message);
}

static cJSON *reply_error(const cJSON *id, int code, const char *text)
{
    cJSON *error = cJSON_CreateObject();
    cJSON_AddNumberToObject(error, "code", code);
    cJSON_AddStringToObject(error, "message", text);
    reply(id, "error", error);
    return NULL;
}

static cJSON *version_list(void)
{
    cJSON *list = cJSON_CreateArray();
    for (int i = 0; i < VERSION_COUNT; i++)
        cJSON_AddItemToArray(list, cJSON_CreateString(versions[i]));
    return list;
}

/* Answers one request. Returns the result, or NULL when an error was sent. */
static cJSON *answer(const char *method, const cJSON *id, const cJSON *params, const char *root)
{
    if (!strcmp(method, "initialize")) {
        const cJSON *wanted = cJSON_GetObjectItemCaseSensitive(params, "protocolVersion");
        /* Clients that shake hands speak an older revision by definition. */
        bool usable = cJSON_IsString(wanted) && known_version(wanted->valuestring) && strcmp(wanted->valuestring, MODERN);
        cJSON *result = cJSON_CreateObject();
        cJSON_AddStringToObject(result, "protocolVersion", usable ? wanted->valuestring : versions[1]);
        cJSON_AddItemToObject(result, "capabilities", capabilities());
        cJSON_AddItemToObject(result, "serverInfo", server_info());
        cJSON_AddStringToObject(result, "instructions", instructions);
        return result;
    }
    if (!strcmp(method, "server/discover")) {
        cJSON *result = cJSON_CreateObject();
        cJSON_AddItemToObject(result, "supportedVersions", version_list());
        cJSON_AddItemToObject(result, "capabilities", capabilities());
        cJSON_AddStringToObject(result, "instructions", instructions);
        return result;
    }
    if (!strcmp(method, "ping"))
        return cJSON_CreateObject();
    if (!strcmp(method, "tools/list")) {
        cJSON *result = cJSON_CreateObject();
        cJSON_AddItemToObject(result, "tools", tool_list());
        return result;
    }
    if (strcmp(method, "tools/call"))
        return reply_error(id, -32601, "Method not found");
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(params, "name");
    const cJSON *arguments = cJSON_GetObjectItemCaseSensitive(params, "arguments");
    if (cJSON_IsString(name) && !strcmp(name->valuestring, "run"))
        return call_run(arguments, root);
    if (cJSON_IsString(name) && !strcmp(name->valuestring, "help"))
        return call_help(arguments);
    return reply_error(id, -32602, "Unknown tool; the tools are run and help");
}

static void handle(const cJSON *message, const char *root)
{
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(message, "id");
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(message, "method");
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(message, "params");
    if (!cJSON_IsObject(message) || !cJSON_IsString(method)) {
        reply_error(id, -32600, "Invalid request");
        return;
    }
    if (!id)
        return; /* a notification; none of them need action */
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(params, "_meta"),
                                                            "io.modelcontextprotocol/protocolVersion");
    if (version && (!cJSON_IsString(version) || strcmp(version->valuestring, MODERN))) {
        cJSON *error = cJSON_CreateObject();
        cJSON_AddNumberToObject(error, "code", -32022);
        cJSON_AddStringToObject(error, "message", "Unsupported protocol version");
        cJSON *data = cJSON_AddObjectToObject(error, "data");
        cJSON_AddItemToObject(data, "supported", version_list());
        cJSON_AddItemToObject(data, "requested", cJSON_Duplicate(version, true));
        reply(id, "error", error);
        return;
    }
    cJSON *result = answer(method->valuestring, id, params, root);
    if (!result)
        return;
    if (version) {
        cJSON_AddStringToObject(result, "resultType", "complete");
        cJSON_AddItemToObject(cJSON_AddObjectToObject(result, "_meta"), "io.modelcontextprotocol/serverInfo", server_info());
        if (strcmp(method->valuestring, "tools/call")) {
            cJSON_AddNumberToObject(result, "ttlMs", 3600000);
            cJSON_AddStringToObject(result, "cacheScope", "public");
        }
    }
    reply(id, "result", result);
}

int g3d_mcp_serve(const char *root)
{
    char *line = NULL;
    int size = 0, capacity = 0, c;
    do {
        c = getchar();
        if (c != '\n' && c != EOF) {
            G3D_RESERVE(line, capacity, size + 1);
            line[size++] = (char)c;
            continue;
        }
        while (size && (line[size - 1] == '\r' || line[size - 1] == ' '))
            size--;
        if (size) {
            cJSON *message = cJSON_ParseWithLength(line, (size_t)size);
            if (message)
                handle(message, root);
            else
                reply_error(NULL, -32700, "Parse error");
            cJSON_Delete(message);
        }
        size = 0;
    } while (c != EOF);
    free(line);
    for (int i = 0; i < scene_count; i++)
        g3d_session_free(&scenes[i].session);
    return 0;
}
