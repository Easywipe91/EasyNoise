#include <stdio.h>

#include "../app/selftest.h"

int main(void)
{
	/* The stand-in engine does not reduce noise, so only the pipeline is checked. */
	return en_selftest_run(stdout, 0);
}
