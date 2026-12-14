/*
 * PSP Cast - plugin kernel (ARK-4, contexto "game"): manda a tela do jogo
 * para o PC pelo USB e injeta os controles que o PC devolve.
 *
 * Leve por construcao:
 *  - nada roda ate o programa do PC mandar HELLO;
 *  - o quadro vai no formato nativo do jogo (o PC converte);
 *  - a copia VRAM -> buffer e por DMA (sceDmacMemcpy) e o envio USB tambem,
 *    entao a CPU do PSP so orquestra;
 *  - a copia e feita logo apos o vblank, quando o jogo acabou de trocar o
 *    buffer exibido, e leva poucos ms -- o envio USB (lento) sai da copia.
 */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspdisplay_kernel.h>
#include <pspctrl.h>
#include <pspaudio.h>
#include <pspintrman.h>
#include <pspsdk.h>
#include <psppower.h>
#include <pspusb.h>
#include <pspdmac.h>
#include <pspsysmem_kernel.h>
#include <psputilsforkernel.h>
#include <pspinit.h>
#include <systemctrl.h>
#include <string.h>

#include "pcast_protocol.h"
#include "usbdrv.h"
#include "conv.h"

PSP_MODULE_INFO("pspcast", 0x1007, 1, 0);

#define LOG_PATH "ms0:/pspcast.log"
#define LOG_MAX  (64 * 1024)

static volatile int g_running = 1;
static volatile int g_streaming;
static volatile int g_need_ack;
static volatile int g_fps = 30;
static volatile int g_audio_on;
static volatile int g_full_color;
static volatile int g_interlace;
static volatile int g_noflip;
static pcast_status g_dbg;
static volatile int g_method_reset = 1;
static volatile int g_force_convert;
static volatile int g_pipe_fields;   /* --interlace: meio quadro em vez de inteiro */
static int g_auto32;
static int g_auto32_blocked;            /* 32 bits nao acompanhou: so 16 ate reconectar */
static int g_field_on;                 /* --fps 60 e jogo rapido: entrelacado ativo */
static unsigned int fm_us[2], fm_n[2];  /* medicao da leitura do meio quadro: [0] DMA, [1] cache */
static int g_conv = PCAST_CONV_CPU;

static unsigned char *g_buf;        /* PCAST_BLOCK_HDR + pixels, alinhado a 64 */
static unsigned int   g_buf_data;   /* bytes de pixels que cabem               */
static unsigned int   g_kfree;
static int            g_hooks;
static char           g_game[40];

/* Threads do plugin, para o module_stop esperar cada uma terminar. */
static SceUID g_threads[4];
static int    g_thread_n;

static int start_thread(const char *name, SceKernelThreadEntry fn, int prio, int stack, SceUInt attr)
{
    SceUID th = sceKernelCreateThread(name, fn, prio, stack, attr, NULL);
    if (th < 0)
        return th;
    if (sceKernelStartThread(th, 0, NULL) < 0) {
        sceKernelDeleteThread(th);
        return -1;
    }
    if (g_thread_n < (int)(sizeof(g_threads) / sizeof(g_threads[0])))
        g_threads[g_thread_n++] = th;
    return th;
}

/* ------------------------------------------------------------------ */
/* Log                                                                 */
/* ------------------------------------------------------------------ */

/*
 * Nada de escrever no cartao enquanto o sistema sobe: um sceIoOpen no ms0
 * durante o boot do XMB (o module_start, ou logo depois) travava o PSP --
 * sempre, depois de sair de um jogo. Ate a thread principal liberar
 * (g_log_ready), as linhas ficam guardadas aqui e vao juntas depois.
 */
static volatile int g_log_ready;
static char g_log_pend[1024];
static int g_log_pend_n;

static void logf_(const char *msg, unsigned int a, unsigned int b)
{
    static const char hex[] = "0123456789ABCDEF";
    char line[160];
    int n = 0, i;
    unsigned int v[2] = { a, b };
    while (*msg && n < 100) line[n++] = *msg++;
    for (i = 0; i < 2; i++) {
        int s;
        line[n++] = ' ';
        line[n++] = '0';
        line[n++] = 'x';
        for (s = 28; s >= 0; s -= 4) line[n++] = hex[(v[i] >> s) & 15];
    }
    line[n++] = '\n';
    if (!g_log_ready) {
        if (g_log_pend_n + n <= (int)sizeof(g_log_pend)) {
            memcpy(g_log_pend + g_log_pend_n, line, n);
            g_log_pend_n += n;
        }
        return;
    }
    SceUID fd = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd >= 0) {
        if (g_log_pend_n) {
            sceIoWrite(fd, g_log_pend, g_log_pend_n);
            g_log_pend_n = 0;
        }
        sceIoWrite(fd, line, n);
        sceIoClose(fd);
    }
}

/* ------------------------------------------------------------------ */
/* Controles remotos                                                   */
/* ------------------------------------------------------------------ */

#define REMOTE_MASK (PSP_CTRL_SELECT | PSP_CTRL_START | PSP_CTRL_UP | PSP_CTRL_RIGHT | \
                     PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | \
                     PSP_CTRL_TRIANGLE | PSP_CTRL_CIRCLE | PSP_CTRL_CROSS | PSP_CTRL_SQUARE)

static volatile unsigned int  r_buttons;
static volatile unsigned char r_lx = 128, r_ly = 128, r_analog;
static volatile unsigned int  r_make, r_break;   /* bordas ainda nao lidas por latch */
static volatile unsigned int  r_last_us;
static volatile int g_exit_req;
static volatile int g_screen_off_req;   /* PC quer a tela do PSP apagada */

static int remote_live(void)
{
    return g_streaming && (unsigned int)sceKernelGetSystemTimeLow() - r_last_us < 1000000;
}

static void remote_set(const pcast_input *in)
{
    unsigned int nb = in->buttons & REMOTE_MASK;
    unsigned int changed = nb ^ r_buttons;
    r_make  |= changed & nb;
    r_break |= changed & ~nb;
    r_buttons = nb;
    r_lx = in->lx;
    r_ly = in->ly;
    r_analog = in->analog;
    r_last_us = sceKernelGetSystemTimeLow();
    if (in->cmd == PCAST_CMD_EXIT_GAME && sceKernelInitKeyConfig() != PSP_INIT_KEYCONFIG_VSH)
        g_exit_req = 1;
    if (in->cmd == PCAST_CMD_SCREEN_TOGGLE)
        g_screen_off_req = !g_screen_off_req;
    /* O PSP mede inatividade pelos botoes fisicos: sem isto o XMB dorme mesmo
     * com alguem jogando pelo PC. Com a tela apagada de proposito, so o aviso
     * de "nao suspender" -- o ALL faria o sistema reacender a luz. */
    if (nb || in->analog)
        scePowerTick(g_screen_off_req ? PSP_POWER_TICK_SUSPEND : PSP_POWER_TICK_ALL);
}

static void check_combo(unsigned int phys);

static void apply(SceCtrlData *pad, int n, int negative)
{
    int i;
    unsigned int b;
    if (n > 0)
        check_combo(negative ? ~pad[n - 1].Buttons : pad[n - 1].Buttons);
    if (n <= 0 || !remote_live())
        return;
    b = r_buttons;
    for (i = 0; i < n && i < 64; i++) {
        if (negative) pad[i].Buttons &= ~b;
        else          pad[i].Buttons |= b;
        if (r_analog) {
            pad[i].Lx = r_lx;
            pad[i].Ly = r_ly;
        }
    }
}

static int (*o_peek_pos)(SceCtrlData *, int);
static int (*o_peek_neg)(SceCtrlData *, int);
static int (*o_read_pos)(SceCtrlData *, int);
static int (*o_read_neg)(SceCtrlData *, int);
static int (*o_peek_latch)(SceCtrlLatch *);
static int (*o_read_latch)(SceCtrlLatch *);

static int h_peek_pos(SceCtrlData *p, int c) { int r = o_peek_pos(p, c); apply(p, r, 0); return r; }
static int h_peek_neg(SceCtrlData *p, int c) { int r = o_peek_neg(p, c); apply(p, r, 1); return r; }
static int h_read_pos(SceCtrlData *p, int c) { int r = o_read_pos(p, c); apply(p, r, 0); return r; }

/* O XMB le os botoes por vshCtrlReadBufferPositive (sceVshBridge), que chama
 * o sceCtrl de dentro do kernel -- sem passar pela tabela de syscalls que os
 * hooks acima trocam. E o mesmo ponto que os VSH Menus dos CFWs usam. */
static int (*o_vsh_read)(SceCtrlData *, int);
static int h_vsh_read(SceCtrlData *p, int c) { int r = o_vsh_read(p, c); apply(p, r, 0); return r; }
static int h_read_neg(SceCtrlData *p, int c) { int r = o_read_neg(p, c); apply(p, r, 1); return r; }

static void apply_latch(SceCtrlLatch *l, int consume)
{
    if (!remote_live())
        return;
    l->uiMake    |= r_make;
    l->uiBreak   |= r_break;
    l->uiPress   |= r_buttons;
    l->uiRelease &= ~r_buttons;
    if (consume) {
        r_make = 0;
        r_break = 0;
    }
}

static int h_peek_latch(SceCtrlLatch *l) { int r = o_peek_latch(l); if (r >= 0) apply_latch(l, 0); return r; }
static int h_read_latch(SceCtrlLatch *l) { int r = o_read_latch(l); if (r >= 0) apply_latch(l, 1); return r; }

/* Hooks instalados, para o module_stop devolver a tabela de syscalls. */
#define MAX_HOOKS 32
static struct { void *orig, *repl; } g_hook_tab[MAX_HOOKS];
static int g_hook_n;

static void hook_in(const char *mod, const char *lib, u32 nid, void *repl, void **orig)
{
    u32 f = sctrlHENFindFunction(mod, lib, nid);
    if (!f) {
        if (strcmp(lib, "sceVshBridge") != 0)   /* so existe no XMB */
            logf_(lib, nid, 0);
        return;
    }
    *orig = (void *)f;
    sctrlHENPatchSyscall((void *)f, repl);
    if (g_hook_n < MAX_HOOKS) {
        g_hook_tab[g_hook_n].orig = (void *)f;
        g_hook_tab[g_hook_n].repl = repl;
        g_hook_n++;
    }
    g_hooks++;
}

static void unhook_all(void)
{
    while (g_hook_n > 0) {
        g_hook_n--;
        sctrlHENPatchSyscall(g_hook_tab[g_hook_n].repl, g_hook_tab[g_hook_n].orig);
    }
}

static void hook(u32 nid, void *repl, void **orig)
{
    hook_in("sceController_Service", "sceCtrl", nid, repl, orig);
}

static void install_audio_hooks(void);
static void install_usb_hooks(void);
static void install_flip_hook(void);

static void install_hooks(void)
{
    hook(0x3A622550, h_peek_pos,   (void **)&o_peek_pos);    /* sceCtrlPeekBufferPositive */
    hook(0xC152080A, h_peek_neg,   (void **)&o_peek_neg);    /* sceCtrlPeekBufferNegative */
    hook(0x1F803938, h_read_pos,   (void **)&o_read_pos);    /* sceCtrlReadBufferPositive */
    hook_in("sceVshBridge_Driver", "sceVshBridge", 0xC6395C03,
            h_vsh_read, (void **)&o_vsh_read);               /* vshCtrlReadBufferPositive */
    hook(0x60B81F86, h_read_neg,   (void **)&o_read_neg);    /* sceCtrlReadBufferNegative */
    hook(0xB1D0E5CD, h_peek_latch, (void **)&o_peek_latch);  /* sceCtrlPeekLatch          */
    hook(0x0B588501, h_read_latch, (void **)&o_read_latch);  /* sceCtrlReadLatch          */
    install_audio_hooks();
    install_usb_hooks();
    install_flip_hook();
    sceKernelDcacheWritebackAll();
    sceKernelIcacheInvalidateAll();
}

/* ------------------------------------------------------------------ */
/* Som                                                                 */
/* ------------------------------------------------------------------ */

/*
 * Os hooks de saida copiam cada bloco PCM que o jogo manda tocar para um
 * anel em memoria de kernel; a thread de som envia o anel pelo 0x83. Cada
 * registro ja sai no formato do protocolo (pcast_hdr + pcast_audio + PCM),
 * com tamanho multiplo de 64, para o envio sair direto do anel.
 */
#define AUDIO_RING    (128 * 1024)
#define AUDIO_MAX_REC (32 * 1024)

static unsigned char *g_ring;
static volatile unsigned int ring_rd, ring_wr, ring_wrap = AUDIO_RING;
static volatile unsigned int g_audio_drops;
static SceUID g_audio_sema = -1;

/* Parametros de cada fonte: canais 0-7, SRC (8), Output2 (9). */
static int au_samples[10];
static int au_channels[10] = { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 };
static int au_rate[10] = { 44100, 44100, 44100, 44100, 44100, 44100, 44100, 44100, 44100, 44100 };

static void capture(int stream, int vol_l, int vol_r, const void *pcm)
{
    if (!g_streaming || !g_audio_on || !g_ring || !pcm || stream < 0 || stream > 9)
        return;
    int frames = au_samples[stream];
    int bytes = frames * au_channels[stream] * 2;
    if (frames <= 0 || bytes > AUDIO_MAX_REC)
        return;
    unsigned int rec = (sizeof(pcast_hdr) + sizeof(pcast_audio) + bytes + 63) & ~63u;

    /* Com as interrupcoes desligadas so a reserva do espaco; a copia do PCM
     * (ate 32 KB) vem depois, com elas ligadas. O registro so fica visivel
     * para a thread de som quando o magic e gravado, por ultimo. */
    unsigned int intr = sceKernelCpuSuspendIntr();
    unsigned int rd = ring_rd, wr = ring_wr, pos;
    if (wr >= rd) {
        if (AUDIO_RING - wr >= rec) pos = wr;
        else if (rd > rec) { ring_wrap = wr; pos = 0; }
        else goto drop;
    } else if (rd - wr > rec) {
        pos = wr;
    } else {
        goto drop;
    }
    pcast_hdr *h = (pcast_hdr *)(g_ring + pos);
    h->magic = 0;                       /* reservado, ainda nao pronto */
    h->len = rec - sizeof(*h);
    ring_wr = pos + rec;
    sceKernelCpuResumeIntr(intr);
    {
        pcast_audio *a = (pcast_audio *)(h + 1);
        h->type = PCAST_PKT_AUDIO;
        h->flags = 0;
        h->reserved = 0;
        h->arg = 0;
        a->stream = stream;
        a->channels = au_channels[stream];
        a->vol_l = vol_l;
        a->vol_r = vol_r;
        a->reserved = 0;
        a->rate = au_rate[stream];
        a->samples = frames;
        memcpy(a + 1, pcm, bytes);
        __asm__ volatile("" ::: "memory");   /* dados antes do magic */
        ((volatile pcast_hdr *)h)->magic = PCAST_MAGIC;
    }
    {
        int k1 = pspSdkSetK1(0);       /* hook na syscall do jogo: ver h_setfb */
        sceKernelSignalSema(g_audio_sema, 1);
        pspSdkSetK1(k1);
    }
    return;
drop:
    g_audio_drops++;
    sceKernelCpuResumeIntr(intr);
}

static int (*o_ch_reserve)(int, int, int);
static int (*o_ch_datalen)(int, int);
static int (*o_ch_config)(int, int);
static int (*o_set_freq)(int);
static int (*o_out)(int, int, void *);
static int (*o_out_blk)(int, int, void *);
static int (*o_out_pan)(int, int, int, void *);
static int (*o_out_pan_blk)(int, int, int, void *);
static int (*o_src_reserve)(int, int, int);
static int (*o_src_blk)(int, void *);
static int (*o_o2_reserve)(int);
static int (*o_o2_len)(int);
static int (*o_o2_blk)(int, void *);

static int h_ch_reserve(int ch, int samples, int fmt)
{
    int r = o_ch_reserve(ch, samples, fmt);
    if (r >= 0 && r < 8) {
        au_samples[r] = samples;
        au_channels[r] = (fmt == PSP_AUDIO_FORMAT_MONO) ? 1 : 2;
    }
    return r;
}

static int h_ch_datalen(int ch, int samples)
{
    int r = o_ch_datalen(ch, samples);
    if (r >= 0 && ch >= 0 && ch < 8)
        au_samples[ch] = samples;
    return r;
}

static int h_ch_config(int ch, int fmt)
{
    int r = o_ch_config(ch, fmt);
    if (r >= 0 && ch >= 0 && ch < 8)
        au_channels[ch] = (fmt == PSP_AUDIO_FORMAT_MONO) ? 1 : 2;
    return r;
}

static int h_set_freq(int freq)
{
    int r = o_set_freq(freq), i;
    if (r >= 0)
        for (i = 0; i < 8; i++) au_rate[i] = freq;
    return r;
}

static int h_out(int ch, int vol, void *buf)              { capture(ch, vol, vol, buf); return o_out(ch, vol, buf); }
static int h_out_blk(int ch, int vol, void *buf)          { capture(ch, vol, vol, buf); return o_out_blk(ch, vol, buf); }
static int h_out_pan(int ch, int l, int r, void *buf)     { capture(ch, l, r, buf); return o_out_pan(ch, l, r, buf); }
static int h_out_pan_blk(int ch, int l, int r, void *buf) { capture(ch, l, r, buf); return o_out_pan_blk(ch, l, r, buf); }

static int h_src_reserve(int samples, int freq, int channels)
{
    int r = o_src_reserve(samples, freq, channels);
    if (r >= 0) {
        au_samples[PCAST_AUDIO_STREAM_SRC] = samples;
        au_rate[PCAST_AUDIO_STREAM_SRC] = freq ? freq : 44100;
        au_channels[PCAST_AUDIO_STREAM_SRC] = channels == 1 ? 1 : 2;
    }
    return r;
}

static int h_src_blk(int vol, void *buf) { capture(PCAST_AUDIO_STREAM_SRC, vol, vol, buf); return o_src_blk(vol, buf); }

static int h_o2_reserve(int samples)
{
    int r = o_o2_reserve(samples);
    if (r >= 0) au_samples[PCAST_AUDIO_STREAM_OUT2] = samples;
    return r;
}

static int h_o2_len(int samples)
{
    int r = o_o2_len(samples);
    if (r >= 0) au_samples[PCAST_AUDIO_STREAM_OUT2] = samples;
    return r;
}

static int h_o2_blk(int vol, void *buf) { capture(PCAST_AUDIO_STREAM_OUT2, vol, vol, buf); return o_o2_blk(vol, buf); }

#define AHOOK(nid, h, o) hook_in("sceAudio_Driver", "sceAudio", nid, h, (void **)&o)
static void install_audio_hooks(void)
{
    AHOOK(0x5EC81C55, h_ch_reserve,  o_ch_reserve);   /* sceAudioChReserve             */
    AHOOK(0xCB2E439E, h_ch_datalen,  o_ch_datalen);   /* sceAudioSetChannelDataLen     */
    AHOOK(0x95FD0C2D, h_ch_config,   o_ch_config);    /* sceAudioChangeChannelConfig   */
    AHOOK(0xA2BEAA6C, h_set_freq,    o_set_freq);     /* sceAudioSetFrequency          */
    AHOOK(0x8C1009B2, h_out,         o_out);          /* sceAudioOutput                */
    AHOOK(0x136CAF51, h_out_blk,     o_out_blk);      /* sceAudioOutputBlocking        */
    AHOOK(0xE2D56B2D, h_out_pan,     o_out_pan);      /* sceAudioOutputPanned          */
    AHOOK(0x13F592BC, h_out_pan_blk, o_out_pan_blk);  /* sceAudioOutputPannedBlocking  */
    AHOOK(0x38553111, h_src_reserve, o_src_reserve);  /* sceAudioSRCChReserve          */
    AHOOK(0xE0727056, h_src_blk,     o_src_blk);      /* sceAudioSRCOutputBlocking     */
    AHOOK(0x01562BA3, h_o2_reserve,  o_o2_reserve);   /* sceAudioOutput2Reserve        */
    AHOOK(0x63F2889C, h_o2_len,      o_o2_len);       /* sceAudioOutput2ChangeLength   */
    AHOOK(0x2D53F36E, h_o2_blk,      o_o2_blk);       /* sceAudioOutput2OutputBlocking */
}

static void audio_init(void)
{
    SceUID id = sceKernelAllocPartitionMemory(1, "pcast_audio", PSP_SMEM_High, AUDIO_RING + 64, NULL);
    if (id >= 0)
        g_ring = (unsigned char *)(((unsigned int)sceKernelGetBlockHeadAddr(id) + 63) & ~63u);
    g_audio_sema = sceKernelCreateSema("pcast_au", 0, 0, 1000, NULL);
}

static int audio_thread(SceSize args, void *argp)
{
    /* Fecha cada envio: 32 bytes = pacote curto (ver pcast_protocol.h). */
    static unsigned char term[64] __attribute__((aligned(64)));
    pcast_hdr *t = (pcast_hdr *)term;
    (void)args; (void)argp;
    memset(term, 0, sizeof(term));
    t->magic = PCAST_MAGIC;
    t->type = PCAST_PKT_NOP;
    t->len = 16;

    static unsigned char st[64] __attribute__((aligned(64)));
    unsigned int last_status = 0;

    while (g_running) {
        SceUInt to = 20000;
        sceKernelWaitSema(g_audio_sema, 1, &to);
        if (g_streaming && sceKernelGetSystemTimeLow() - last_status > 1000000) {
            pcast_hdr *sh = (pcast_hdr *)st;
            last_status = sceKernelGetSystemTimeLow();
            memset(st, 0, sizeof(st));
            sh->magic = PCAST_MAGIC;
            sh->type = PCAST_PKT_STATUS;
            sh->len = sizeof(pcast_status);
            memcpy(st + sizeof(*sh), &g_dbg, sizeof(g_dbg));
            usb_send(USB_EP_AUDIO, st, sizeof(*sh) + sizeof(pcast_status), 200000);   /* 48: pacote curto */
        }
        if (!g_ring)
            continue;
        if (!g_streaming || !g_audio_on) {
            unsigned int intr;
            intr = sceKernelCpuSuspendIntr();
            ring_rd = ring_wr = 0;
            ring_wrap = AUDIO_RING;
            sceKernelCpuResumeIntr(intr);
            continue;
        }
        int sent = 0, ok = 1;
        while (ok) {
            unsigned int intr = sceKernelCpuSuspendIntr();
            unsigned int rd = ring_rd, wr = ring_wr, wrap = ring_wrap, end;
            if (rd == wr) {
                sceKernelCpuResumeIntr(intr);
                break;
            }
            if (wr < rd && rd >= wrap) {      /* produtor deu a volta */
                ring_rd = 0;
                ring_wrap = AUDIO_RING;
                sceKernelCpuResumeIntr(intr);
                continue;
            }
            end = (wr > rd) ? wr : wrap;
            sceKernelCpuResumeIntr(intr);

            /* So os registros ja copiados (magic gravado), em ordem: um hook
             * que ainda esta copiando o PCM segura os seguintes ate a proxima volta. */
            unsigned int ready = rd;
            while (ready < end) {
                const volatile pcast_hdr *rh = (const volatile pcast_hdr *)(g_ring + ready);
                if (rh->magic != PCAST_MAGIC)
                    break;
                ready += sizeof(pcast_hdr) + rh->len;
            }
            if (ready > end) {          /* registro corrompido: descarta o anel e segue */
                intr = sceKernelCpuSuspendIntr();
                ring_rd = ring_wr;
                sceKernelCpuResumeIntr(intr);
                break;
            }
            if (ready == rd)            /* o primeiro ainda esta em copia */
                break;

            if (usb_send(USB_EP_AUDIO, g_ring + rd, ready - rd, 200000) <= 0)
                ok = 0;
            sent = 1;

            /* Falhou: descarta so o que tentou mandar (som velho nao serve). Pular
             * ate o ring_wr descartaria tambem um registro em copia, e o espaco
             * dele poderia ser reservado de novo com a copia ainda em curso. */
            intr = sceKernelCpuSuspendIntr();
            ring_rd = ready;
            sceKernelCpuResumeIntr(intr);
        }
        if (sent && ok)
            usb_send(USB_EP_AUDIO, term, 32, 200000);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Quadro pronto                                                       */
/* ------------------------------------------------------------------ */

/*
 * Copiar no vblank pega, em jogos que trocam de buffer fora do ritmo do
 * vblank (Gran Turismo), um buffer que a GPU ainda esta desenhando -- a
 * imagem sai com pedacos de quadros diferentes. O jogo avisa quando um
 * quadro esta pronto chamando sceDisplaySetFrameBuf; copiar esse buffer
 * logo em seguida pega sempre um quadro inteiro (o jogo passa a desenhar no
 * outro). Sem flips (XMB, jogos que nao usam a syscall), volta ao vblank.
 */
static volatile unsigned int f_top, f_seq, f_last_us;
static volatile int f_bw, f_fmt;
static SceUID g_flip_sema = -1;
static int (*o_setfb)(void *, int, int, int);

static int h_setfb(void *top, int bw, int fmt, int sync)
{
    int r = o_setfb(top, bw, fmt, sync);
    if (r >= 0 && top && g_streaming) {
        f_top = (unsigned int)top;
        f_bw = bw;
        f_fmt = fmt;
        f_seq++;
        f_last_us = sceKernelGetSystemTimeLow();
        g_dbg.flips++;
        /* O hook roda na syscall do jogo, com o k1 de usuario: assim o kernel
         * recusa mexer num semaforo do plugin. Zera o k1 so para isso. */
        int k1 = pspSdkSetK1(0);
        sceKernelSignalSema(g_flip_sema, 1);
        pspSdkSetK1(k1);
    }
    return r;
}

static void install_flip_hook(void)
{
    g_flip_sema = sceKernelCreateSema("pcast_flip", 0, 0, 1, NULL);
    hook_in("sceDisplay_Service", "sceDisplay", 0x289D82FE, h_setfb, (void **)&o_setfb);  /* sceDisplaySetFrameBuf */
}

/* ------------------------------------------------------------------ */
/* Convivencia com o Modo USB do XMB                                   */
/* ------------------------------------------------------------------ */

/*
 * O PSP so tem um USB. Quando outro modulo (o Modo USB do XMB, um jogo com
 * acessorio USB) liga um driver USB, o plugin solta o dele antes.
 *
 * O XMB liga o USB por dentro do kernel, sem passar pela tabela de
 * syscalls, entao o sceUsbStart e desviado na propria funcao: a primeira
 * instrucao vira um salto para h_usb_start, e um trampolim com as duas
 * instrucoes originais + salto de volta chama a funcao verdadeira.
 *
 * A religacao nao depende da ordem das chamadas do XMB: o laco de video so
 * religa depois de 2 s seguidos sem nenhum driver USB ativado no barramento.
 *
 * Saida de emergencia: SELECT + L + R por 1 s no PSP liga/desliga o USB do
 * plugin ate o proximo boot.
 */
static volatile int g_usb_yield;        /* soltamos para outro modulo   */
static volatile int g_usb_manual_off;   /* desligado pelo combo         */
static volatile int g_combo_toggle;     /* combo pedido, laco atende    */
static volatile int g_self_usb;         /* chamadas USB do proprio plugin */
static volatile unsigned int g_usb_retry_at, g_usb_quiet_since;

typedef struct { u32 code[4]; } trampoline;
static trampoline tr_usb_start __attribute__((aligned(16)));

static int is_branch(u32 ins)
{
    u32 op = ins >> 26, fn = ins & 0x3F;
    if (op == 0 && (fn == 0x08 || fn == 0x09)) return 1;     /* jr, jalr       */
    if (op == 1 || (op >= 2 && op <= 7)) return 1;           /* regimm, j, jal, beq... */
    if (op >= 0x14 && op <= 0x17) return 1;                  /* beql...        */
    if (op == 0x11 || op == 0x12) return 1;                  /* bc1x / vfpu bc */
    return 0;
}

/* Desvia `addr` para `repl`. Retorna o trampolim que chama a original, ou NULL. */
static void *hijack(u32 addr, void *repl, trampoline *tr)
{
    u32 *f = (u32 *)addr;
    if (!addr || is_branch(f[0]) || is_branch(f[1]))
        return NULL;
    tr->code[0] = f[0];
    tr->code[1] = f[1];
    tr->code[2] = 0x08000000 | (((addr + 8) >> 2) & 0x03FFFFFF);   /* j addr+8 */
    tr->code[3] = 0;                                                /* nop      */
    f[0] = 0x08000000 | (((u32)repl >> 2) & 0x03FFFFFF);           /* j repl   */
    f[1] = 0;
    sceKernelDcacheWritebackAll();
    sceKernelIcacheInvalidateAll();
    return tr->code;
}

/* Desfaz o hijack: devolve as duas instrucoes originais. */
static void unhijack(u32 addr, const trampoline *tr)
{
    u32 *f = (u32 *)addr;
    unsigned int intr = sceKernelCpuSuspendIntr();
    f[0] = tr->code[0];
    f[1] = tr->code[1];
    sceKernelCpuResumeIntr(intr);
    sceKernelDcacheWritebackAll();
    sceKernelIcacheInvalidateAll();
}

static int (*o_usb_start)(const char *, int, void *);
static u32 g_usb_start_addr;            /* sceUsbStart desviado (0 = nao) */

static void self_usb_shutdown(void)
{
    g_self_usb = 1;
    usb_shutdown();
    g_self_usb = 0;
}

static int h_usb_start(const char *name, int size, void *args)
{
    if (!g_self_usb && usb_active() && name && strcmp(name, PCAST_DRIVER_NAME) != 0) {
        int k1 = pspSdkSetK1(0);       /* pode vir de uma syscall de usuario */
        g_streaming = 0;
        g_usb_yield = 1;
        g_usb_quiet_since = sceKernelGetSystemTimeLow();
        self_usb_shutdown();
        logf_("USB cedido para outro driver", 0, 0);
        pspSdkSetK1(k1);
    }
    return o_usb_start(name, size, args);
}

static void install_usb_hooks(void)
{
    u32 f = sctrlHENFindFunction("sceUSB_Driver", "sceUsb", 0xAE5DE6AF);   /* sceUsbStart */
    o_usb_start = hijack(f, h_usb_start, &tr_usb_start);
    if (o_usb_start) {
        g_usb_start_addr = f;
        g_hooks++;
    }
    else
        logf_("sceUsbStart nao desviado", f, f ? *(u32 *)f : 0);
}

/* SELECT + L + R segurados por 1 s nos botoes FISICOS. Chamado pelos hooks de leitura. */
static void check_combo(unsigned int phys)
{
    static unsigned int since;
    static int fired;
    const unsigned int combo = PSP_CTRL_SELECT | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER;
    unsigned int now = sceKernelGetSystemTimeLow();
    if ((phys & combo) != combo) {
        since = 0;
        fired = 0;
        return;
    }
    if (!since)
        since = now | 1;
    else if (!fired && now - since > 1000000) {
        fired = 1;
        g_combo_toggle = 1;
    }
}

/* Chamado pelo laco de video: combo, cessao e religacao do nosso USB. */
static void usb_maintain(void)
{
    static int last_rc = 1;
    unsigned int now = sceKernelGetSystemTimeLow();

    if (g_combo_toggle) {
        g_combo_toggle = 0;
        g_usb_manual_off = !g_usb_manual_off;
        logf_("combo SELECT+L+R: USB do plugin desligado?", g_usb_manual_off, 0);
        if (g_usb_manual_off) {
            g_streaming = 0;
            self_usb_shutdown();
        }
        g_usb_retry_at = now;
    }
    if (usb_active() || g_usb_manual_off)
        return;
    if (g_usb_yield) {
        /* Espera o outro driver terminar: 2 s seguidos sem ninguem ativado. */
        if (sceUsbGetState() & PSP_USB_ACTIVATED) {
            g_usb_quiet_since = now;
            return;
        }
        if (now - g_usb_quiet_since < 2000000)
            return;
        g_usb_yield = 0;
        logf_("USB livre de novo; religando", 0, 0);
    }
    if ((int)(now - g_usb_retry_at) < 0)
        return;
    g_self_usb = 1;
    int rc = usb_init();
    if (rc < 0) {
        usb_shutdown();                 /* desfaz o que subiu pela metade */
        g_usb_retry_at = now + 2000000;
    }
    g_self_usb = 0;
    if (rc != last_rc)                  /* so mudancas, para nao encher o log */
        logf_("usb_init / codigo", rc, usb_last_error());
    last_rc = rc;
}

/* ------------------------------------------------------------------ */
/* PC -> PSP                                                           */
/* ------------------------------------------------------------------ */

static void on_packet(const pcast_hdr *h, const unsigned char *body)
{
    switch (h->type) {
    case PCAST_PKT_HELLO:
        /* Versao diferente: responde (o ACK leva a versao do plugin, e o PC
         * avisa para atualizar) mas nao transmite -- as structs podem ter
         * mudado e o PC leria lixo. */
        if (h->arg != PCAST_VERSION) {
            static unsigned int last_bad;
            if (h->arg != last_bad)     /* uma linha por versao, nao uma por HELLO */
                logf_("HELLO de outra versao (PC / plugin)", h->arg, PCAST_VERSION);
            last_bad = h->arg;
            g_streaming = 0;
            g_need_ack = 1;
            break;
        }
        if (h->len >= sizeof(pcast_config)) {
            const pcast_config *c = (const pcast_config *)body;
            g_fps = c->fps ? c->fps : 30;
            g_audio_on = (c->flags & PCAST_CFG_AUDIO) != 0;
            g_full_color = (c->flags & PCAST_CFG_FULLCOLOR) != 0;
            g_interlace = (c->flags & PCAST_CFG_INTERLACE) != 0;
            g_noflip = (c->flags & PCAST_CFG_NOFLIP) != 0;
            g_force_convert = (c->flags & PCAST_CFG_CONVERT) != 0;
            g_pipe_fields = (c->flags & PCAST_CFG_FIELDS) != 0;
            g_screen_off_req = (c->flags & PCAST_CFG_SCREEN_OFF) != 0;
        }
        g_need_ack = 1;
        g_streaming = 1;
        g_method_reset = 1;             /* jogo/PC novo: mede de novo */
        g_auto32_blocked = 0;
        g_auto32 = 0;                   /* nao herdar o "jogo lento" da conexao anterior */
        break;
    case PCAST_PKT_BYE:
        g_streaming = 0;
        break;
    case PCAST_PKT_INPUT:
        if (h->len >= sizeof(pcast_input))
            remote_set((const pcast_input *)body);
        break;
    }
}

static int rx_thread(SceSize args, void *argp)
{
    /* Mensagens do PC sao pequenas e cada escrita termina num pacote curto,
     * entao cada recv traz mensagens inteiras. */
    static unsigned char buf[512] __attribute__((aligned(4)));
    (void)args; (void)argp;
    while (g_running) {
        int n = usb_recv(buf, sizeof(buf), 500000);
        if (n < 0) {
            g_streaming = 0;
            sceKernelDelayThread(100000);
            continue;
        }
        int off = 0;
        while (off + (int)sizeof(pcast_hdr) <= n) {
            pcast_hdr h;
            memcpy(&h, buf + off, sizeof(h));
            /* Conta sem sinal: um len >= 2^31 virava negativo e levava a leitura
             * para fora do buffer. len multiplo de 4 mantem o corpo alinhado
             * (leitura desalinhada e excecao no MIPS). */
            if (h.magic != PCAST_MAGIC || (h.len & 3) ||
                h.len > (unsigned int)(n - off - (int)sizeof(h)))
                break;
            on_packet(&h, buf + off + sizeof(h));
            off += sizeof(h) + h.len;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* PSP -> PC                                                           */
/* ------------------------------------------------------------------ */

static void send_ack(void)
{
    /* Bloco proprio: g_buf pode estar ocupado por um quadro. */
    static unsigned char blk[128] __attribute__((aligned(64)));
    pcast_hdr *h = (pcast_hdr *)blk;
    pcast_info *info = (pcast_info *)(blk + sizeof(*h));
    memset(blk, 0, sizeof(blk));
    h->magic = PCAST_MAGIC;
    h->type  = PCAST_PKT_HELLO_ACK;
    h->len   = sizeof(*info);
    h->arg   = PCAST_VERSION;
    info->buf_bytes    = g_buf_data;
    info->kfree_bytes  = g_kfree;
    info->usb_hi_speed = usb_hispeed();
    info->hooks        = g_hooks;
    memcpy(info->game, g_game, sizeof(info->game));
    if (usb_send(USB_EP_VIDEO, blk, sizeof(*h) + sizeof(*info), 500000) > 0)
        g_need_ack = 0;
}

/* ------------------------------------------------------------------ */
/* Entrelacado em paralelo (60 fps)                                    */
/* ------------------------------------------------------------------ */

/*
 * 60 fps: enquanto uma thread manda um quadro pelo USB, o laco de video ja le
 * e converte o proximo no outro buffer. Quadros inteiros de 16 bits (261 KB,
 * ~15 ms no USB) cabem em 60 fps; com --interlace vai meio quadro (metade do
 * USB, mas o PC tem de desentrelacar). Se o USB nao acompanhar, quadros sao
 * pulados -- a imagem nunca mistura quadros.
 */
#define PIPE_PIX   (PCAST_SCREEN_H * PCAST_SCREEN_W * 2)
#define PIPE_SLOT  ((PCAST_BLOCK_HDR + PIPE_PIX + 32 + 63) & ~63)

/*
 * Dois buffers, "o mais novo vence": um quadro pronto que ainda nao comecou a
 * sair e substituido por um mais novo. Com fila (o novo era descartado se nao
 * houvesse buffer livre), o PC recebia quadros 1-2 quadros atrasados quando o
 * USB ficava um pouco abaixo de 60 fps -- e os comandos pareciam atrasados.
 */
enum { SLOT_FREE, SLOT_WRITING, SLOT_READY, SLOT_SENDING };
static volatile int g_slot[2];
static SceUID g_pipe_ev = -1;           /* sinalizado quando um buffer fica pronto */
static volatile int g_pipe_hold;        /* handshake usando o endpoint: nao enviar */
static int g_pipe_ok;
static int g_pipe_len[2];
static volatile unsigned int g_pipe_send_us;

static int pipe_thread(SceSize args, void *argp)
{
    int fails = 0;
    (void)args; (void)argp;
    while (g_running) {
        SceUInt to = 100000;
        sceKernelWaitSema(g_pipe_ev, 1, &to);
        for (;;) {
            int i, s = -1;
            if (g_pipe_hold)
                break;
            unsigned int intr = sceKernelCpuSuspendIntr();
            for (i = 0; i < 2; i++)
                if (g_slot[i] == SLOT_READY) { s = i; g_slot[i] = SLOT_SENDING; break; }
            sceKernelCpuResumeIntr(intr);
            if (s < 0)
                break;

            unsigned int t = sceKernelGetSystemTimeLow();
            g_dbg.stage = PCAST_STAGE_SEND;
            int rc = usb_send(USB_EP_VIDEO, g_buf + s * PIPE_SLOT, g_pipe_len[s], 1000000);
            g_pipe_send_us = sceKernelGetSystemTimeLow() - t;
            g_dbg.last_rc = rc;
            if (rc > 0) {
                g_dbg.frames++;
                fails = 0;
            } else if (++fails >= 3) {  /* PC parou de ler */
                g_streaming = 0;
                fails = 0;
            }
            g_slot[s] = SLOT_FREE;
        }
    }
    return 0;
}

static void pipe_init(void)
{
    if (g_buf_data < 512 * 272 * 4)
        return;                         /* sem espaco para dois quadros */
    g_pipe_ev = sceKernelCreateSema("pcast_pev", 0, 0, 1, NULL);
    /* So espera o USB: prioridade alta nao tira CPU do jogo (ver usbdrv.c). */
    if (g_pipe_ev >= 0 && start_thread("pcast_send", pipe_thread, 0x18, 0x1000, 0) >= 0)
        g_pipe_ok = 1;
}

/* take=1: segura o envio e espera o quadro em curso sair (o handshake usa o
 * mesmo endpoint); take=0: libera. */
static void pipe_drain(int take)
{
    int n;
    if (!take) {
        g_pipe_hold = 0;
        sceKernelSignalSema(g_pipe_ev, 1);
        return;
    }
    g_pipe_hold = 1;
    for (n = 0; n < 1000 && (g_slot[0] == SLOT_SENDING || g_slot[1] == SLOT_SENDING); n++)
        sceKernelDelayThread(1000);
}

/*
 * O laco de video vai mandar pelo caminho sequencial (mesmo endpoint 0x81 e
 * mesmo pedido USB da pcast_send). Acontece quando o modo muda no meio da
 * transmissao -- 32 bits automatico ligou, o jogo trocou 8888 por 565, o 60
 * fps desligou. Descarta o quadro pronto que ainda nao saiu e espera o que
 * esta saindo; sem isto as duas threads usavam o mesmo pedido ao mesmo tempo.
 * Retorna 0 se o envio em curso nao terminou (pula este quadro).
 */
static int pipe_idle(void)
{
    int k, n;
    if (!g_pipe_ok)
        return 1;
    unsigned int intr = sceKernelCpuSuspendIntr();
    for (k = 0; k < 2; k++)
        if (g_slot[k] == SLOT_READY) g_slot[k] = SLOT_FREE;
    sceKernelCpuResumeIntr(intr);
    for (n = 0; n < 1100 && (g_slot[0] == SLOT_SENDING || g_slot[1] == SLOT_SENDING); n++)
        sceKernelDelayThread(1000);
    return g_slot[0] != SLOT_SENDING && g_slot[1] != SLOT_SENDING;
}

/*
 * Endereco com cache da mesma memoria (tira o bit 0x40000000 de "sem cache").
 * Antes de ler pelo cache, writeback+invalidate das linhas: a GPU escreve na
 * VRAM por fora do cache, e o writeback preserva o que o proprio jogo tenha
 * escrito pela CPU.
 */
static const unsigned char *cached_rows(const unsigned char *p, int bytes)
{
    const unsigned char *c = (const unsigned char *)((unsigned int)p & ~0x40000000u);
    sceKernelDcacheWritebackInvalidateRange((void *)c, bytes);
    return c;
}

/*
 * Rasgo: o buffer copiado e o que o jogo acabou de exibir (flip), e ele so
 * volta a ser desenhado depois do proximo flip -- com dois buffers, o jogo
 * passa a limpar e redesenhar exatamente este. Se houve flip durante a
 * leitura, o fim do quadro pode ter vindo do desenho novo (faixas pretas com
 * borda em degrau, vistas no XMB com animacao). Acontece quando a leitura
 * comeca tarde (o flip foi durante o envio anterior) ou demora mais que um
 * quadro. O quadro e descartado e o laco pega o flip seguinte, que e recente.
 * Sem flips (captura pelo vblank) nao ha como saber: nao descarta.
 */
/*
 * Pega o flip mais recente imediatamente antes de ler. A thread do plugin tem
 * prioridade baixa: num jogo que ocupa a CPU (Gran Turismo) ela pode demorar
 * para rodar depois de anotar o buffer, e o jogo ja trocou de novo -- o
 * anotado esta sendo redesenhado, e o novo e um quadro completo. Com isto o
 * descarte do torn() so pega flip DURANTE a leitura (0,7 ms num quadro de
 * 16 bits), e nao a espera ate a thread rodar. Formato ou largura diferente:
 * fica o anotado (o resto do laco ja foi calculado para ele).
 */
/* Prioridade alta so durante a copia pela DMA (ver o laco de video). */
#define CAPTURE_PRIO 0x18
static int prio_up(void)
{
    int old = sceKernelGetThreadCurrentPriority();
    if (old > CAPTURE_PRIO)
        sceKernelChangeThreadPriority(0, CAPTURE_PRIO);
    return old;
}

static void prio_down(int old)
{
    if (old > CAPTURE_PRIO)
        sceKernelChangeThreadPriority(0, old);
}

static void refresh_flip(int flip_mode, void **top, int bw, int fmt, unsigned int *seq)
{
    if (!flip_mode)
        return;
    unsigned int intr = sceKernelCpuSuspendIntr();
    if (f_seq != *seq && f_top && f_bw == bw && f_fmt == fmt) {
        *top = (void *)f_top;
        *seq = f_seq;
    }
    sceKernelCpuResumeIntr(intr);
}

/* So e rasgo se o jogo trocou PARA OUTRO buffer: um sceDisplaySetFrameBuf
 * com o mesmo buffer (alguns jogos repetem a chamada) nao redesenha o que
 * esta sendo lido. Dois flips (outro e volta) durante uma leitura de no
 * maximo ~16 ms nao acontecem a 60 fps. */
static int torn(int flip_mode, unsigned int cap_seq, const void *cap_top)
{
    if (!flip_mode || f_seq == cap_seq || (const void *)f_top == cap_top)
        return 0;
    g_dbg.skips++;
    return 1;
}

static volatile unsigned int g_busy_extra;
static void busy_add(unsigned int us) { g_busy_extra += us; }

/* Copia, converte e entrega um quadro inteiro (ou meio quadro com --interlace)
 * para a thread de envio. 0 se os dois buffers estao ocupados. */
static int pipe_capture(void *top, int bw, int fmt, int convert, int par,
                        unsigned int frame_no, int flip_mode, unsigned int *cap_seq)
{
    int bpp = (fmt == PCAST_FMT_8888) ? 4 : 2;
    int line = bw * bpp;
    int fields = g_field_on && g_pipe_fields;
    int rows = fields ? PCAST_SCREEN_H / 2 : PCAST_SCREEN_H;
    int first = fields ? par : 0, step = fields ? 2 : 1;
    int k;

    /* Buffer livre; senao o que esta pronto e ainda nao saiu (o novo vence).
     * Se os dois estao ocupados (um saindo, o outro sendo escrito), pula. */
    int slot = -1;
    unsigned int intr = sceKernelCpuSuspendIntr();
    for (k = 0; k < 2 && slot < 0; k++)
        if (g_slot[k] == SLOT_FREE) slot = k;
    for (k = 0; k < 2 && slot < 0; k++)
        if (g_slot[k] == SLOT_READY) slot = k;
    if (slot >= 0)
        g_slot[slot] = SLOT_WRITING;
    sceKernelCpuResumeIntr(intr);
    if (slot < 0)
        return 0;
    unsigned char *out = g_buf + slot * PIPE_SLOT;
    refresh_flip(flip_mode, &top, bw, fmt, cap_seq);
    unsigned int pix = rows * PCAST_SCREEN_W * 2;

    /* Le a VRAM pelo cache, linha a linha, cortando em 480 e convertendo 8888
     * direto para o buffer de saida: sem DMA e sem area intermediaria (foi o
     * metodo mais rapido nos testes, e e o que deixa caber dois quadros). */
    unsigned int t0 = sceKernelGetSystemTimeLow();
    g_dbg.stage = PCAST_STAGE_CONV;
    if (convert)
        g_dbg.method = PCAST_METHOD_DIRECT;   /* em paralelo a leitura e sempre pelo cache */
    for (k = 0; k < rows; k++) {
        const unsigned char *i = cached_rows((unsigned char *)top + (first + k * step) * line,
                                             PCAST_SCREEN_W * bpp);
        unsigned char *o = out + PCAST_BLOCK_HDR + k * PCAST_SCREEN_W * 2;
        if (convert) {
            if (g_conv == PCAST_CONV_VFPU)
                conv_8888_to_565_vfpu((const unsigned *)i, (unsigned short *)o, PCAST_SCREEN_W);
            else
                conv_8888_to_565_c((const unsigned *)i, (unsigned short *)o, PCAST_SCREEN_W);
        } else {
            memcpy(o, i, PCAST_SCREEN_W * 2);
        }
    }
    unsigned int t1 = sceKernelGetSystemTimeLow();
    busy_add(t1 - t0);
    if (torn(flip_mode, *cap_seq, top)) {   /* o jogo ja redesenhava este buffer: descarta */
        g_slot[slot] = SLOT_FREE;
        return 0;
    }

    pcast_hdr *h = (pcast_hdr *)out;
    pcast_frame *f = (pcast_frame *)(out + sizeof(*h));
    memset(out, 0, PCAST_BLOCK_HDR);
    memset(out + PCAST_BLOCK_HDR + pix, 0, 32);   /* enchimento: 64 + pix e multiplo de 64 */
    h->magic = PCAST_MAGIC;
    h->type  = PCAST_PKT_FRAME;
    h->flags = fields ? PCAST_FRAME_FIELD : 0;
    h->len   = PCAST_BLOCK_HDR - sizeof(*h) + pix + 32;
    f->frame_no = frame_no;
    f->y0       = first;
    f->rows     = rows;
    f->stride   = PCAST_SCREEN_W;
    f->fmt      = convert ? PCAST_FMT_565 : fmt;
    f->conv     = convert ? g_conv : PCAST_CONV_NONE;
    f->copy_us  = 0;
    f->send_us  = g_pipe_send_us;
    f->dma_fail = 0;
    f->conv_us  = t1 - t0;
    g_pipe_len[slot] = PCAST_BLOCK_HDR + pix + 32;

    intr = sceKernelCpuSuspendIntr();
    if (g_slot[slot ^ 1] == SLOT_READY)  /* um mais antigo esperando: descarta */
        g_slot[slot ^ 1] = SLOT_FREE;
    g_slot[slot] = SLOT_READY;
    sceKernelCpuResumeIntr(intr);
    sceKernelSignalSema(g_pipe_ev, 1);
    return 1;
}

/*
 * Com o PC conectado: o PSP nao dorme por inatividade, e (se pedido) a luz da
 * tela fica apagada -- a imagem esta no PC, e o E-1000 nao carrega pelo USB.
 * Tirar o cabo, fechar o programa do PC ou entrar no Modo USB reacende.
 */
static void screen_maintain(void)
{
    static int is_off, saved = -1;
    static unsigned int last_tick;
    int want_off = g_streaming && g_screen_off_req && usb_ready();
    unsigned int now = sceKernelGetSystemTimeLow();

    if (want_off && !is_off) {
        int level = 0, unk = 0;
        sceDisplayGetBrightness(&level, &unk);
        saved = level > 0 ? level : 60;
        sceDisplaySetBrightness(0, 0);
        is_off = 1;
        logf_("tela do PSP apagada (brilho guardado)", saved, 0);
    } else if (!want_off && is_off) {
        sceDisplaySetBrightness(saved, 0);
        is_off = 0;
        logf_("tela do PSP reacesa", saved, 0);
    }
    if (g_streaming && now - last_tick > 5000000) {
        scePowerTick(PSP_POWER_TICK_SUSPEND);
        last_tick = now;
    }
}

static int video_loop(void)
{
    unsigned int frame_no = 0, send_us = 0, dma_fail = 0, last_flip = 0;
    unsigned int due = sceKernelGetSystemTimeLow();   /* proxima captura na agenda */
    unsigned int m_us[2] = { 0, 0 }, m_n[2] = { 0, 0 };   /* [0] DMA, [1] direto */
    unsigned int busy_acc = 0, busy_t0 = sceKernelGetSystemTimeLow(), flips_t0 = 0, sent_t0 = 0;
    int fails = 0;

    while (g_running) {
        screen_maintain();
        if (g_combo_toggle)
            usb_maintain();
        if (!usb_ready()) {
            g_streaming = 0;
            usb_maintain();
            sceKernelDelayThread(100000);
            continue;
        }
        g_dbg.loops++;
        g_dbg.stage = PCAST_STAGE_TOP;
        if (sceKernelGetSystemTimeLow() - busy_t0 >= 1000000) {
            g_dbg.busy_us = busy_acc + g_busy_extra;
            busy_acc = 0;
            g_busy_extra = 0;
            busy_t0 = sceKernelGetSystemTimeLow();
            /* fps do jogo pelos flips; com folga (22/24) para nao ficar alternando */
            unsigned int game_fps = g_dbg.flips - flips_t0;
            unsigned int sent_fps = g_dbg.frames - sent_t0;
            flips_t0 = g_dbg.flips;
            sent_t0 = g_dbg.frames;
            /* --fps 60: entrelacado so com o jogo acima de ~45 fps. Em jogos a
             * 30, menus e carregamentos ele so custava (e o meio quadro tem
             * metade da resolucao), entao volta ao quadro inteiro. */
            if (!g_interlace || !g_pipe_ok || !g_dbg.flip_mode)
                g_field_on = 0;
            else if (game_fps >= 45)
                g_field_on = 1;
            else if (game_fps <= 38)
                g_field_on = 0;
            g_dbg.field_on = g_field_on;
            /* 32 bits so enquanto acompanha o jogo: em jogos que ocupam a
             * memoria (FF Type-0) ate a DMA do USB fica lenta (57 ms por
             * quadro de 557 KB) e 32 bits perdia quadros. Desiste ate a
             * proxima conexao. */
            if (g_auto32 && game_fps >= 10 && sent_fps * 10 < game_fps * 9) {
                g_auto32_blocked = 1;
                logf_("32 bits nao acompanhou o jogo (enviados / jogo)", sent_fps, game_fps);
            }
            if (g_force_convert || g_field_on || !g_dbg.flip_mode || g_auto32_blocked)
                g_auto32 = 0;
            else if (game_fps > 0 && game_fps <= 22)
                g_auto32 = 1;
            else if (game_fps >= 24)
                g_auto32 = 0;
            /* Com o 60 fps ativo o quadro sai pelo modo paralelo, que so tem
             * buffers de 16 bits: o --full-color fica sem efeito ate ele desligar. */
            g_dbg.color = (g_full_color && !g_field_on) ? PCAST_COLOR_FORCE32
                        : (g_auto32 ? PCAST_COLOR_AUTO32 : PCAST_COLOR_CONVERT);
        }
        if (g_need_ack) {
            if (g_pipe_ok)
                pipe_drain(1);          /* o envio do quadro usa o mesmo endpoint */
            send_ack();
            if (g_pipe_ok)
                pipe_drain(0);
        }
        if (!g_streaming) {
            sceKernelDelayThread(20000);
            continue;
        }

        if (g_exit_req) {
            g_exit_req = 0;
            logf_("PC pediu sair do jogo", 0, 0);
            sctrlKernelExitVSH(NULL);
        }

        /* Fonte do quadro: o ultimo flip do jogo (quadro inteiro), ou o
         * buffer exibido no vblank se o jogo nao chama sceDisplaySetFrameBuf.
         *
         * Ritmo por agenda: `due` anda um periodo a cada quadro capturado, e
         * vale o primeiro flip a partir de due - 4 ms. Medir "periodo desde a
         * ultima captura" perdia fps sempre que o jogo nao rodava a 60
         * cravados: a 55 fps (Gran Turismo) os flips vem a cada ~18 ms, o
         * segundo depois da captura chega aos ~36 ms e saiam 27-28 por
         * segundo. Pela agenda, um atraso e compensado pegando o flip
         * seguinte mais cedo: a media fica no fps pedido se o jogo passa dele.
         * Atraso de mais de um periodo (carregamento, sem flips) nao vira
         * rajada: a agenda recomeca de agora. */
        void *top;
        int bw, fmt;
        unsigned int now, period = 1000000 / (g_fps > 0 ? g_fps : 30);
        if ((int)(due - sceKernelGetSystemTimeLow()) > (int)(2 * period))
            due = sceKernelGetSystemTimeLow();    /* agenda velha (contador de 32 bits deu a volta) */
        g_dbg.flip_mode = o_setfb && !g_noflip && sceKernelGetSystemTimeLow() - f_last_us < 200000;
        if (g_dbg.flip_mode) {
            SceUInt to = 50000;
            g_dbg.stage = PCAST_STAGE_FLIP;
            if (sceKernelWaitSema(g_flip_sema, 1, &to) < 0 || f_seq == last_flip)
                continue;
            now = sceKernelGetSystemTimeLow();
            if ((int)(now + 4000 - due) < 0)
                continue;
            unsigned int intr = sceKernelCpuSuspendIntr();
            top = (void *)f_top;
            bw = f_bw;
            fmt = f_fmt;
            last_flip = f_seq;
            sceKernelCpuResumeIntr(intr);
        } else {
            g_dbg.stage = PCAST_STAGE_VBLANK;
            sceDisplayWaitVblankStart();
            now = sceKernelGetSystemTimeLow();
            if ((int)(now + 4000 - due) < 0)
                continue;
            if (sceDisplayGetFrameBuf(&top, &bw, &fmt, PSP_DISPLAY_SETBUF_IMMEDIATE) < 0)
                continue;
        }
        g_dbg.top = (unsigned int)top;
        g_dbg.bw = bw;
        g_dbg.fmt = fmt;
        if (!top || bw < PCAST_SCREEN_W || fmt < 0 || fmt > 3) {
            g_dbg.skips++;
            continue;
        }
        /* Agenda so anda com quadro capturado de fato (rasgado ou sem buffer: tenta o proximo flip). */
        unsigned int next_due = ((int)(now - due) > (int)period ? now : due) + period;

        int bpp = (fmt == PCAST_FMT_8888) ? 4 : 2;
        int line = bw * bpp;
        int convert = (fmt == PCAST_FMT_8888) && !g_full_color && !g_auto32;
        int rows_per = g_buf_data / line;
        if (rows_per > PCAST_SCREEN_H) rows_per = PCAST_SCREEN_H;
        if (rows_per < 1) continue;
        if (g_method_reset) {
            g_method_reset = 0;
            g_dbg.method = PCAST_METHOD_TESTING;
            g_dbg.field_method = PCAST_METHOD_TESTING;
            m_us[0] = m_us[1] = m_n[0] = m_n[1] = 0;
            fm_us[0] = fm_us[1] = fm_n[0] = fm_n[1] = 0;
        }
        /* Em paralelo (converte o proximo enquanto o anterior sai pelo USB):
         * no modo 60, e no modo 30 quando o quadro 8888 vai convertido -- e a
         * conversao que pesa em jogos que ocupam a CPU. 16 bits nativo segue
         * em sequencia pela DMA (nao gasta CPU), e 32 bits sem conversao nao
         * cabe em dois buffers. */
        if (g_pipe_ok && (g_field_on || convert)) {
            if (pipe_capture(top, bw, fmt, fmt == PCAST_FMT_8888 /* buffers sao de 16 bits */, frame_no & 1, frame_no + 1,
                             g_dbg.flip_mode, &last_flip)) {
                frame_no++;
                due = next_due;
            }
            continue;
        }
        /* Daqui para baixo o envio e sequencial: o meio quadro so existe no
         * modo paralelo (sequencial custava demais). */
        if (!pipe_idle())
            continue;
        refresh_flip(g_dbg.flip_mode, &top, bw, fmt, &last_flip);

        frame_no++;
        int y0;
        for (y0 = 0; y0 < PCAST_SCREEN_H && g_streaming; y0 += rows_per) {
            int rows = PCAST_SCREEN_H - y0 < rows_per ? PCAST_SCREEN_H - y0 : rows_per;
            unsigned int bytes = rows * line;
            unsigned char *src = (unsigned char *)top + y0 * line;
            unsigned char *dst = g_buf + PCAST_BLOCK_HDR;

            unsigned int t0 = sceKernelGetSystemTimeLow();
            /* Quadro 8888 inteiro: escolhe entre DMA + conversao da RAM e
             * conversao lendo direto da VRAM (mede os dois nos 16 primeiros). */
            int direct = 0;
            if (convert && rows == PCAST_SCREEN_H && g_conv == PCAST_CONV_VFPU) {
                if (g_dbg.method == PCAST_METHOD_TESTING)
                    direct = frame_no & 1;
                else
                    direct = (g_dbg.method == PCAST_METHOD_DIRECT);
            }
            g_dbg.stage = PCAST_STAGE_DMA;
            int rasgado = 0;
            unsigned int t1;
            if (!direct) {   /* direto: sem copia, a conversao abaixo le a VRAM */
                /*
                 * Copia pela DMA em prioridade alta (como o envio USB): a DMA
                 * leva ~0,7 ms num quadro de 16 bits e a CPU so espera. Na
                 * prioridade baixa do plugin, a thread voltava a rodar varios
                 * ms depois do fim da copia (o jogo ocupa a CPU), e o flip que
                 * o jogo fazia nesse meio tempo -- com a copia ja pronta --
                 * descartava o quadro a toa (~10 por segundo no Gran Turismo).
                 * Em alta, o flip mais recente e pego logo antes e a conferencia
                 * do rasgo e feita logo depois da copia.
                 */
                int old_prio = prio_up();
                t0 = sceKernelGetSystemTimeLow();   /* tempo da copia, sem a espera para rodar */
                refresh_flip(g_dbg.flip_mode, &top, bw, fmt, &last_flip);
                src = (unsigned char *)top + y0 * line;
                sceKernelDcacheWritebackInvalidateRange(dst, bytes);
                if (sceDmacMemcpy(dst, src, bytes) < 0) {
                    /* DMA ocupada/recusada: copia pela CPU a partir da VRAM sem cache. */
                    memcpy(dst, (void *)((unsigned int)src | 0x40000000), bytes);
                    sceKernelDcacheWritebackRange(dst, bytes);
                    dma_fail++;
                }
                /* Pela DMA a VRAM ja foi lida toda aqui (a conversao abaixo e na RAM). */
                rasgado = torn(g_dbg.flip_mode, last_flip, top);
                t1 = sceKernelGetSystemTimeLow();   /* antes de baixar: depois o jogo toma a CPU */
                prio_down(old_prio);
            } else {
                t1 = sceKernelGetSystemTimeLow();
            }

            /* 8888 -> 565 no proprio buffer, linha a linha, cortando a
             * margem da VRAM (bw 512 -> 480): 557 KB viram 261 KB. */
            int out_stride = bw, out_fmt = fmt;
            unsigned int out_bytes = bytes;
            if (convert) {
                int r;
                for (r = 0; r < rows; r++) {
                    const unsigned *in = direct
                        ? (const unsigned *)cached_rows(src + r * line, PCAST_SCREEN_W * 4)
                        : (const unsigned *)(dst + r * line);
                    unsigned short *out = (unsigned short *)(dst + r * PCAST_SCREEN_W * 2);
                    if (g_conv == PCAST_CONV_VFPU)
                        conv_8888_to_565_vfpu(in, out, PCAST_SCREEN_W);
                    else
                        conv_8888_to_565_c(in, out, PCAST_SCREEN_W);
                }
                out_stride = PCAST_SCREEN_W;
                out_fmt = PCAST_FMT_565;
                out_bytes = rows * PCAST_SCREEN_W * 2;
            }
            unsigned int t2 = sceKernelGetSystemTimeLow();
            busy_acc += t2 - t0;
            if (g_dbg.method == PCAST_METHOD_TESTING && convert && rows == PCAST_SCREEN_H) {
                m_us[direct] += t2 - t0;
                if (++m_n[direct] >= 8 && m_n[!direct] >= 8) {
                    g_dbg.method = (m_us[1] < m_us[0]) ? PCAST_METHOD_DIRECT : PCAST_METHOD_DMA;
                    logf_("8888: metodo (1=DMA 2=direto) / us por 8 quadros DMA", g_dbg.method, m_us[0]);
                    logf_("8888: us por 8 quadros direto", m_us[1], 0);
                }
            }
            if (direct)                 /* direto: a VRAM foi lida durante a conversao */
                rasgado = torn(g_dbg.flip_mode, last_flip, top);
            if (rasgado)
                break;                  /* nao envia; o laco pega o proximo flip */
            due = next_due;

            pcast_hdr *h = (pcast_hdr *)g_buf;
            pcast_frame *f = (pcast_frame *)(g_buf + sizeof(*h));
            memset(g_buf, 0, PCAST_BLOCK_HDR);
            h->magic = PCAST_MAGIC;
            h->type  = PCAST_PKT_FRAME;
            h->len   = PCAST_BLOCK_HDR - sizeof(*h) + out_bytes;
            h->arg   = 0;
            h->flags = 0;
            f->frame_no = frame_no;
            f->y0       = y0;
            f->rows     = rows;
            f->stride   = out_stride;
            f->fmt      = out_fmt;
            f->conv     = convert ? g_conv : PCAST_CONV_NONE;
            f->copy_us  = t1 - t0;
            f->send_us  = send_us;
            f->dma_fail = dma_fail;
            f->conv_us  = t2 - t1;

            /* Uma mensagem de tamanho multiplo de 64 nao termina em pacote
             * curto e o PC nao saberia onde ela acaba. Como bw*bpp e sempre
             * multiplo de 64, acrescenta 32 bytes de enchimento (o buffer tem
             * folga para isso; o PC calcula os pixels por rows*stride*bpp). */
            int total = PCAST_BLOCK_HDR + out_bytes;
            if ((total % 64) == 0) {
                memset(g_buf + total, 0, 32);
                h->len += 32;
                total += 32;
            }
            g_dbg.stage = PCAST_STAGE_SEND;
            int rc = usb_send(USB_EP_VIDEO, g_buf, total, 1000000);
            g_dbg.last_rc = rc;
            g_dbg.stage = PCAST_STAGE_SENT;
            if (rc > 0)
                g_dbg.frames++;
            if (rc <= 0) {
                if (++fails >= 3) {      /* PC parou de ler */
                    g_streaming = 0;
                    fails = 0;
                }
                break;
            }
            fails = 0;
            send_us = sceKernelGetSystemTimeLow() - t2;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */

static int alloc_buffer(void)
{
    /* Quadro inteiro de 32 bits, senao 16 bits, senao metades. */
    static const unsigned int sizes[] = { 512 * 272 * 4, 512 * 272 * 2, 512 * 136 * 2 };
    unsigned int i;
    g_kfree = sceKernelPartitionMaxFreeMemSize(1);
    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        unsigned int want = PCAST_BLOCK_HDR + sizes[i] + 64 + 64; /* +enchimento +alinhamento */
        SceUID id = sceKernelAllocPartitionMemory(1, "pcast_buf", PSP_SMEM_High, want, NULL);
        if (id >= 0) {
            unsigned int p = (unsigned int)sceKernelGetBlockHeadAddr(id);
            g_buf = (unsigned char *)((p + 63) & ~63u);
            g_buf_data = sizes[i];
            return 0;
        }
    }
    return -1;
}

/* Confere a VFPU contra a conversao em C (cai para C se discordar). */
static int vfpu_selftest(void)
{
    static unsigned src[64] __attribute__((aligned(64)));
    static unsigned short ref[64];
    unsigned x = 12345;
    int i;
    for (i = 0; i < 64; i++) {
        x = x * 1103515245u + 12345u;
        src[i] = x ^ (x << 7);
    }
    conv_8888_to_565_c(src, ref, 64);
    conv_8888_to_565_vfpu(src, (unsigned short *)src, 64);
    return memcmp(src, ref, sizeof(ref)) == 0;
}

static int main_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;

    char *init = sceKernelInitFileName();
    if (init) {
        strncpy(g_game, init, sizeof(g_game) - 1);
        if (strstr(init, "PSPMONITOR")) {      /* app que usa o USB no outro sentido */
            logf_("PSP Monitor aberto: plugin inativo", 0, 0);
            return 0;
        }
    }

    sceKernelDelayThread(2000000);   /* deixa o jogo terminar de subir */
    {
        /* O log so cresce (uma sessao por boot): acima de 64 KB recomeca. */
        SceIoStat st;
        if (sceIoGetstat(LOG_PATH, &st) >= 0 && st.st_size > LOG_MAX)
            sceIoRemove(LOG_PATH);
    }
    g_log_ready = 1;                 /* daqui em diante o log pode ir para o cartao */
    logf_("=== pspcast ===", PCAST_VERSION, 0);
    if (!o_vsh_read) {          /* sceVshBridge pode subir depois do plugin no XMB */
        hook_in("sceVshBridge_Driver", "sceVshBridge", 0xC6395C03, h_vsh_read, (void **)&o_vsh_read);
        sceKernelDcacheWritebackAll();
        sceKernelIcacheInvalidateAll();
    }
    logf_("hook do XMB (vshCtrlReadBufferPositive)", o_vsh_read ? 1 : 0, 0);
    g_conv = vfpu_selftest() ? PCAST_CONV_VFPU : PCAST_CONV_CPU;
    logf_("conversao 8888->565 (1=VFPU 2=CPU)", g_conv, 0);
    logf_("hooks (controle + som) / ring de som", g_hooks, g_ring ? AUDIO_RING : 0);

    if (alloc_buffer() < 0) {
        logf_("sem memoria de kernel; maior bloco livre", g_kfree, 0);
        return 0;
    }
    logf_("buffer", g_buf_data, g_kfree);

    /* usb_init fica a cargo de usb_maintain(), que tambem refaz depois do
     * Modo USB do XMB ou de uma falha. */

    start_thread("pcast_rx", rx_thread, 0x18, 0x1000, 0);
    pipe_init();
    logf_("entrelacado em paralelo", g_pipe_ok, 0);
    start_thread("pcast_audio", audio_thread, 0x12, 0x1000, 0);

    video_loop();
    return 0;
}

int module_start(SceSize args, void *argp)
{
    (void)args; (void)argp;
    /* Ja aqui, sincronamente: o jogo ainda nao comecou, entao os hooks veem
     * a reserva dos canais de audio (formato e tamanho de cada um). */
    audio_init();
    install_hooks();
    /* Prioridade abaixo da thread principal dos jogos (0x20): o agendador do
     * PSP nao reveza threads de mesma prioridade, e converter um quadro a 0x20
     * travava o jogo ate terminar. Abaixo dele, o plugin roda quando o jogo
     * espera vsync/GPU -- sobra quase um quadro inteiro de folga, porque o
     * buffer exibido so e reescrito depois do proximo flip. */
    start_thread("pcast_main", main_thread, 0x30, 0x2000, PSP_THREAD_ATTR_VFPU);
    return 0;
}

/*
 * Quase nunca roda (sair do jogo reinicia o kernel), mas se o modulo for
 * descarregado os hooks nao podem ficar apontando para memoria liberada:
 * para as threads, devolve a tabela de syscalls e o sceUsbStart original.
 */
int module_stop(SceSize args, void *argp)
{
    int i;
    (void)args; (void)argp;
    g_running = 0;
    g_streaming = 0;
    for (i = 0; i < g_thread_n; i++) {
        SceUInt to = 3000000;           /* main_thread pode estar no atraso de 2 s do boot */
        sceKernelWaitThreadEnd(g_threads[i], &to);
    }
    screen_maintain();                  /* reacende a tela se estava apagada */
    unhook_all();
    if (g_usb_start_addr)
        unhijack(g_usb_start_addr, &tr_usb_start);
    usb_shutdown();
    return 0;
}
