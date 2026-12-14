/*
 * pcast_protocol.h - Protocolo USB do PSP Cast (PSP -> PC: imagem; PC -> PSP: controles).
 *
 * Compartilhado pelo plugin do PSP; o cliente do PC (pc/pspcast.py) replica
 * as constantes. Mudou aqui, mude la e suba PCAST_VERSION.
 *
 * Tudo little-endian. Cada mensagem PSP -> PC termina num pacote USB curto,
 * entao cada leitura do PC devolve uma mensagem. Mensagens com pixels comecam
 * com um bloco de cabecalho de 64 bytes (PCAST_BLOCK_HDR) para o envio sair
 * de um buffer alinhado sem copiar a imagem.
 */
#ifndef PCAST_PROTOCOL_H
#define PCAST_PROTOCOL_H

typedef unsigned char  pc_u8;
typedef unsigned short pc_u16;
typedef unsigned int   pc_u32;
typedef signed int     pc_s32;

#define PCAST_STATIC_ASSERT(cond, tag) typedef char pcast_assert_##tag[(cond) ? 1 : -1]

#define PCAST_USB_VID      0x054C
#define PCAST_USB_PID      0x01DC   /* PSP Monitor usa 0x01DB */
#define PCAST_DRIVER_NAME  "PSPCastDrv"

#define PCAST_EP_IN        0x81     /* PSP -> PC: imagem e handshake */
#define PCAST_EP_OUT       0x02     /* PC -> PSP                     */
#define PCAST_EP_AUDIO     0x83     /* PSP -> PC: som. Separado para um quadro de
                                       35 ms nao segurar o audio na fila */

#define PCAST_MAGIC        0x54534350u   /* "PCST" */
#define PCAST_VERSION      10

#define PCAST_SCREEN_W     480
#define PCAST_SCREEN_H     272
#define PCAST_BLOCK_HDR    64

typedef struct pcast_hdr {
    pc_u32 magic;
    pc_u8  type;
    pc_u8  flags;
    pc_u16 reserved;
    pc_u32 len;       /* bytes apos este header de 16 (inclui o resto do bloco de 64) */
    pc_u32 arg;
} pcast_hdr;
PCAST_STATIC_ASSERT(sizeof(pcast_hdr) == 16, hdr);

enum {
    PCAST_PKT_NOP       = 0x00,
    PCAST_PKT_HELLO     = 0x01,  /* PC->PSP: arg = versao, payload pcast_config. Liga o envio */
    PCAST_PKT_HELLO_ACK = 0x02,  /* PSP->PC: arg = versao, payload pcast_info               */
    PCAST_PKT_FRAME     = 0x10,  /* PSP->PC: pcast_frame (no bloco de 64) + pixels          */
    PCAST_PKT_AUDIO     = 0x20,  /* PSP->PC (0x83): pcast_audio + PCM S16LE + enchimento    */
    PCAST_PKT_INPUT     = 0x30,  /* PC->PSP: pcast_input                                    */
    PCAST_PKT_STATUS    = 0x50,  /* PSP->PC (0x83), 1/s: pcast_status (diagnostico)         */
    PCAST_PKT_BYE       = 0xFF   /* PC->PSP: para o envio                                   */
};

#define PCAST_CFG_AUDIO    0x01
#define PCAST_CFG_FULLCOLOR 0x02  /* nao converter 8888 -> 565 (dobra o tamanho do quadro) */
#define PCAST_CFG_INTERLACE 0x04  /* modo 60 fps (envio em paralelo; liga com jogo > ~45 fps) */
#define PCAST_CFG_NOFLIP    0x08  /* captura no vblank mesmo se o jogo avisa os flips      */
#define PCAST_CFG_CONVERT   0x10  /* 8888: sempre converter (desliga a escolha automatica) */
#define PCAST_CFG_FIELDS    0x20  /* modo 60: meio quadro (entrelacado) em vez de inteiro  */
#define PCAST_CFG_SCREEN_OFF 0x40 /* apagar a luz da tela do PSP enquanto o PC estiver ligado */

typedef struct pcast_config {
    pc_u8  fps;          /* 0 = 30. Limite; o USB pode entregar menos */
    pc_u8  flags;        /* PCAST_CFG_* */
    pc_u16 reserved;
} pcast_config;
PCAST_STATIC_ASSERT(sizeof(pcast_config) == 4, config);

typedef struct pcast_info {
    pc_u32 buf_bytes;    /* buffer de captura alocado            */
    pc_u32 kfree_bytes;  /* maior bloco livre do kernel no boot  */
    pc_u8  usb_hi_speed;
    pc_u8  hooks;        /* hooks instalados (controle + som)    */
    pc_u16 reserved;
    char   game[40];     /* sceKernelInitFileName(), truncado    */
} pcast_info;
PCAST_STATIC_ASSERT(sizeof(pcast_info) == 52, info);

/* Formatos = PSP_DISPLAY_PIXEL_FORMAT_* */
#define PCAST_FMT_565   0
#define PCAST_FMT_5551  1
#define PCAST_FMT_4444  2
#define PCAST_FMT_8888  3

/*
 * Um pedaco do quadro: linhas y0..y0+rows, cada uma com `stride` pixels
 * (so os 480 primeiros sao imagem). Se o buffer couber o quadro inteiro,
 * vai um pedaco so (y0 = 0, rows = 272).
 */
typedef struct pcast_frame {
    pc_u32 frame_no;
    pc_u16 y0, rows;
    pc_u16 stride;
    pc_u8  fmt;          /* formato ENVIADO (565 se o plugin converteu)     */
    pc_u8  conv;         /* PCAST_CONV_*                                    */
    pc_u32 copy_us;      /* tempo da copia VRAM -> buffer                   */
    pc_u32 send_us;      /* tempo do envio USB do quadro anterior           */
    pc_u32 dma_fail;     /* copias que cairam no memcpy                     */
    pc_u32 conv_us;      /* tempo da conversao 8888 -> 565                  */
} pcast_frame;
PCAST_STATIC_ASSERT(sizeof(pcast_frame) == 28, frame);

/* hdr.flags de um FRAME: as `rows` linhas sao y0, y0+2, y0+4... (meio quadro). */
#define PCAST_FRAME_FIELD 0x01

/* Conversao 8888 -> 565 no PSP: corta o quadro de 557 KB para 261 KB. */
#define PCAST_CONV_NONE 0
#define PCAST_CONV_VFPU 1   /* vt5650.q, < 1 ms                      */
#define PCAST_CONV_CPU  2   /* VFPU reprovou no autoteste; ~4-5 ms   */
PCAST_STATIC_ASSERT(sizeof(pcast_hdr) + sizeof(pcast_frame) <= PCAST_BLOCK_HDR, block);

/*
 * Som (endpoint 0x83). Cada envio e uma sequencia de registros, cada um com
 * tamanho multiplo de 64: pcast_hdr (type AUDIO, len = 16 + pcm + enchimento)
 * + pcast_audio + PCM. O envio termina com um pcast_hdr NOP de len 16 (32
 * bytes), que fecha a transferencia num pacote curto.
 *
 * stream: 0-7 = canais sceAudio, 8 = SRC, 9 = Output2. O PC mistura.
 */
#define PCAST_AUDIO_STREAM_SRC  8
#define PCAST_AUDIO_STREAM_OUT2 9

typedef struct pcast_audio {
    pc_u8  stream;
    pc_u8  channels;     /* 1 ou 2 */
    pc_u16 vol_l;        /* 0x8000 = 100% */
    pc_u16 vol_r;
    pc_u16 reserved;
    pc_u32 rate;         /* Hz */
    pc_u32 samples;      /* frames (par L/R = 1) */
} pcast_audio;
PCAST_STATIC_ASSERT(sizeof(pcast_audio) == 16, audio);

/* Estado do laco de video, mandado pela thread de som (que nao depende dele). */
typedef struct pcast_status {
    pc_u32 loops;        /* voltas do laco de video          */
    pc_u32 flips;        /* sceDisplaySetFrameBuf vistos      */
    pc_u32 frames;       /* quadros enviados                  */
    pc_u32 stage;        /* onde o laco esta (PCAST_STAGE_*)  */
    pc_u32 top;          /* ultimo buffer usado               */
    pc_u16 bw;
    pc_u8  fmt;
    pc_u8  flip_mode;    /* 1 = capturando pelos flips        */
    pc_s32 last_rc;      /* retorno do ultimo usb_send        */
    pc_u32 skips;        /* quadros pulados: formato invalido, ou o jogo redesenhava o buffer durante a leitura */
    pc_u32 busy_us;      /* CPU do laco de video no ultimo segundo (copia + conversao) */
    pc_u8  method;       /* PCAST_METHOD_*: como os quadros 8888 sao lidos             */
    pc_u8  color;        /* PCAST_COLOR_*: 8888 convertido ou mandado em 32 bits      */
    pc_u8  field_on;     /* --fps 60: entrelacado ativo agora (jogo acima de ~45 fps) */
    pc_u8  field_method; /* PCAST_METHOD_* da leitura do meio quadro                  */
} pcast_status;

PCAST_STATIC_ASSERT(sizeof(pcast_status) == 40, status);

/* Ler o quadro: copiar a VRAM por DMA e trabalhar na RAM, ou ler a VRAM direto
 * pelo cache da CPU (barramento proprio, sem disputar a RAM com o jogo). O
 * plugin mede os dois e fica com o mais rapido. */
#define PCAST_METHOD_TESTING 0
#define PCAST_METHOD_DMA     1
#define PCAST_METHOD_DIRECT  2

/*
 * Jogos 8888 lentos (ate ~22 fps) cabem no USB em 32 bits (~35 ms por quadro):
 * nao converter da cores exatas e tira o custo da conversao. Acima de ~24 fps
 * o plugin converte para 565 para chegar a 30.
 */
#define PCAST_COLOR_CONVERT  0
#define PCAST_COLOR_AUTO32   1   /* escolha automatica: jogo lento, vai em 32 bits */
#define PCAST_COLOR_FORCE32  2   /* --full-color                                    */
#define PCAST_STAGE_TOP    1
#define PCAST_STAGE_FLIP   2
#define PCAST_STAGE_VBLANK 3
#define PCAST_STAGE_DMA    4
#define PCAST_STAGE_CONV   5
#define PCAST_STAGE_SEND   6
#define PCAST_STAGE_SENT   7

typedef struct pcast_input {
    pc_u32 buttons;      /* mascara PSP_CTRL_* (sem HOME) */
    pc_u8  lx, ly;       /* 128 = centro */
    pc_u8  analog;       /* 1 = usar lx/ly no lugar do analogico fisico */
    pc_u8  cmd;          /* PCAST_CMD_* (o PC repete enquanto valer)     */
    pc_u32 seq;
} pcast_input;
PCAST_STATIC_ASSERT(sizeof(pcast_input) == 12, input);

/* O HOME do PSP e lido pelo kernel direto do hardware e nao da para injetar;
 * segurar o botao PS no PC manda este comando: sai do jogo para o XMB. */
#define PCAST_CMD_EXIT_GAME     1
#define PCAST_CMD_SCREEN_TOGGLE 2   /* F5 no PC: acende/apaga a tela do PSP */

#endif
