/* host_main.c - Linux iSCSIMount command line (the same CLI as on the Amiga). */
#include <stdio.h>
#include "amiga_compat.h"
#include "cli.h"
#include "locale_support.h"

int    host_argc;
char **host_argv;

int main(int argc, char **argv)
{
	LONG rc;
	host_argc = argc;
	host_argv = argv;
	LocaleOpen();
	rc = cli_run();
	LocaleClose();
	if (rc == CLI_NO_ARGS) {
		printf("iSCSIMount (host build): give arguments, see iSCSIMount ?\n");
		return 5;
	}
	return (int)rc;
}
