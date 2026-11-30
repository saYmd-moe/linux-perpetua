// SPDX-License-Identifier: GPL-2.0-only
/*
 * reboot-to: restart with a reason the bootloader reads, such as
 * "bootloader" (fastboot) or "recovery". busybox's reboot takes none.
 */
#include <linux/reboot.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc != 2 || (strcmp(argv[1], "bootloader") && strcmp(argv[1], "recovery"))) {
		fprintf(stderr, "usage: reboot-to bootloader|recovery\n");
		return 2;
	}
	sync();
	syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
		LINUX_REBOOT_CMD_RESTART2, argv[1]);
	perror("reboot-to");
	return 1;
}
