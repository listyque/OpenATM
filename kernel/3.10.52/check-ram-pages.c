/* Verify user-owned pages across the 128 MiB boundary on the ARMv7 guest.
 * Build with zig cc -target arm-linux-musleabihf -mcpu=cortex_a5 -Os -static
 * and put check-ram-pages alongside the services Image before running --memory-256.
 */
#include <inttypes.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int main(void)
{
    const size_t bytes = 136u << 20;
    const size_t page = 4096;
    if (sysconf(_SC_PAGESIZE) != page)
        return 1;
    volatile uint32_t *data = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (data == MAP_FAILED)
        return 2;
    for (size_t i = 0; i < bytes / 4; ++i)
        data[i] = (uint32_t)i * 2654435761u;
    for (size_t i = bytes / 4; i-- > 0;)
        if (data[i] != (uint32_t)i * 2654435761u)
            return 3;

    FILE *io = fopen("/proc/iomem", "r");
    char line[160], name[96];
    unsigned long base = ~0ul, start, end;
    if (!io)
        return 4;
    while (fgets(line, sizeof(line), io))
        if (sscanf(line, "%lx-%lx : %95[^\n]", &start, &end, name) == 3 &&
            !strcmp(name, "System RAM") && start < base)
            base = start;
    fclose(io);
    /* A reserved first page may split System RAM on the physical board. */
    if (base == ~0ul)
        return 5;
    base &= ~((1ul << 20) - 1);
    int map = open("/proc/self/pagemap", O_RDONLY);
    if (map < 0 || lseek(map, ((uintptr_t)data / page) * sizeof(uint64_t), SEEK_SET) < 0)
        return 6;
    size_t upper = 0;
    uint64_t highest = 0;
    uint64_t entries[128];
    for (size_t i = 0; i < bytes / page; ++i) {
        if (i % 128 == 0 && read(map, entries, sizeof(entries)) != sizeof(entries))
            return 7;
        uint64_t entry = entries[i % 128];
        if (!(entry >> 63))
            return 7;
        uint64_t address = (entry & ((UINT64_C(1) << 55) - 1)) * page;
        if (address < base || address - base >= (256u << 20))
            return 8;
        if (address - base >= (128u << 20))
            ++upper;
        if (address > highest)
            highest = address;
    }
    close(map);
    printf("XGB35_RAM_PAGES verified_mib=136 upper_pages=%zu highest_page=%#" PRIx64 "\n",
           upper, highest);
    return upper == 0;
}
