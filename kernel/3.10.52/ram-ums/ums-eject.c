#include <fcntl.h>
#include <scsi/sg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int scsi_cmd(int fd, const uint8_t *cdb, uint8_t cdb_len)
{
	uint8_t sense[32];
	struct sg_io_hdr io;

	memset(&io, 0, sizeof(io));
	memset(sense, 0, sizeof(sense));
	io.interface_id = 'S';
	io.cmdp = (unsigned char *)cdb;
	io.cmd_len = cdb_len;
	io.dxfer_direction = SG_DXFER_NONE;
	io.sbp = sense;
	io.mx_sb_len = sizeof(sense);
	io.timeout = 5000;

	if (ioctl(fd, SG_IO, &io) < 0) {
		perror("SG_IO");
		return -1;
	}
	if ((io.info & SG_INFO_OK_MASK) != SG_INFO_OK) {
		fprintf(stderr, "scsi op=0x%02x status=%u host=%u driver=%u sense=%02x/%02x/%02x\n",
			cdb[0], io.status, io.host_status, io.driver_status,
			sense[2] & 0x0f, sense[12], sense[13]);
		return -1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	const uint8_t allow[6] = { 0x1e, 0, 0, 0, 0, 0 };
	const uint8_t sync_cache[10] = { 0x35, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	const uint8_t eject_loej[6] = { 0x1b, 0, 0, 0, 0x02, 0 };
	int fd;

	if (argc != 2) {
		fprintf(stderr, "usage: %s /dev/sdX\n", argv[0]);
		return 2;
	}
	fd = open(argv[1], O_RDWR);
	if (fd < 0)
		fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		perror("open");
		return 1;
	}
	(void)fsync(fd);
	(void)scsi_cmd(fd, sync_cache, sizeof(sync_cache));
	(void)scsi_cmd(fd, allow, sizeof(allow));
	if (scsi_cmd(fd, eject_loej, sizeof(eject_loej)) < 0) {
		close(fd);
		return 1;
	}
	fprintf(stderr, "ums-eject: ejected %s\n", argv[1]);
	close(fd);
	return 0;
}
