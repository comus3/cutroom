/* tui: the terminal UI. Tools on the left, the selected tool's parameters as a form, the job
 * queue below. Everything it starts is the same command a person could type. */
#ifndef CR_TUI_H
#define CR_TUI_H

/* Runs until the user leaves. The exit status of the program. */
int cr_tui_run(void);

#endif
