/* host_guimain.c - entry point of the Linux window build.
 *
 * With arguments: the command line, the CLI.
 * Without: the Amiga window (src/gui.c) on the SDL2 layer. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "amiga_compat.h"
#include "host_gui.h"
#include "cli.h"
#include "gui.h"
#include "locale_support.h"

extern int    host_argc;
extern char **host_argv;

int main(int argc, char **argv)
{
    int rc;
    host_argc = argc;
    host_argv = argv;
    SetSignal(0, 0);
    if (argc > 1) {
        LONG r = cli_run();
        if (r == CLI_NO_ARGS) return 5;
        return (int)r;
    }
    if (!hostgui_init()) return 20;
    LocaleOpen();
    rc = gui_run();
    LocaleClose();
    hostgui_quit();
    return rc;
}
