/* mkfat12 — build a 1.44 MB FAT12 image (matches fat_load_bpb's BPB). */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    const uint32_t secs = 2880;          /* 1.44M */
    const uint16_t reserved = 1, fats = 2, root_ents = 224, fatsz = 9;
    const uint8_t spc = 1, media = 0xF0;
    uint8_t *img;
    uint32_t i;
    FILE *f;

    if (argc != 2) { fprintf(stderr, "usage: mkfat12 out.img\n"); return 2; }
    img = (uint8_t *)calloc(secs, 512);
    if (!img) return 1;

    /* boot sector / BPB (offsets as read by fat_load_bpb) */
    img[0] = 0xEB; img[1] = 0x3C; img[2] = 0x90;
    memcpy(img + 3, "MSDOS4.0", 8);
    img[11] = 0x00; img[12] = 0x02;        /* bytes/sec 512 */
    img[13] = spc;
    img[14] = (uint8_t)reserved; img[15] = 0;
    img[16] = fats;
    img[17] = (uint8_t)root_ents; img[18] = (uint8_t)(root_ents >> 8);
    img[19] = (uint8_t)secs; img[20] = (uint8_t)(secs >> 8);
    img[21] = media;
    img[22] = (uint8_t)fatsz; img[23] = (uint8_t)(fatsz >> 8);
    img[24] = 18; img[25] = 0;             /* sectors/track */
    img[26] = 2;  img[27] = 0;             /* heads */
    img[510] = 0x55; img[511] = 0xAA;

    /* FAT #1 and #2: media descriptor + end-of-chain */
    for (i = 0; i < fats; i++) {
        uint8_t *fat = img + (reserved + i * fatsz) * 512;
        fat[0] = media; fat[1] = 0xFF; fat[2] = 0xFF;
    }

    f = fopen(argv[1], "wb");
    if (!f) { perror(argv[1]); free(img); return 1; }
    if (fwrite(img, 512, secs, f) != secs) { perror("write"); fclose(f); free(img); return 1; }
    fclose(f);
    free(img);
    return 0;
}
