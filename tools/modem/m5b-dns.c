/* Tiny Kural-22-safe UDP/53 A-record resolver bound to a specific interface (e.g. rmnet0). */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc < 4) return 2;
	const char *iface = argv[1], *dns = argv[2], *host = argv[3];
	uint8_t q[256];
	int ql = 0;
	memset(q, 0, sizeof(q));
	q[0] = 0x12; q[1] = 0x34; q[2] = 0x01; q[5] = 0x01;
	ql = 12;
	const char *p = host;
	while (*p) {
		const char *dot = strchr(p, '.');
		size_t l = dot ? (size_t)(dot - p) : strlen(p);
		if (l == 0 || l > 63 || ql + (int)l + 6 >= (int)sizeof(q)) return 2;
		q[ql++] = (uint8_t)l;
		memcpy(q + ql, p, l);
		ql += (int)l;
		if (!dot) break;
		p = dot + 1;
	}
	q[ql++] = 0; q[ql++] = 0; q[ql++] = 1; q[ql++] = 0; q[ql++] = 1;

	int s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0) return 1;
	if (setsockopt(s, SOL_SOCKET, SO_BINDTODEVICE, iface, (socklen_t)strlen(iface) + 1) < 0) {
		close(s); return 1;
	}
	struct timeval tv = { 5, 0 };
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(53);
	if (inet_pton(AF_INET, dns, &sa.sin_addr) != 1) { close(s); return 2; }
	if (sendto(s, q, (size_t)ql, 0, (struct sockaddr *)&sa, sizeof(sa)) != ql) { close(s); return 1; }
	uint8_t r[512];
	ssize_t n = recvfrom(s, r, sizeof(r), 0, NULL, NULL);
	close(s);
	if (n < ql + 12) return 1;
	int anc = (r[6] << 8) | r[7];
	int idx = ql;
	for (int a = 0; a < anc && idx + 12 <= n; a++) {
		if ((r[idx] & 0xc0) == 0xc0) idx += 2;
		else {
			while (idx < n && r[idx]) idx += r[idx] + 1;
			idx++;
		}
		if (idx + 10 > n) break;
		int rt = (r[idx] << 8) | r[idx + 1];
		int rl = (r[idx + 8] << 8) | r[idx + 9];
		idx += 10;
		if (idx + rl > n) break;
		if (rt == 1 && rl == 4) {
			printf("%u.%u.%u.%u\n", r[idx], r[idx+1], r[idx+2], r[idx+3]);
			return 0;
		}
		idx += rl;
	}
	return 1;
}
