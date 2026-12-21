/* Run inside the 32-bit ARM guest using the donor userspace headers. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "ion.h"
#include "ion-owl.h"

static void check_heap(int a, int b, unsigned id, unsigned flags, int reserved)
{
	struct ion_allocation_data alloc = {
		.len = 65536, .align = 4096, .heap_id_mask = 1U << id, .flags = flags,
	};
	struct ion_fd_data share = {0}, imported = {0};
	struct owl_ion_phys_data phys = {0};
	struct ion_custom_data custom = {OWL_ION_GET_PHY, (unsigned long)&phys};
	struct ion_handle_data release;
	unsigned char *mem;

	assert(ioctl(a, ION_IOC_ALLOC, &alloc) == 0);
	phys.handle = share.handle = alloc.handle;
	if (id == ION_HEAP_ID_PMEM) {
		assert(ioctl(a, ION_IOC_CUSTOM, &custom) == 0);
		assert(phys.size == alloc.len && !(phys.phys_addr & 4095));
		if (reserved)
			assert(phys.phys_addr >= 0x66000000 &&
			       phys.phys_addr + phys.size <= 0x68000000);
	}
	assert(ioctl(a, ION_IOC_SHARE, &share) == 0);
	imported.fd = share.fd;
	assert(ioctl(b, ION_IOC_IMPORT, &imported) == 0);
	mem = mmap(NULL, alloc.len, PROT_READ | PROT_WRITE, MAP_SHARED, share.fd, 0);
	assert(mem != MAP_FAILED);
	for (size_t i = 0; i < alloc.len; i++)
		assert(mem[i] == 0);
	memset(mem, 0xa5, alloc.len);
	assert(ioctl(a, ION_IOC_SYNC, &share) == 0);
	release.handle = alloc.handle;
	assert(ioctl(a, ION_IOC_FREE, &release) == 0);
	assert(ioctl(a, ION_IOC_CUSTOM, &custom) == -1 && errno == EINVAL);
	assert(munmap(mem, alloc.len) == 0);
	close(share.fd);
	imported.fd = -1;
	assert(ioctl(b, ION_IOC_MAP, &imported) == 0);
	mem = mmap(NULL, alloc.len, PROT_READ, MAP_SHARED, imported.fd, 0);
	assert(mem != MAP_FAILED && mem[0] == 0xa5 && mem[alloc.len - 1] == 0xa5);
	assert(munmap(mem, alloc.len) == 0);
	close(imported.fd);
	release.handle = imported.handle;
	assert(ioctl(b, ION_IOC_FREE, &release) == 0);
}

int main(int argc, char **argv)
{
	int a = open("/dev/ion", O_RDWR), b = open("/dev/ion", O_RDWR);
	assert(argc == 2 && a >= 0 && b >= 0);
	for (int i = 0; i < 16; i++) {
		check_heap(a, b, ION_HEAP_ID_PMEM, 0, atoi(argv[1]));
		check_heap(a, b, ION_HEAP_ID_PMEM, ION_FLAG_CACHED, atoi(argv[1]));
		check_heap(a, b, ION_HEAP_ID_PMEM, ION_FLAG_CACHED | ION_FLAG_CACHED_NEEDS_SYNC, atoi(argv[1]));
		check_heap(a, b, ION_HEAP_ID_SYSTEM, ION_FLAG_CACHED, 0);
	}
	close(b);
	close(a);
	puts("ION_ABI_PASS");
	return 0;
}
