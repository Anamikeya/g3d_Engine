/* The commands an agent can use. One table drives checking, running and help. */
#ifndef G3D_COMMANDS_H
#define G3D_COMMANDS_H

#include "scene.h"

#include "cJSON.h"

typedef struct { uint8_t *png; size_t size; } g3d_preview;

typedef struct { g3d_scene scene; int log_size; } g3d_snapshot;

typedef struct {
    g3d_scene scene;
    cJSON *log; /* commands that made the scene, for save_script */
    g3d_snapshot *history;
    int history_count;
    const char *root; /* folder that relative paths start from */
    bool confined;    /* refuse paths that lead out of it */
    g3d_preview *previews; /* images rendered by the last run */
    int preview_count, preview_capacity;
} g3d_session;

g3d_session g3d_session_new(const char *root, bool confined);
void g3d_session_free(g3d_session *session);

/* Runs a list of commands. If one fails, the scene goes back to how it was
   before the list. The caller deletes the result. */
cJSON *g3d_run(g3d_session *session, const cJSON *commands);

/* Text about one command, or a summary of all with NULL. The caller frees it.
   Returns NULL for an unknown command. */
char *g3d_help(const char *command);
/* The names of all commands, as a JSON array. */
cJSON *g3d_command_names(void);

#endif
