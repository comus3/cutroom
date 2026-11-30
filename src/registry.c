/* registry: every built-in tool, in the order the terminal UI lists them. */
#include "tools.h"

extern const struct cr_tool cr_tool_beat;
extern const struct cr_tool cr_tool_scan;
extern const struct cr_tool cr_tool_clipinfo;
extern const struct cr_tool cr_tool_plan;
extern const struct cr_tool cr_tool_render;
extern const struct cr_tool cr_tool_extras;

extern const struct cr_tool cr_tool_ingest;
extern const struct cr_tool cr_tool_proxy;
extern const struct cr_tool cr_tool_intra;
extern const struct cr_tool cr_tool_sheet;
extern const struct cr_tool cr_tool_mosh;
extern const struct cr_tool cr_tool_rot;
extern const struct cr_tool cr_tool_chunks;
extern const struct cr_tool cr_tool_master;

const struct cr_tool *const cr_tools[] = {
    /* Music */
    &cr_tool_beat,
    /* Footage */
    &cr_tool_ingest,
    &cr_tool_scan,
    &cr_tool_clipinfo,
    &cr_tool_proxy,
    &cr_tool_intra,
    &cr_tool_sheet,
    /* Edit */
    &cr_tool_plan,
    &cr_tool_render,
    &cr_tool_extras,
    /* Effects */
    &cr_tool_mosh,
    &cr_tool_rot,
    /* Output */
    &cr_tool_chunks,
    &cr_tool_master,
};
const size_t cr_tool_count = sizeof cr_tools / sizeof cr_tools[0];
