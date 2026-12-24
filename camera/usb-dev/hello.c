/* First program run in camera RAM: reads only, reports into `r`. */
typedef unsigned int u32;
struct report { u32 magic, input, midr, start, size, crc32; };

unsigned char kaizen_main(struct report *r)
{
    const unsigned char *p = (const unsigned char *)r->start;
    u32 n = r->size, crc = ~0u, bit, midr;
    __asm__ volatile("mrc p15, 0, %0, c0, c0, 0" : "=r"(midr));
    while (n--) {
        crc ^= *p++;
        for (bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1));
    }
    r->crc32 = ~crc;
    r->midr = midr;
    r->input = ~r->input;
    r->magic = 0x5a49414b; /* "KAIZ" */
    return 0;
}
