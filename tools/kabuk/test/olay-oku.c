// SPDX-License-Identifier: GPL-2.0
/* Masa sinamasi: bekci yerine FIFO'yu (RDWR) acar, input_event kayitlarini "tip kod deger" olarak yazdirir.
 *   olay-oku FIFO SURE_SN
 */
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	struct input_event e;
	struct timespec t0, t;
	int fd, sure;

	if (argc < 3)
		return 2;
	fd = open(argv[1], O_RDWR | O_NONBLOCK);
	if (fd < 0)
		return 1;
	setvbuf(stdout, NULL, _IOLBF, 0);
	sure = atoi(argv[2]) * 1000;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		struct pollfd p = { fd, POLLIN, 0 };
		long gec;

		clock_gettime(CLOCK_MONOTONIC, &t);
		gec = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
		if (gec >= sure)
			break;
		if (poll(&p, 1, (int)(sure - gec)) > 0 && read(fd, &e, sizeof(e)) == (ssize_t)sizeof(e)) {
			clock_gettime(CLOCK_MONOTONIC, &t);
			gec = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
			printf("%ld ms: tip=%d kod=%d deger=%d\n", gec, e.type, e.code, e.value);
		}
	}
	return 0;
}
