/* SPDX-License-Identifier: GPL-2.0 */
/*
 * kk-rfile-ram (G176): Userspace RAM-only RFILE proxy for Kirin 710 Balong CCPU.
 *
 * Security invariants (Kural 20 & Kural 22):
 *  - Real modem partitions (/dev/mmcblk0p*) are NEVER opened, mounted, or written.
 *  - Class (a) RO paths (/modem_secure, /mnt/modem/modem_secure, /mnvm2:0, /mnt/modem/mnvm2:0,
 *    /modem_fw, /vendor/modem/modem_fw) are served strictly O_RDONLY | O_NOFOLLOW from the
 *    RAM-loop mounts created by kk-modem-nv-ah. Any write/create/trunc/remove/rename -> -1.
 *  - Class (b) SCRATCH paths (/data/hisi_logs/modem_log, /modem_log) go ONLY into an ephemeral
 *    tmpfs scratch dir (/run/kk-rfile-ram) capped at 16 MiB and recursively deleted on exit.
 *  - Class (c) DENY: MASSRD/MASSWR (no cnf, matching 4.9), path traversal (".."), non-leading
 *    '/', control chars, and all other host paths -> -1 (nothing opened/written).
 *  - Kural 22: NEVER prints file contents, hex dumps, hashes, or content summaries. Audit log
 *    records ONLY seq, op, policy, masked_path, byte_count, ret.
 *
 * Compile for device (GLIBC <= 2.34):
 *   aarch64-linux-gnu-gcc -O2 -Wall -Wextra -D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE -o kk-rfile-ram kk-rfile-ram.c
 * Host unit test:
 *   gcc -O2 -Wall -Wextra -D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE -o kk-rfile-ram-host kk-rfile-ram.c && ./kk-rfile-ram-host --dene
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define RFILE_MAX_PAY		4064u
#define RFILE_HDR_CNF		16u
#define RFILE_STAT_CNF		120u	/* 16 + 104 */
#define RFILE_MAX_FD		64
#define RFILE_SCRATCH_CAP	(16u * 1024u * 1024u)

enum {
	OP_OPEN = 0, OP_CLOSE, OP_WRITE, OP_WRITE_SYNC, OP_READ, OP_SEEK, OP_TELL,
	OP_REMOVE, OP_MKDIR, OP_RMDIR, OP_OPENDIR, OP_READDIR, OP_CLOSEDIR,
	OP_STAT, OP_ACCESS, OP_MASSRD, OP_MASSWR, OP_RENAME
};

enum { POL_DENY = 0, POL_RO = 1, POL_SCRATCH = 2 };

/* 4.9 bsp_rfile.h open flags */
#define RF_RDONLY	0x0000
#define RF_WRONLY	0x0001
#define RF_RDWR		0x0002
#define RF_CREAT	0x0040
#define RF_EXCL		0x0080
#define RF_TRUNC	0x0200
#define RF_APPEND	0x0400
#define RF_DIRECTORY	0x4000

struct rf_slot {
	int used;
	int is_dir;
	int fd;
	int pol;
	char mpath[256];
};

struct rf_ctx {
	char ro_sec[256];	/* /mnt/modem/modem_secure */
	char ro_nv[256];	/* /mnt/modem/mnvm2:0 */
	char ro_fw[256];	/* /modem_fw */
	char scratch[256];	/* /run/kk-rfile-ram */
	FILE *logf;
	struct rf_slot fds[RFILE_MAX_FD];
	uint32_t seq;
	uint64_t scratch_written;
	uint32_t c_ro, c_scratch, c_deny;
};

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s) { (void)s; g_stop = 1; }

static uint32_t get_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int32_t get_s32(const uint8_t *p) { return (int32_t)get_u32(p); }
static void put_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static void put_u64(uint8_t *p, uint64_t v)
{
	put_u32(p, (uint32_t)v);
	put_u32(p + 4, (uint32_t)(v >> 32));
}

static const char *op_name(uint32_t op)
{
	static const char *const nm[] = {
		"OPEN", "CLOSE", "WRITE", "WRITE_SYNC", "READ", "SEEK", "TELL",
		"REMOVE", "MKDIR", "RMDIR", "OPENDIR", "READDIR", "CLOSEDIR",
		"STAT", "ACCESS", "MASSRD", "MASSWR", "RENAME"
	};
	return op < 18 ? nm[op] : "UNK";
}
static const char *pol_name(int pol)
{
	return pol == POL_RO ? "RO" : (pol == POL_SCRATCH ? "SCRATCH" : "DENY");
}

/* Kural 22: mask any digit run >= 8 in paths before logging */
static void mask_path(const char *in, char *out, size_t cap)
{
	size_t i = 0, j = 0, run = 0;
	if (!cap) return;
	if (!in) { out[0] = '\0'; return; }
	for (; in[i] && j + 1 < cap; i++) {
		unsigned char c = (unsigned char)in[i];
		out[j++] = (c >= 0x20 && c < 0x7f) ? (char)c : '?';
	}
	out[j] = '\0';
	for (i = 0;; i++) {
		if (out[i] >= '0' && out[i] <= '9') { run++; continue; }
		if (run >= 8) {
			for (size_t k = i - run; k < i; k++) out[k] = 'X';
		}
		run = 0;
		if (!out[i]) break;
	}
}

static void audit_log(struct rf_ctx *c, uint32_t op, int pol, const char *path, uint32_t bytes, int32_t ret)
{
	char mp[256];
	mask_path(path ? path : "-", mp, sizeof(mp));
	c->seq++;
	if (pol == POL_RO) c->c_ro++;
	else if (pol == POL_SCRATCH) c->c_scratch++;
	else c->c_deny++;
	if (c->logf) {
		fprintf(c->logf, "#%u op=%u(%s) pol=%s path=%s bytes=%u ret=%d\n",
			c->seq, op, op_name(op), pol_name(pol), mp, bytes, (int)ret);
		fflush(c->logf);
	}
}

/*
 * Normalize & validate CCPU path; map through explicit allow-list policy table.
 * Rejects non-absolute paths, control chars, "..", or paths outside allow-list.
 */
static int rfile_policy_map(const struct rf_ctx *c, const char *raw, int *pol_out, char *dst, size_t dst_cap)
{
	char norm[256];
	size_t i, j = 0;
	const char *base = NULL;
	const char *rel = NULL;
	int pol = POL_DENY;

	*pol_out = POL_DENY;
	if (dst && dst_cap) dst[0] = '\0';
	if (!raw || raw[0] != '/') return -1;

	for (i = 0; raw[i]; i++) {
		unsigned char ch = (unsigned char)raw[i];
		if (ch < 0x20 || ch >= 0x7f) return -1;
		if (ch == '/' && j > 0 && norm[j - 1] == '/') continue;
		if (j + 1 >= sizeof(norm)) return -1;
		norm[j++] = (char)ch;
	}
	/* strip trailing slash unless root "/" */
	while (j > 1 && norm[j - 1] == '/') j--;
	norm[j] = '\0';

	/* Reject any ".." segment */
	for (i = 0; norm[i]; ) {
		if (norm[i] == '/') { i++; continue; }
		size_t seg_start = i;
		while (norm[i] && norm[i] != '/') i++;
		size_t seg_len = i - seg_start;
		if (seg_len == 2 && norm[seg_start] == '.' && norm[seg_start + 1] == '.')
			return -1;
	}

	/* Prefix matching (must match exact dir or dir + '/') */
	struct { const char *pfx; int pol; const char *root; } tab[] = {
		{ "/modem_secure",		POL_RO,		c->ro_sec },
		{ "/mnt/modem/modem_secure",	POL_RO,		c->ro_sec },
		{ "/mnvm2:0",			POL_RO,		c->ro_nv },
		{ "/mnt/modem/mnvm2:0",		POL_RO,		c->ro_nv },
		{ "/modem_fw",			POL_RO,		c->ro_fw },
		{ "/vendor/modem/modem_fw",	POL_RO,		c->ro_fw },
		{ "/data/hisi_logs/modem_log",	POL_SCRATCH,	c->scratch },
		{ "/modem_log",			POL_SCRATCH,	c->scratch },
	};
	for (i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
		size_t pl = strlen(tab[i].pfx);
		if (strncmp(norm, tab[i].pfx, pl) == 0 && (norm[pl] == '\0' || norm[pl] == '/')) {
			pol = tab[i].pol;
			base = tab[i].root;
			rel = norm + pl; /* "" or "/sub..." */
			break;
		}
	}
	if (pol == POL_DENY || !base || !base[0]) return -1;

	int n = snprintf(dst, dst_cap, "%s%s", base, rel);
	if (n < 0 || (size_t)n >= dst_cap) return -1;
	*pol_out = pol;
	return 0;
}

static int mkdir_p(const char *dir)
{
	char tmp[512];
	size_t len;
	if (!dir || !dir[0]) return -1;
	len = strlen(dir);
	if (len >= sizeof(tmp)) return -1;
	memcpy(tmp, dir, len + 1);
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			if (mkdir(tmp, 0755) < 0 && errno != EEXIST) return -1;
			*p = '/';
		}
	}
	if (mkdir(tmp, 0755) < 0 && errno != EEXIST) return -1;
	return 0;
}

static int ensure_parent_dir(const char *path)
{
	char tmp[512];
	char *sl;
	size_t len = strlen(path);
	if (len >= sizeof(tmp)) return -1;
	memcpy(tmp, path, len + 1);
	sl = strrchr(tmp, '/');
	if (!sl || sl == tmp) return 0;
	*sl = '\0';
	return mkdir_p(tmp);
}

static int alloc_slot(struct rf_ctx *c, int host_fd, int pol, int is_dir, const char *path)
{
	for (int i = 1; i < RFILE_MAX_FD; i++) {
		if (!c->fds[i].used) {
			c->fds[i].used = 1;
			c->fds[i].fd = host_fd;
			c->fds[i].pol = pol;
			c->fds[i].is_dir = is_dir;
			mask_path(path, c->fds[i].mpath, sizeof(c->fds[i].mpath));
			return i;
		}
	}
	return -1;
}

static struct rf_slot *get_slot(struct rf_ctx *c, uint32_t h, int want_dir)
{
	if (h < 1 || h >= RFILE_MAX_FD) return NULL;
	if (!c->fds[h].used || c->fds[h].is_dir != want_dir) return NULL;
	return &c->fds[h];
}

static void close_all_slots(struct rf_ctx *c)
{
	for (int i = 1; i < RFILE_MAX_FD; i++) {
		if (c->fds[i].used) {
			close(c->fds[i].fd);
			c->fds[i].used = 0;
		}
	}
}

static void rm_rf_dir(const char *path)
{
	DIR *d = opendir(path);
	if (!d) return;
	struct dirent *de;
	char sub[512];
	while ((de = readdir(d)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		if (snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name) >= (int)sizeof(sub)) continue;
		struct stat st;
		if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode))
			rm_rf_dir(sub);
		else
			unlink(sub);
	}
	closedir(d);
	rmdir(path);
}

/* Extract null-terminated path from RFILE payload at offset off with declared length decl_len */
static int extract_path(const uint8_t *req, uint32_t req_len, uint32_t off, uint32_t decl_len, char *out, size_t cap)
{
	if (off >= req_len || decl_len == 0 || decl_len > 255) return -1;
	uint32_t avail = req_len - off;
	uint32_t take = decl_len < avail ? decl_len : avail;
	if (take >= cap) take = (uint32_t)cap - 1;
	memcpy(out, req + off, take);
	out[take] = '\0';
	return out[0] ? 0 : -1;
}

/*
 * Process ONE RFILE request payload -> produce CNF payload in cnf_out.
 * Returns CNF length (> 0) or 0 if no CNF should be sent (MASSRD/MASSWR/malformed).
 */
static uint32_t rfile_handle_req(struct rf_ctx *c, const uint8_t *req, uint32_t req_len, uint8_t *cnf_out)
{
	if (req_len < 8) return 0;
	uint32_t op = get_u32(req);
	uint32_t pstlist = get_u32(req + 4);
	char path[256], hedef[512];
	int pol = POL_DENY;

	memset(cnf_out, 0, RFILE_HDR_CNF);
	put_u32(cnf_out + 0, op);
	put_u32(cnf_out + 4, pstlist);
	put_u32(cnf_out + 8, 0);
	put_u32(cnf_out + 12, 0xffffffffu);

	switch (op) {
	case OP_OPEN: {
		if (req_len < 20) { audit_log(c, op, POL_DENY, "-", 0, -1); return RFILE_HDR_CNF; }
		int32_t mode = get_s32(req + 8);
		int32_t rflags = get_s32(req + 12);
		uint32_t nlen = get_u32(req + 16);
		if (extract_path(req, req_len, 20, nlen, path, sizeof(path)) < 0 ||
		    rfile_policy_map(c, path, &pol, hedef, sizeof(hedef)) < 0) {
			audit_log(c, op, POL_DENY, path[0] ? path : "-", 0, -1);
			return RFILE_HDR_CNF;
		}
		int acc = rflags & 3;
		int wants_write = (acc != RF_RDONLY) || (rflags & (RF_CREAT | RF_TRUNC | RF_APPEND));
		if (pol == POL_RO) {
			if (wants_write) {
				audit_log(c, op, POL_DENY, path, 0, -1);
				return RFILE_HDR_CNF;
			}
			int fd = open(hedef, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
			if (fd < 0) {
				audit_log(c, op, POL_RO, path, 0, -1);
				return RFILE_HDR_CNF;
			}
			int h = alloc_slot(c, fd, POL_RO, 0, path);
			if (h < 0) { close(fd); audit_log(c, op, POL_RO, path, 0, -1); return RFILE_HDR_CNF; }
			put_u32(cnf_out + 12, (uint32_t)h);
			audit_log(c, op, POL_RO, path, 0, h);
			return RFILE_HDR_CNF;
		}
		/* POL_SCRATCH */
		int lflags = O_CLOEXEC | O_NOFOLLOW;
		if (acc == RF_WRONLY) lflags |= O_WRONLY;
		else if (acc == RF_RDWR) lflags |= O_RDWR;
		else lflags |= O_RDONLY;
		if (rflags & RF_CREAT) { lflags |= O_CREAT; ensure_parent_dir(hedef); }
		if (rflags & RF_EXCL) lflags |= O_EXCL;
		if (rflags & RF_TRUNC) lflags |= O_TRUNC;
		if (rflags & RF_APPEND) lflags |= O_APPEND;
		int fd = open(hedef, lflags, (mode > 0 && mode <= 0777) ? (mode_t)(mode & 0666) : 0644);
		if (fd < 0) {
			audit_log(c, op, POL_SCRATCH, path, 0, -1);
			return RFILE_HDR_CNF;
		}
		int h = alloc_slot(c, fd, POL_SCRATCH, 0, path);
		if (h < 0) { close(fd); audit_log(c, op, POL_SCRATCH, path, 0, -1); return RFILE_HDR_CNF; }
		put_u32(cnf_out + 12, (uint32_t)h);
		audit_log(c, op, POL_SCRATCH, path, 0, h);
		return RFILE_HDR_CNF;
	}
	case OP_CLOSE: {
		if (req_len < 16) return RFILE_HDR_CNF;
		uint32_t h = get_u32(req + 12);
		struct rf_slot *sl = get_slot(c, h, 0);
		if (!sl) { audit_log(c, op, POL_DENY, "-", 0, -1); return RFILE_HDR_CNF; }
		int sp = sl->pol;
		char mp[256]; snprintf(mp, sizeof(mp), "%s", sl->mpath);
		int rc = close(sl->fd) == 0 ? 0 : -1;
		sl->used = 0;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, sp, mp, 0, rc);
		return RFILE_HDR_CNF;
	}
	case OP_WRITE:
	case OP_WRITE_SYNC: {
		if (req_len < 16) return RFILE_HDR_CNF;
		uint32_t h = get_u32(req + 8);
		uint32_t sz = get_u32(req + 12);
		struct rf_slot *sl = get_slot(c, h, 0);
		if (!sl || sl->pol != POL_SCRATCH || sz > req_len - 16) {
			audit_log(c, op, POL_DENY, sl ? sl->mpath : "-", sz, -1);
			return RFILE_HDR_CNF;
		}
		if (c->scratch_written + sz > RFILE_SCRATCH_CAP) {
			audit_log(c, op, POL_DENY, sl->mpath, sz, -1);
			return RFILE_HDR_CNF;
		}
		ssize_t wr = write(sl->fd, req + 16, sz);
		if (wr > 0) c->scratch_written += (uint64_t)wr;
		int32_t rc = wr < 0 ? -1 : (int32_t)wr;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, POL_SCRATCH, sl->mpath, sz, rc);
		return RFILE_HDR_CNF;
	}
	case OP_READ: {
		if (req_len < 16) return RFILE_HDR_CNF;
		uint32_t h = get_u32(req + 8);
		uint32_t sz = get_u32(req + 12);
		if (sz > RFILE_MAX_PAY - RFILE_HDR_CNF) {
			audit_log(c, op, POL_DENY, "-", sz, -1);
			return 0; /* matches 4.9 rfile_balong.c:977 BSP_ERROR */
		}
		memset(cnf_out + RFILE_HDR_CNF, 0, sz);
		struct rf_slot *sl = get_slot(c, h, 0);
		if (!sl) {
			audit_log(c, op, POL_DENY, "-", sz, -1);
			return RFILE_HDR_CNF + sz;
		}
		ssize_t rd = read(sl->fd, cnf_out + RFILE_HDR_CNF, sz);
		int32_t rc = rd < 0 ? -1 : (int32_t)rd;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, sl->pol, sl->mpath, sz, rc);
		return RFILE_HDR_CNF + sz;
	}
	case OP_SEEK: {
		if (req_len < 20) return RFILE_HDR_CNF;
		uint32_t h = get_u32(req + 8);
		int32_t off = get_s32(req + 12);
		int32_t wh = get_s32(req + 16);
		struct rf_slot *sl = get_slot(c, h, 0);
		if (!sl || (wh != SEEK_SET && wh != SEEK_CUR && wh != SEEK_END)) {
			audit_log(c, op, POL_DENY, sl ? sl->mpath : "-", 0, -1);
			return RFILE_HDR_CNF;
		}
		off_t pos = lseek(sl->fd, (off_t)off, wh);
		int32_t rc = pos < 0 ? -1 : (int32_t)pos;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, sl->pol, sl->mpath, 0, rc);
		return RFILE_HDR_CNF;
	}
	case OP_TELL: {
		if (req_len < 12) return RFILE_HDR_CNF;
		uint32_t h = get_u32(req + 8);
		struct rf_slot *sl = get_slot(c, h, 0);
		if (!sl) { audit_log(c, op, POL_DENY, "-", 0, -1); return RFILE_HDR_CNF; }
		off_t pos = lseek(sl->fd, 0, SEEK_CUR);
		int32_t rc = pos < 0 ? -1 : (int32_t)pos;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, sl->pol, sl->mpath, 0, rc);
		return RFILE_HDR_CNF;
	}
	case OP_REMOVE: {
		if (req_len < 12) return RFILE_HDR_CNF;
		uint32_t plen = get_u32(req + 8);
		if (extract_path(req, req_len, 12, plen, path, sizeof(path)) < 0 ||
		    rfile_policy_map(c, path, &pol, hedef, sizeof(hedef)) < 0 || pol != POL_SCRATCH) {
			audit_log(c, op, POL_DENY, path[0] ? path : "-", 0, -1);
			return RFILE_HDR_CNF;
		}
		int rc = unlink(hedef) == 0 ? 0 : -1;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, POL_SCRATCH, path, 0, rc);
		return RFILE_HDR_CNF;
	}
	case OP_MKDIR: {
		if (req_len < 16) return RFILE_HDR_CNF;
		uint32_t plen = get_u32(req + 8);
		if (extract_path(req, req_len, 16, plen, path, sizeof(path)) < 0 ||
		    rfile_policy_map(c, path, &pol, hedef, sizeof(hedef)) < 0 || pol != POL_SCRATCH) {
			audit_log(c, op, POL_DENY, path[0] ? path : "-", 0, -1);
			return RFILE_HDR_CNF;
		}
		int rc = mkdir_p(hedef) == 0 ? 0 : -1;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, POL_SCRATCH, path, 0, rc);
		return RFILE_HDR_CNF;
	}
	case OP_RMDIR: {
		if (req_len < 12) return RFILE_HDR_CNF;
		uint32_t plen = get_u32(req + 8);
		if (extract_path(req, req_len, 12, plen, path, sizeof(path)) < 0 ||
		    rfile_policy_map(c, path, &pol, hedef, sizeof(hedef)) < 0 || pol != POL_SCRATCH) {
			audit_log(c, op, POL_DENY, path[0] ? path : "-", 0, -1);
			return RFILE_HDR_CNF;
		}
		int rc = rmdir(hedef) == 0 ? 0 : -1;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, POL_SCRATCH, path, 0, rc);
		return RFILE_HDR_CNF;
	}
	case OP_OPENDIR: {
		if (req_len < 12) return RFILE_HDR_CNF;
		uint32_t nlen = get_u32(req + 8);
		if (extract_path(req, req_len, 12, nlen, path, sizeof(path)) < 0 ||
		    rfile_policy_map(c, path, &pol, hedef, sizeof(hedef)) < 0) {
			audit_log(c, op, POL_DENY, path[0] ? path : "-", 0, -1);
			return RFILE_HDR_CNF;
		}
		int fd = open(hedef, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0) { audit_log(c, op, pol, path, 0, -1); return RFILE_HDR_CNF; }
		int h = alloc_slot(c, fd, pol, 1, path);
		if (h < 0) { close(fd); audit_log(c, op, pol, path, 0, -1); return RFILE_HDR_CNF; }
		put_u32(cnf_out + 12, (uint32_t)h);
		audit_log(c, op, pol, path, 0, h);
		return RFILE_HDR_CNF;
	}
	case OP_READDIR: {
		if (req_len < 16) return RFILE_HDR_CNF;
		uint32_t h = get_u32(req + 8);
		uint32_t cnt = get_u32(req + 12);
		if (cnt > RFILE_MAX_PAY - RFILE_HDR_CNF) {
			audit_log(c, op, POL_DENY, "-", cnt, -1);
			return 0;
		}
		memset(cnf_out + RFILE_HDR_CNF, 0, cnt);
		struct rf_slot *sl = get_slot(c, h, 1);
		if (!sl) { audit_log(c, op, POL_DENY, "-", cnt, -1); return RFILE_HDR_CNF + cnt; }
		long rd = syscall(SYS_getdents64, sl->fd, cnf_out + RFILE_HDR_CNF, cnt);
		int32_t rc = rd < 0 ? -1 : (int32_t)rd;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, sl->pol, sl->mpath, cnt, rc);
		return RFILE_HDR_CNF + cnt;
	}
	case OP_CLOSEDIR: {
		if (req_len < 12) return RFILE_HDR_CNF;
		uint32_t h = get_u32(req + 8);
		struct rf_slot *sl = get_slot(c, h, 1);
		if (!sl) { audit_log(c, op, POL_DENY, "-", 0, -1); return RFILE_HDR_CNF; }
		int sp = sl->pol;
		char mp[256]; snprintf(mp, sizeof(mp), "%s", sl->mpath);
		int rc = close(sl->fd) == 0 ? 0 : -1;
		sl->used = 0;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, sp, mp, 0, rc);
		return RFILE_HDR_CNF;
	}
	case OP_STAT: {
		memset(cnf_out + RFILE_HDR_CNF, 0, RFILE_STAT_CNF - RFILE_HDR_CNF);
		if (req_len < 12) return RFILE_STAT_CNF;
		uint32_t ulen = get_u32(req + 8);
		if (extract_path(req, req_len, 12, ulen, path, sizeof(path)) < 0 ||
		    rfile_policy_map(c, path, &pol, hedef, sizeof(hedef)) < 0) {
			audit_log(c, op, POL_DENY, path[0] ? path : "-", 0, -1);
			return RFILE_STAT_CNF;
		}
		struct stat st;
		if (lstat(hedef, &st) < 0) {
			audit_log(c, op, pol, path, 0, -1);
			return RFILE_STAT_CNF;
		}
		/* 4.9 bsp_rfile.h struct rfile_stat_stru (104 B, natural 8-B align) */
		uint8_t *s = cnf_out + RFILE_HDR_CNF;
		put_u64(s + 0,  (uint64_t)st.st_ino);
		put_u32(s + 8,  (uint32_t)st.st_dev);
		put_u16(s + 12, (uint16_t)st.st_mode);
		put_u32(s + 16, (uint32_t)st.st_nlink);
		put_u32(s + 20, (uint32_t)st.st_uid);
		put_u32(s + 24, (uint32_t)st.st_gid);
		put_u32(s + 28, (uint32_t)st.st_rdev);
		put_u64(s + 32, (uint64_t)st.st_size);
		put_u64(s + 40, (uint64_t)st.st_atim.tv_sec);
		put_u64(s + 48, (uint64_t)st.st_atim.tv_nsec);
		put_u64(s + 56, (uint64_t)st.st_mtim.tv_sec);
		put_u64(s + 64, (uint64_t)st.st_mtim.tv_nsec);
		put_u64(s + 72, (uint64_t)st.st_ctim.tv_sec);
		put_u64(s + 80, (uint64_t)st.st_ctim.tv_nsec);
		put_u32(s + 88, (uint32_t)st.st_blksize);
		put_u64(s + 96, (uint64_t)st.st_blocks);
		put_u32(cnf_out + 12, 0);
		audit_log(c, op, pol, path, (uint32_t)st.st_size, 0);
		return RFILE_STAT_CNF;
	}
	case OP_ACCESS: {
		if (req_len < 16) return RFILE_HDR_CNF;
		int32_t amode = get_s32(req + 8);
		uint32_t plen = get_u32(req + 12);
		if (extract_path(req, req_len, 16, plen, path, sizeof(path)) < 0 ||
		    rfile_policy_map(c, path, &pol, hedef, sizeof(hedef)) < 0) {
			audit_log(c, op, POL_DENY, path[0] ? path : "-", 0, -1);
			return RFILE_HDR_CNF;
		}
		if (pol == POL_RO && (amode & W_OK)) {
			audit_log(c, op, POL_DENY, path, 0, -1);
			return RFILE_HDR_CNF;
		}
		int rc = access(hedef, amode & (R_OK | W_OK | X_OK)) == 0 ? 0 : -1;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, pol, path, 0, rc);
		return RFILE_HDR_CNF;
	}
	case OP_MASSRD:
	case OP_MASSWR:
		audit_log(c, op, POL_DENY, "MASS_PART", 0, -1);
		return 0; /* 4.9 returns BSP_ERROR with no cnf */
	case OP_RENAME: {
		if (req_len < 12) return RFILE_HDR_CNF;
		uint32_t ulen = get_u32(req + 8);
		if (ulen < 4 || ulen > req_len - 12 || ulen > 512) {
			audit_log(c, op, POL_DENY, "-", 0, -1);
			return RFILE_HDR_CNF;
		}
		const char *p1 = (const char *)(req + 12);
		size_t l1 = strnlen(p1, ulen);
		if (l1 == 0 || l1 + 1 >= ulen) { audit_log(c, op, POL_DENY, "-", 0, -1); return RFILE_HDR_CNF; }
		const char *p2 = p1 + l1 + 1;
		size_t l2 = strnlen(p2, ulen - (l1 + 1));
		if (l2 == 0 || l1 + 1 + l2 + 1 != ulen) { audit_log(c, op, POL_DENY, "-", 0, -1); return RFILE_HDR_CNF; }
		char h1[512], h2[512];
		int pol1 = POL_DENY, pol2 = POL_DENY;
		if (rfile_policy_map(c, p1, &pol1, h1, sizeof(h1)) < 0 || pol1 != POL_SCRATCH ||
		    rfile_policy_map(c, p2, &pol2, h2, sizeof(h2)) < 0 || pol2 != POL_SCRATCH) {
			audit_log(c, op, POL_DENY, p2, 0, -1);
			return RFILE_HDR_CNF;
		}
		ensure_parent_dir(h2);
		int rc = rename(h1, h2) == 0 ? 0 : -1;
		put_u32(cnf_out + 12, (uint32_t)rc);
		audit_log(c, op, POL_SCRATCH, p2, 0, rc);
		return RFILE_HDR_CNF;
	}
	default:
		audit_log(c, op, POL_DENY, "-", 0, -1);
		return 0;
	}
}

static int run_selftest(void)
{
	int pass = 0, fail = 0;
#define CHK(cond, msg) do { if (cond) pass++; else { fail++; fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)
	char base[] = "/tmp/kk-rfile-test-XXXXXX";
	if (!mkdtemp(base)) { perror("mkdtemp"); return 1; }

	struct rf_ctx c;
	memset(&c, 0, sizeof(c));
	snprintf(c.ro_sec, sizeof(c.ro_sec), "%s/ro_sec", base);
	snprintf(c.ro_nv, sizeof(c.ro_nv), "%s/ro_nv", base);
	snprintf(c.ro_fw, sizeof(c.ro_fw), "%s/ro_fw", base);
	snprintf(c.scratch, sizeof(c.scratch), "%s/scratch", base);
	char logp[300]; snprintf(logp, sizeof(logp), "%s/audit.log", base);
	c.logf = fopen(logp, "w+");

	char p[320];
	snprintf(p, sizeof(p), "%s/SC/Pers", c.ro_sec); mkdir_p(p);
	mkdir_p(c.ro_nv); mkdir_p(c.ro_fw); mkdir_p(c.scratch);
	/* Seed a dummy RO file (synthetic test data) */
	snprintf(p, sizeof(p), "%s/SC/Pers/PersFile_I0.bin", c.ro_sec);
	FILE *f = fopen(p, "wb");
	const char *sentinel = "SYNTHETIC_TEST_PAYLOAD_ABCDE";
	fwrite(sentinel, 1, strlen(sentinel), f);
	fclose(f);

	/* 1. Policy mapping checks */
	int pol = -1; char h[512];
	CHK(rfile_policy_map(&c, "/modem_secure/SC/Pers/PersFile_I0.bin", &pol, h, sizeof(h)) == 0 && pol == POL_RO, "pol RO modem_secure");
	CHK(rfile_policy_map(&c, "/mnt/modem/modem_secure/SC/Pers/PersFile_I0.bin", &pol, h, sizeof(h)) == 0 && pol == POL_RO, "pol RO mnt/modem_secure");
	CHK(rfile_policy_map(&c, "/mnvm2:0/modem_nv/nv.bin", &pol, h, sizeof(h)) == 0 && pol == POL_RO, "pol RO mnvm2:0");
	CHK(rfile_policy_map(&c, "/modem_fw/balong.bin", &pol, h, sizeof(h)) == 0 && pol == POL_RO, "pol RO modem_fw");
	CHK(rfile_policy_map(&c, "/data/hisi_logs/modem_log/PAM/OAM_Modem_Log.bin", &pol, h, sizeof(h)) == 0 && pol == POL_SCRATCH, "pol SCRATCH modem_log");
	CHK(rfile_policy_map(&c, "/modem_log/a.bin", &pol, h, sizeof(h)) == 0 && pol == POL_SCRATCH, "pol SCRATCH /modem_log");
	CHK(rfile_policy_map(&c, "/modem_secure/../etc/passwd", &pol, h, sizeof(h)) < 0 && pol == POL_DENY, "deny traversal");
	CHK(rfile_policy_map(&c, "/etc/passwd", &pol, h, sizeof(h)) < 0 && pol == POL_DENY, "deny /etc");
	CHK(rfile_policy_map(&c, "/dev/mmcblk0p7", &pol, h, sizeof(h)) < 0 && pol == POL_DENY, "deny /dev/mmcblk0p7");
	CHK(rfile_policy_map(&c, "/data/local/tmp/x", &pol, h, sizeof(h)) < 0 && pol == POL_DENY, "deny /data non-modem_log");
	CHK(rfile_policy_map(&c, "modem_secure/SC/Pers/a", &pol, h, sizeof(h)) < 0 && pol == POL_DENY, "deny relative");

	/* 2. OPEN RO O_RDONLY -> READ -> SEEK -> TELL -> STAT -> CLOSE */
	uint8_t req[512], cnf[4096];
	const char *rp = "/modem_secure/SC/Pers/PersFile_I0.bin";
	uint32_t rplen = (uint32_t)strlen(rp) + 1;
	memset(req, 0, sizeof(req));
	put_u32(req + 0, OP_OPEN); put_u32(req + 4, 0x11223344u);
	put_u32(req + 8, 0644); put_u32(req + 12, RF_RDONLY); put_u32(req + 16, rplen);
	memcpy(req + 20, rp, rplen);
	uint32_t cl = rfile_handle_req(&c, req, 20 + rplen, cnf);
	int32_t hro = get_s32(cnf + 12);
	CHK(cl == 16 && get_u32(cnf + 4) == 0x11223344u && hro >= 1, "RO open ok");

	/* READ 64 bytes (larger than file -> cnf len = 16 + 64, Size = strlen(sentinel)) */
	put_u32(req + 0, OP_READ); put_u32(req + 4, 0x22334455u);
	put_u32(req + 8, (uint32_t)hro); put_u32(req + 12, 64);
	cl = rfile_handle_req(&c, req, 16, cnf);
	CHK(cl == 16 + 64 && get_s32(cnf + 12) == (int32_t)strlen(sentinel) &&
	    memcmp(cnf + 16, sentinel, strlen(sentinel)) == 0, "RO read exact bytes + zero pad");

	/* WRITE to RO fd MUST BE REFUSED */
	put_u32(req + 0, OP_WRITE); put_u32(req + 4, 0x33u);
	put_u32(req + 8, (uint32_t)hro); put_u32(req + 12, 4); memcpy(req + 16, "ABCD", 4);
	cl = rfile_handle_req(&c, req, 20, cnf);
	CHK(cl == 16 && get_s32(cnf + 12) == -1, "RO fd write refused");

	/* OPEN RO with O_RDWR MUST BE REFUSED */
	put_u32(req + 0, OP_OPEN); put_u32(req + 4, 0x44u);
	put_u32(req + 8, 0644); put_u32(req + 12, RF_RDWR); put_u32(req + 16, rplen);
	memcpy(req + 20, rp, rplen);
	cl = rfile_handle_req(&c, req, 20 + rplen, cnf);
	CHK(cl == 16 && get_s32(cnf + 12) == -1, "RO open RDWR refused");

	/* REMOVE RO MUST BE REFUSED */
	put_u32(req + 0, OP_REMOVE); put_u32(req + 4, 0x55u);
	put_u32(req + 8, rplen); memcpy(req + 12, rp, rplen);
	cl = rfile_handle_req(&c, req, 12 + rplen, cnf);
	CHK(cl == 16 && get_s32(cnf + 12) == -1, "RO remove refused");

	/* STAT RO */
	put_u32(req + 0, OP_STAT); put_u32(req + 4, 0x66u);
	put_u32(req + 8, rplen); memcpy(req + 12, rp, rplen);
	cl = rfile_handle_req(&c, req, 12 + rplen, cnf);
	CHK(cl == 120 && get_s32(cnf + 12) == 0 && get_u32(cnf + 16 + 32) == strlen(sentinel), "RO stat 120B size match");

	/* CLOSE RO */
	put_u32(req + 0, OP_CLOSE); put_u32(req + 4, 0x77u); put_u32(req + 8, 0); put_u32(req + 12, (uint32_t)hro);
	cl = rfile_handle_req(&c, req, 16, cnf);
	CHK(cl == 16 && get_s32(cnf + 12) == 0, "RO close ok");

	/* 3. SCRATCH: MKDIR + OPEN(WRONLY|CREAT|APPEND) + WRITE + CLOSE + READ back */
	const char *sp = "/data/hisi_logs/modem_log/PAM/OAM_Modem_Log.bin";
	uint32_t splen = (uint32_t)strlen(sp) + 1;
	put_u32(req + 0, OP_OPEN); put_u32(req + 4, 0x88u);
	put_u32(req + 8, 0664); put_u32(req + 12, RF_WRONLY | RF_CREAT | RF_APPEND); put_u32(req + 16, splen);
	memcpy(req + 20, sp, splen);
	cl = rfile_handle_req(&c, req, 20 + splen, cnf);
	int32_t hsc = get_s32(cnf + 12);
	CHK(cl == 16 && hsc >= 1, "SCRATCH open+auto-mkdir ok");

	put_u32(req + 0, OP_WRITE); put_u32(req + 4, 0x99u);
	put_u32(req + 8, (uint32_t)hsc); put_u32(req + 12, 10); memcpy(req + 16, "0123456789", 10);
	cl = rfile_handle_req(&c, req, 26, cnf);
	CHK(cl == 16 && get_s32(cnf + 12) == 10, "SCRATCH write 10B ok");

	put_u32(req + 0, OP_CLOSE); put_u32(req + 4, 0xaau); put_u32(req + 8, 0); put_u32(req + 12, (uint32_t)hsc);
	cl = rfile_handle_req(&c, req, 16, cnf);
	CHK(cl == 16 && get_s32(cnf + 12) == 0, "SCRATCH close ok");

	/* 4. MASSRD / MASSWR return 0 (no cnf) */
	put_u32(req + 0, OP_MASSRD); put_u32(req + 4, 0xbbu);
	CHK(rfile_handle_req(&c, req, 20, cnf) == 0, "MASSRD no cnf");
	put_u32(req + 0, OP_MASSWR); put_u32(req + 4, 0xccu);
	CHK(rfile_handle_req(&c, req, 20, cnf) == 0, "MASSWR no cnf");

	/* 5. Kural 22 check: sentinel payload MUST NOT appear anywhere in audit log! */
	fflush(c.logf);
	fseek(c.logf, 0, SEEK_SET);
	char logbuf[8192];
	size_t ln = fread(logbuf, 1, sizeof(logbuf) - 1, c.logf);
	logbuf[ln] = '\0';
	CHK(strstr(logbuf, "SYNTHETIC_TEST_PAYLOAD") == NULL && strstr(logbuf, "PAYLOAD_ABCDE") == NULL,
	    "Kural 22: zero file content in audit log");

	close_all_slots(&c);
	fclose(c.logf);
	rm_rf_dir(base);
	printf("kk-rfile-ram --dene: PASS=%d FAIL=%d\n", pass, fail);
	return fail ? 1 : 0;
#undef CHK
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--dene") == 0)
		return run_selftest();

	const char *al_path = "/sys/kernel/kk_tz/icc_rfile_al";
	const char *cnf_path = "/sys/kernel/kk_tz/icc_rfile_cnf";
	const char *log_path = "/tmp/kk-rfile-ram.log";

	struct rf_ctx c;
	memset(&c, 0, sizeof(c));
	snprintf(c.ro_sec, sizeof(c.ro_sec), "/mnt/modem/modem_secure");
	snprintf(c.ro_nv, sizeof(c.ro_nv), "/mnt/modem/mnvm2:0");
	snprintf(c.ro_fw, sizeof(c.ro_fw), "/modem_fw");
	snprintf(c.scratch, sizeof(c.scratch), "/run/kk-rfile-ram");

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) log_path = argv[++i];
		else if (strcmp(argv[i], "--scratch") == 0 && i + 1 < argc) snprintf(c.scratch, sizeof(c.scratch), "%s", argv[++i]);
	}

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);

	rm_rf_dir(c.scratch);
	if (mkdir_p(c.scratch) < 0) { perror("mkdir scratch"); return 1; }
	chmod(c.scratch, 0700);

	c.logf = fopen(log_path, "w");
	if (!c.logf) { perror("fopen log"); rm_rf_dir(c.scratch); return 1; }

	int fd_al = open(al_path, O_RDONLY | O_CLOEXEC);
	int fd_cnf = open(cnf_path, O_WRONLY | O_CLOEXEC);
	if (fd_al < 0 || fd_cnf < 0) {
		perror("open icc_rfile sysfs");
		if (fd_al >= 0) close(fd_al);
		if (fd_cnf >= 0) close(fd_cnf);
		fclose(c.logf);
		rm_rf_dir(c.scratch);
		return 1;
	}

	fprintf(c.logf, "# kk-rfile-ram basladi ro_sec=%s ro_nv=%s ro_fw=%s scratch=%s\n",
		c.ro_sec, c.ro_nv, c.ro_fw, c.scratch);
	fflush(c.logf);

	uint8_t req[4096], cnf[4096];
	struct timespec ts_idle = { 0, 5000000L }; /* 5 ms */
	struct timespec ts_retry = { 0, 5000000L };

	while (!g_stop) {
		ssize_t n = pread(fd_al, req, sizeof(req), 0);
		if (n < 0) {
			if (errno == EINTR) continue;
			fprintf(c.logf, "# pread hata errno=%d\n", errno);
			fflush(c.logf);
			nanosleep(&ts_idle, NULL);
			continue;
		}
		if (n == 0) {
			nanosleep(&ts_idle, NULL);
			continue;
		}
		uint32_t cl = rfile_handle_req(&c, req, (uint32_t)n, cnf);
		if (cl == 0) continue;
		for (int tries = 0; tries < 100 && !g_stop; tries++) {
			ssize_t w = pwrite(fd_cnf, cnf, cl, 0);
			if (w == (ssize_t)cl) break;
			if (w < 0 && errno == EAGAIN) { nanosleep(&ts_retry, NULL); continue; }
			fprintf(c.logf, "# pwrite hata cl=%u errno=%d\n", cl, errno);
			fflush(c.logf);
			break;
		}
	}

	fprintf(c.logf, "# kk-rfile-ram durdu istek=%u ro=%u scratch=%u deny=%u scratch_bytes=%llu\n",
		c.seq, c.c_ro, c.c_scratch, c.c_deny, (unsigned long long)c.scratch_written);
	fflush(c.logf);

	close_all_slots(&c);
	close(fd_al);
	close(fd_cnf);
	fclose(c.logf);
	rm_rf_dir(c.scratch);
	return 0;
}
