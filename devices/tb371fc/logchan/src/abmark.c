// SPDX-License-Identifier: GPL-2.0-only
/*
 * abmark: read, or mark, the A/B slot flags of the boot_a GPT entry.
 *
 * The Qualcomm bootloader keeps each slot's flags in bits 48-55 of the
 * attributes of its boot_<slot> GPT entry: 48-49 priority, 50 active,
 * 51-53 retry count, 54 successful, 55 unbootable. Android's boot control
 * HAL sets "successful" the same way on every completed boot.
 *
 *   abmark status DEV
 *	Read only. Checks both GPT copies and prints boot_a and boot_b.
 *
 *   abmark mark DEV START SIZE STAGE
 *	Sets boot_a to successful with retry count STAGE (5, 6 or 7) and
 *	leaves every other bit and byte alone. START and SIZE are boot_a's
 *	start and size in 512-byte units as sysfs reports them; they must
 *	match the entry, so the wrong disk is refused. Nothing is written
 *	unless both copies are valid and identical, boot_a is unique, active
 *	and bootable. The primary copy is written first (entry sector, then
 *	header sector), flushed, then the backup copy, flushed; both are read
 *	back past the page cache and checked.
 *
 * DEV is the whole disk (the UFS LUN holding boot_a), or a regular file
 * for tests, whose sector size then comes from ABMARK_SECTOR (default 4096).
 *
 * Exit: 0 done (or nothing to change), 2 usage, 3 refused (nothing
 * written), 4 I/O error while writing, 5 written but the check failed.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define EX_USAGE	2
#define EX_REFUSED	3
#define EX_IO		4
#define EX_VERIFY	5

#define GPT_HEADER_SIZE	92
#define ENTRY_SIZE	128
#define MAX_ENTRIES	128
#define AB_SHIFT	48
#define AB_MASK		(0xffULL << AB_SHIFT)
#define PRIO_ACTIVE	(0x7ULL << AB_SHIFT)
#define ACTIVE_BIT	(1ULL << 50)
#define RETRY_SHIFT	51
#define SUCCESSFUL_BIT	(1ULL << 54)
#define UNBOOTABLE_BIT	(1ULL << 55)

struct copy {
	uint8_t *hdr_sector;	/* the whole header sector, as read */
	uint8_t *entries;	/* the whole entry array, sector padded */
	uint64_t my_lba, alt_lba, entries_lba;
	uint32_t n, esz, entries_bytes, entries_sectors;
};

struct disk {
	int fd;
	uint32_t ss;
	uint64_t last_lba;
	int is_blk;
	const char *path;
};

static void say(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("abmark: ", stdout);
	vprintf(fmt, ap);
	fputc('\n', stdout);
	fflush(stdout);
	va_end(ap);
}

static uint32_t crc32_ieee(const uint8_t *p, size_t n)
{
	uint32_t c = 0xffffffffU;

	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++)
			c = (c >> 1) ^ (0xedb88320U & -(c & 1));
	}
	return ~c;
}

static uint32_t le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const uint8_t *p)
{
	return le32(p) | (uint64_t)le32(p + 4) << 32;
}

static void put32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = v >> (8 * i);
}

static void put64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = v >> (8 * i);
}

static void *sector_alloc(size_t n)
{
	void *p = NULL;

	if (posix_memalign(&p, 4096, n ? n : 4096))
		return NULL;
	memset(p, 0, n);
	return p;
}

static int read_at(int fd, void *buf, size_t n, off_t off)
{
	size_t done = 0;

	while (done < n) {
		ssize_t r = pread(fd, (uint8_t *)buf + done, n - done, off + done);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		done += r;
	}
	return 0;
}

static int write_at(int fd, const void *buf, size_t n, off_t off)
{
	size_t done = 0;

	while (done < n) {
		ssize_t r = pwrite(fd, (const uint8_t *)buf + done, n - done, off + done);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		done += r;
	}
	return 0;
}

static uint32_t header_crc(const uint8_t *h)
{
	uint8_t tmp[GPT_HEADER_SIZE];

	memcpy(tmp, h, GPT_HEADER_SIZE);
	memset(tmp + 16, 0, 4);
	return crc32_ieee(tmp, GPT_HEADER_SIZE);
}

static void free_copy(struct copy *c)
{
	free(c->hdr_sector);
	free(c->entries);
	memset(c, 0, sizeof(*c));
}

/* Reads and checks one GPT copy; returns 0 or a reason on stderr-free stdout. */
static int load_copy(struct disk *d, uint64_t lba, struct copy *c, const char *what)
{
	const uint8_t *h;

	memset(c, 0, sizeof(*c));
	c->hdr_sector = sector_alloc(d->ss);
	if (!c->hdr_sector || read_at(d->fd, c->hdr_sector, d->ss, (off_t)lba * d->ss)) {
		say("%s: cannot read the header at LBA %" PRIu64, what, lba);
		return -1;
	}
	h = c->hdr_sector;
	if (memcmp(h, "EFI PART", 8) || le32(h + 8) != 0x00010000 ||
	    le32(h + 12) != GPT_HEADER_SIZE) {
		say("%s: no GPT header at LBA %" PRIu64 " (sector %u)", what, lba, d->ss);
		return -1;
	}
	if (header_crc(h) != le32(h + 16)) {
		say("%s: header CRC mismatch", what);
		return -1;
	}
	c->my_lba = le64(h + 24);
	c->alt_lba = le64(h + 32);
	c->entries_lba = le64(h + 72);
	c->n = le32(h + 80);
	c->esz = le32(h + 84);
	if (c->my_lba != lba || c->esz != ENTRY_SIZE || !c->n || c->n > MAX_ENTRIES) {
		say("%s: unexpected header (my %" PRIu64 ", %u entries of %u)",
		    what, c->my_lba, c->n, c->esz);
		return -1;
	}
	c->entries_bytes = c->n * c->esz;
	c->entries_sectors = (c->entries_bytes + d->ss - 1) / d->ss;
	if (c->entries_lba < 2 || c->entries_lba + c->entries_sectors > d->last_lba + 1) {
		say("%s: entry array out of range", what);
		return -1;
	}
	c->entries = sector_alloc((size_t)c->entries_sectors * d->ss);
	if (!c->entries || read_at(d->fd, c->entries, (size_t)c->entries_sectors * d->ss,
				   (off_t)c->entries_lba * d->ss)) {
		say("%s: cannot read the entry array", what);
		return -1;
	}
	if (crc32_ieee(c->entries, c->entries_bytes) != le32(h + 88)) {
		say("%s: entry array CRC mismatch", what);
		return -1;
	}
	return 0;
}

static int load_both(struct disk *d, struct copy *p, struct copy *b)
{
	if (load_copy(d, 1, p, "primary"))
		return -1;
	if (p->alt_lba != d->last_lba) {
		say("primary: backup LBA %" PRIu64 " is not the last LBA %" PRIu64,
		    p->alt_lba, d->last_lba);
		return -1;
	}
	if (load_copy(d, d->last_lba, b, "backup"))
		return -1;
	if (b->alt_lba != 1 || b->n != p->n || b->esz != p->esz ||
	    memcmp(b->hdr_sector + 40, p->hdr_sector + 40, 32) /* usable range, disk GUID */ ||
	    memcmp(b->entries, p->entries, p->entries_bytes)) {
		say("backup: does not match the primary copy");
		return -1;
	}
	return 0;
}

static int name_is(const uint8_t *e, const char *name)
{
	size_t i, n = strlen(name);

	for (i = 0; i < 36; i++) {
		uint16_t ch = e[56 + 2 * i] | e[57 + 2 * i] << 8;

		if (i < n) {
			if (ch != (uint8_t)name[i])
				return 0;
		} else {
			return ch == 0;
		}
	}
	return n == 36;
}

static int find_entry(const struct copy *c, const char *name)
{
	int found = -1;

	for (uint32_t i = 0; i < c->n; i++) {
		if (!name_is(c->entries + (size_t)i * c->esz, name))
			continue;
		if (found >= 0)
			return -2;
		found = i;
	}
	return found;
}

static uint64_t entry_attr(const struct copy *c, int i)
{
	return le64(c->entries + (size_t)i * c->esz + 48);
}

static void describe(const char *tag, const char *name, uint64_t a)
{
	unsigned int f = a >> AB_SHIFT;

	say("%s %s attr=%#018" PRIx64 " priority=%u active=%u retry=%u successful=%u unbootable=%u",
	    tag, name, a, f & 3, f >> 2 & 1, f >> 3 & 7, f >> 6 & 1, f >> 7 & 1);
}

static int open_disk(struct disk *d, const char *path, int flags)
{
	struct stat st;
	uint64_t bytes;

	memset(d, 0, sizeof(*d));
	d->path = path;
	d->fd = open(path, flags | O_CLOEXEC);
	if (d->fd < 0) {
		say("cannot open %s: %s", path, strerror(errno));
		return -1;
	}
	if (fstat(d->fd, &st))
		return -1;
	if (S_ISBLK(st.st_mode)) {
		int ss = 0;

		d->is_blk = 1;
		if (ioctl(d->fd, BLKSSZGET, &ss) || ss <= 0 ||
		    ioctl(d->fd, BLKGETSIZE64, &bytes)) {
			say("%s: cannot read the sector size or the size", path);
			return -1;
		}
		d->ss = ss;
	} else if (S_ISREG(st.st_mode)) {
		const char *e = getenv("ABMARK_SECTOR");

		d->ss = e ? (uint32_t)strtoul(e, NULL, 10) : 4096;
		bytes = st.st_size;
	} else {
		say("%s: neither a block device nor a file", path);
		return -1;
	}
	if ((d->ss != 512 && d->ss != 4096) || bytes < 8ULL * d->ss || bytes % d->ss) {
		say("%s: unusable geometry (sector %u, %" PRIu64 " bytes)", path, d->ss, bytes);
		return -1;
	}
	d->last_lba = bytes / d->ss - 1;
	return 0;
}

static int cmd_status(const char *path)
{
	struct disk d;
	struct copy p = { 0 }, b = { 0 };
	int ia, ib, rc = 0;

	if (open_disk(&d, path, O_RDONLY))
		return EX_REFUSED;
	if (load_both(&d, &p, &b)) {
		rc = EX_REFUSED;
		goto out;
	}
	say("%s: sector %u, last LBA %" PRIu64 ", %u entries, both copies valid and equal",
	    path, d.ss, d.last_lba, p.n);
	ia = find_entry(&p, "boot_a");
	ib = find_entry(&p, "boot_b");
	if (ia >= 0)
		describe("primary", "boot_a", entry_attr(&p, ia));
	if (ib >= 0)
		describe("primary", "boot_b", entry_attr(&p, ib));
	if (ia < 0)
		rc = EX_REFUSED;
out:
	free_copy(&p);
	free_copy(&b);
	close(d.fd);
	return rc;
}

/* Writes the sector of entry IDX and then the header sector of copy C. */
static int write_copy(struct disk *d, struct copy *c, int idx, uint64_t attr)
{
	uint32_t off = (uint32_t)idx * c->esz;
	uint32_t sec = off / d->ss;
	uint8_t *h = c->hdr_sector;

	put64(c->entries + off + 48, attr);
	put32(h + 88, crc32_ieee(c->entries, c->entries_bytes));
	put32(h + 16, header_crc(h));
	if (write_at(d->fd, c->entries + (size_t)sec * d->ss, d->ss,
		     (off_t)(c->entries_lba + sec) * d->ss))
		return -1;
	if (write_at(d->fd, h, d->ss, (off_t)c->my_lba * d->ss))
		return -1;
	return fsync(d->fd);
}

static int check_after(const char *path, int idx, uint64_t want)
{
	struct disk d;
	struct copy p = { 0 }, b = { 0 };
	int rc = 0;

	/* Past the page cache: O_DIRECT, or drop the cache when that fails. */
	if (open_disk(&d, path, O_RDONLY | O_DIRECT)) {
		if (d.fd >= 0)
			close(d.fd);
		if (open_disk(&d, path, O_RDONLY))
			return -1;
		if (d.is_blk)
			ioctl(d.fd, BLKFLSBUF, 0);
	}
	if (load_both(&d, &p, &b) || find_entry(&p, "boot_a") != idx ||
	    entry_attr(&p, idx) != want || entry_attr(&b, idx) != want)
		rc = -1;
	free_copy(&p);
	free_copy(&b);
	close(d.fd);
	return rc;
}

static int parse_u64(const char *s, uint64_t *v)
{
	char *end;

	errno = 0;
	*v = strtoull(s, &end, 10);
	return errno || !*s || *end;
}

static int cmd_mark(const char *path, const char *s_start, const char *s_size, const char *s_stage)
{
	struct disk d;
	struct copy p = { 0 }, b = { 0 };
	uint64_t start, size, stage, first, last, old, attr;
	int idx, rc = EX_REFUSED;

	if (parse_u64(s_start, &start) || parse_u64(s_size, &size) ||
	    parse_u64(s_stage, &stage) || stage < 5 || stage > 7) {
		say("usage: mark DEV START SIZE STAGE, STAGE 5, 6 or 7");
		return EX_USAGE;
	}
	if (open_disk(&d, path, O_RDWR))
		return EX_REFUSED;
	if (load_both(&d, &p, &b))
		goto out;
	idx = find_entry(&p, "boot_a");
	if (idx < 0) {
		say("boot_a: %s", idx == -2 ? "more than one entry" : "no entry");
		goto out;
	}
	first = le64(p.entries + (size_t)idx * p.esz + 32);
	last = le64(p.entries + (size_t)idx * p.esz + 40);
	if (last < first || first * (d.ss / 512) != start ||
	    (last - first + 1) * (d.ss / 512) != size) {
		say("boot_a: LBA %" PRIu64 "-%" PRIu64 " is not start %" PRIu64 " size %" PRIu64
		    " (512-byte units)", first, last, start, size);
		goto out;
	}
	old = entry_attr(&p, idx);
	describe("before", "boot_a", old);
	if (!(old & ACTIVE_BIT) || (old & UNBOOTABLE_BIT)) {
		say("boot_a: not the active bootable slot, refusing");
		goto out;
	}
	attr = (old & ~AB_MASK) | (old & PRIO_ACTIVE) | stage << RETRY_SHIFT | SUCCESSFUL_BIT;
	if (attr == old) {
		say("boot_a: already successful with retry %" PRIu64 ", nothing written", stage);
		rc = 0;
		goto out;
	}
	if (write_copy(&d, &p, idx, attr)) {
		say("primary: write failed: %s", strerror(errno));
		rc = EX_IO;
		goto out;
	}
	if (write_copy(&d, &b, idx, attr)) {
		say("backup: write failed: %s", strerror(errno));
		rc = EX_IO;
		goto out;
	}
	if (check_after(path, idx, attr)) {
		say("written, but the read-back check FAILED");
		rc = EX_VERIFY;
		goto out;
	}
	describe("after", "boot_a", attr);
	say("stage %" PRIu64 ": primary and backup written and read back", stage);
	rc = 0;
out:
	free_copy(&p);
	free_copy(&b);
	close(d.fd);
	return rc;
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "status"))
		return cmd_status(argv[2]);
	if (argc == 6 && !strcmp(argv[1], "mark"))
		return cmd_mark(argv[2], argv[3], argv[4], argv[5]);
	fprintf(stderr, "usage: abmark status DEV | abmark mark DEV START SIZE STAGE\n");
	return EX_USAGE;
}
