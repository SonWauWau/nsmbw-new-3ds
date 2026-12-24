/* dol_dump: print the section table of a real .dol. Usage: dol_dump main.dol */
#include "wii_dol.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char** argv)
{
    FILE* fp; long n; uint8_t* buf; WiiDol dol; WiiDolError e; int i;
    if (argc < 2) { fprintf(stderr, "usage: %s file.dol\n", argv[0]); return 2; }
    fp = fopen(argv[1], "rb"); if (!fp) { perror("open"); return 2; }
    fseek(fp, 0, SEEK_END); n = ftell(fp); fseek(fp, 0, SEEK_SET);
    buf = (uint8_t*)malloc((size_t)n); if (fread(buf, 1, (size_t)n, fp) != (size_t)n) return 2; fclose(fp);
    e = wii_dol_parse(buf, (size_t)n, &dol);
    if (e) { printf("parse error: %s\n", wii_dol_error_string(e)); return 1; }
    printf("entry 0x%08X  bss 0x%08X+0x%X  text 0x%08X-0x%08X\n", dol.entry_point, dol.bss_address, dol.bss_size, dol.text_start, dol.text_end);
    for (i = 0; i < dol.section_count; i++)
        printf("%-5s #%-2d file 0x%06X  addr 0x%08X  size 0x%06X\n", dol.sections[i].is_text ? "text" : "data",
               dol.sections[i].index, dol.sections[i].file_offset, dol.sections[i].address, dol.sections[i].size);
    free(buf); return 0;
}
