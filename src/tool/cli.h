#ifndef CLI_H
#define CLI_H
#include <exec/types.h>
#define CLI_NO_ARGS (-1L)
/* Run the command line; CLI_NO_ARGS when there were no arguments (= window). */
LONG cli_run(void);
#endif
