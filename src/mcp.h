/* Model Context Protocol server over stdin and stdout. */
#ifndef G3D_MCP_H
#define G3D_MCP_H

/* Serves until stdin closes. Files stay inside `root`. */
int g3d_mcp_serve(const char *root);

#endif
