/*
 * conv.h - 8888 -> 565 para encolher o quadro pela metade antes do USB.
 *
 * Formato do PSP: 8888 na memoria = R, G, B, A (u32 = A<<24 | B<<16 | G<<8 | R);
 * 565 = R nos bits 0-4, G 5-10, B 11-15.
 *
 * A versao VFPU usa vt5650.q (4 pixels por instrucao). Ambas aceitam
 * conversao no lugar (dst == src): cada saida fica antes da entrada lida.
 * O plugin confere a VFPU contra a versao em C no inicio e cai para C se
 * discordarem.
 */
#ifndef PCAST_CONV_H
#define PCAST_CONV_H

static inline void conv_8888_to_565_c(const unsigned *s, unsigned short *d, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        unsigned c = s[i];
        d[i] = ((c >> 3) & 0x001F) | ((c >> 5) & 0x07E0) | ((c >> 8) & 0xF800);
    }
}

/* n multiplo de 8, s alinhado a 16, d alinhado a 4. Thread com PSP_THREAD_ATTR_VFPU. */
static inline void conv_8888_to_565_vfpu(const unsigned *s, unsigned short *d, int n)
{
    __asm__ volatile(
        ".set push\n"
        ".set noreorder\n"
        "1:\n"
        "lv.q     C000, 0(%0)\n"
        "lv.q     C100, 16(%0)\n"
        "vt5650.q C010, C000\n"
        "vt5650.q C110, C100\n"
        "addiu    %0, %0, 32\n"
        "addiu    %2, %2, -8\n"
        "sv.s     S010, 0(%1)\n"
        "sv.s     S011, 4(%1)\n"
        "sv.s     S110, 8(%1)\n"
        "sv.s     S111, 12(%1)\n"
        "bgtz     %2, 1b\n"
        "addiu    %1, %1, 16\n"          /* delay slot */
        ".set pop\n"
        : "+r"(s), "+r"(d), "+r"(n)
        :
        : "memory");
}

#endif
