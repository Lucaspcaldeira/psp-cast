/*
 * usbdrv.c - Driver USB bulk (1 IN + 1 OUT) do plugin, em modo kernel.
 *
 * Mesma base do monusb.prx do PSP Monitor, ja testada no console:
 * descritores no layout de struct UsbData (como o usbhostfs do PSPLink) e
 * pedidos que NUNCA sao cancelados em timeout -- cancelar corria com a
 * conclusao atrasada e travava o canal.
 */
#include <pspkernel.h>
#include <pspusb.h>
#include <pspusbbus.h>
#include <string.h>

#include "pcast_protocol.h"
#include "usbdrv.h"

static const struct DeviceDescriptor devdesc = {
    18, 0x01, 0x0200, 0, 0, 0, 64, PCAST_USB_VID, PCAST_USB_PID, 0x0100, 0, 0, 0, 1
};
/* Mesmo arranjo do usbhostfs: 0x81 IN, 0x02 OUT, 0x83 IN. */
static const struct ConfigDescriptor confdesc = {
    9, 0x02, 9 + 9 + 3 * 7, 1, 1, 0, 0xC0, 0
};
static const struct InterfaceDescriptor interdesc = {
    9, 0x04, 0, 0, 3, 0xFF, 0x01, 0x01, 0
};
static const struct EndpointDescriptor endpdesc_hi[3] = {
    { 7, 0x05, PCAST_EP_IN,    0x02, 512, 0 },
    { 7, 0x05, PCAST_EP_OUT,   0x02, 512, 0 },
    { 7, 0x05, PCAST_EP_AUDIO, 0x02, 512, 0 },
};
static const struct EndpointDescriptor endpdesc_fs[3] = {
    { 7, 0x05, PCAST_EP_IN,    0x02, 64, 0 },
    { 7, 0x05, PCAST_EP_OUT,   0x02, 64, 0 },
    { 7, 0x05, PCAST_EP_AUDIO, 0x02, 64, 0 },
};

static struct StringDescriptor strdesc = {
    18, 0x03, { 'P','S','P',' ','C','a','s','t' }
};

static struct UsbData usbdata[2] __attribute__((aligned(64)));
static struct UsbEndpoint endp[4] = { { 0, 0, 0 }, { 1, 0, 0 }, { 2, 0, 0 }, { 3, 0, 0 } };
static struct UsbInterface intp = { 0xFFFFFFFF, 0, 1 };

#define EP_OUT (&endp[2])

static volatile int g_attached, g_hispeed;
static volatile unsigned int g_gen;   /* sobe a cada conexao com o PC (attach) */
static int g_registered, g_started, g_activated;
static int g_bus_ours;      /* fomos nos que ligamos o barramento (no XMB ele ja vem ligado) */
static int g_last_err;      /* codigo bruto do ultimo erro do init, para o log */

int usb_last_error(void)
{
    return g_last_err;
}

static int usb_request(int a, int b, struct DeviceRequest *r) { (void)a; (void)b; (void)r; return 0; }
static int usb_unknown(int a, int b, int c) { (void)a; (void)b; (void)c; return 0; }
static int usb_attach(int speed, void *a, void *b) { (void)a; (void)b; g_hispeed = (speed == 2); g_gen++; g_attached = 1; return 0; }
static int usb_detach(int a, int b, int c) { (void)a; (void)b; (void)c; g_attached = 0; return 0; }
static int start_func(int s, void *a) { (void)s; (void)a; return 0; }
static int stop_func(int s, void *a) { (void)s; (void)a; g_attached = 0; return 0; }

static struct UsbDriver g_driver = {
    PCAST_DRIVER_NAME, 4, endp, &intp,
    NULL, NULL, NULL, NULL, &strdesc,
    usb_request, usb_unknown, usb_attach, usb_detach,
    0, start_func, stop_func, NULL
};

static void build_one(struct UsbData *d, const struct EndpointDescriptor *ep)
{
    memset(d, 0, sizeof(*d));
    memcpy(d->devdesc, &devdesc, sizeof(devdesc));
    d->config.pconfdesc   = &d->confdesc;
    d->config.pinterfaces = &d->interfaces;
    d->config.pinterdesc  = &d->interdesc;
    d->config.pendp       = d->endp;
    memcpy(d->confdesc.desc, &confdesc, sizeof(confdesc));
    d->confdesc.pinterfaces     = &d->interfaces;
    d->interfaces.pinterdesc[0] = &d->interdesc;
    d->interfaces.intcount      = 1;
    memcpy(d->interdesc.desc, &interdesc, sizeof(interdesc));
    d->interdesc.pendp          = d->endp;
    memcpy(d->endp[0].desc, &ep[0], sizeof(ep[0]));
    memcpy(d->endp[1].desc, &ep[1], sizeof(ep[1]));
    memcpy(d->endp[2].desc, &ep[2], sizeof(ep[2]));
}

/* ------------------------------------------------------------------ */

/* Invariante: contador do semaforo == done; pending = esta na fila. */
typedef struct {
    SceUID sema;
    struct UsbdDeviceReq req;
    volatile int pending, done, result;
    unsigned int gen;        /* conexao em que o pedido foi feito */
    unsigned int start_us;   /* quando o pedido foi feito */
} xfer;

static xfer g_tx[2], g_rx;   /* g_tx[USB_EP_VIDEO] = 0x81, g_tx[USB_EP_AUDIO] = 0x83 */

static struct UsbEndpoint *ep_in(int ep)
{
    return ep == USB_EP_AUDIO ? &endp[3] : &endp[1];
}
static unsigned char g_rxbuf[512] __attribute__((aligned(64)));

/* 64 KB por pedido (o tamanho que o usbhostfs do PSPLink usa): menos pausas
 * entre pedidos, em que o USB fica parado esperando o proximo. */
#define TX_CHUNK (64 * 1024)

static int req_done(struct UsbdDeviceReq *req, int a, int b)
{
    xfer *x = (xfer *)req->arg;
    (void)a; (void)b;
    x->result  = (req->retcode == 0) ? req->recvsize : (req->retcode < 0 ? req->retcode : -req->retcode);
    x->pending = 0;
    x->done    = 1;
    sceKernelSignalSema(x->sema, 1);
    return 0;
}

static int wait_xfer(xfer *x, unsigned int timeout_us)
{
    SceUInt to = timeout_us;
    if (sceKernelWaitSema(x->sema, 1, &to) < 0)
        return 0;
    x->done = 0;
    return x->result;
}

static int start_xfer(xfer *x, struct UsbEndpoint *ep, void *buf, int len, int send)
{
    int rc;
    memset(&x->req, 0, sizeof(x->req));
    x->req.endp = ep;
    x->req.data = buf;
    x->req.size = len;
    x->req.func = (void *)req_done;
    x->req.arg  = x;
    x->result   = 0;
    x->gen      = g_gen;
    x->start_us = sceKernelGetSystemTimeLow();
    x->pending  = 1;
    rc = send ? sceUsbbdReqSend(&x->req) : sceUsbbdReqRecv(&x->req);
    if (rc < 0)
        x->pending = 0;
    return rc;
}

static void abort_xfer(xfer *x, struct UsbEndpoint *ep)
{
    if (x->pending) {
        SceUInt grace = 200000;
        sceUsbbdReqCancelAll(ep);
        sceKernelWaitSema(x->sema, 1, &grace);
    }
    while (x->done) {
        SceUInt zero = 0;
        x->done = 0;
        sceKernelWaitSema(x->sema, 1, &zero);
    }
    x->pending = 0;
}

/*
 * Pedido que nao vai mais terminar: feito numa conexao anterior (o cabo saiu
 * e voltou -- o controlador zerou o endpoint e o pedido nunca e concluido) ou,
 * para envio, parado ha mais de `max_age_us` (o PC parou de ler no meio de um
 * quadro). Sem isto o pedido ficava na fila para sempre e todo envio seguinte
 * esperava por ele: o canal de video parava (nem o ACK saia) enquanto o de som
 * seguia. Cancela com o abort_xfer, que espera a conclusao atrasada e esvazia
 * o semaforo -- a corrida que fez o driver nunca cancelar em timeout.
 * max_age_us 0: so a troca de conexao (recebimento parado e normal sem PC).
 */
static void drop_stale(xfer *x, struct UsbEndpoint *ep, unsigned int max_age_us)
{
    if (!x->pending)
        return;
    if (x->gen != g_gen ||
        (max_age_us && sceKernelGetSystemTimeLow() - x->start_us > max_age_us))
        abort_xfer(x, ep);
}

#define TX_STALE_US 3000000

int usb_ready(void)
{
    return g_activated && g_attached && (sceUsbGetState() & PSP_USB_CONNECTION_ESTABLISHED);
}

int usb_hispeed(void)
{
    return g_hispeed;
}

int usb_init(void)
{
    int rc;
    if (g_activated)
        return 0;
    if (!g_tx[0].sema) g_tx[0].sema = sceKernelCreateSema("pcast_txv", 0, 0, 1, NULL);
    if (!g_tx[1].sema) g_tx[1].sema = sceKernelCreateSema("pcast_txa", 0, 0, 1, NULL);
    if (!g_rx.sema) g_rx.sema = sceKernelCreateSema("pcast_rx", 0, 0, 1, NULL);
    if (g_tx[0].sema < 0 || g_tx[1].sema < 0 || g_rx.sema < 0)
        return -1;
    if (!g_registered) {
        build_one(&usbdata[0], endpdesc_hi);
        build_one(&usbdata[1], endpdesc_fs);
        g_driver.devp_hi  = usbdata[0].devdesc;
        g_driver.confp_hi = &usbdata[0].config;
        g_driver.devp     = usbdata[1].devdesc;
        g_driver.confp    = &usbdata[1].config;
        if ((g_last_err = sceUsbbdRegister(&g_driver)) < 0)
            return -2;
        g_registered = 1;
    }
    if (!g_started) {
        /* No XMB o sistema ja deixa o barramento ligado; "ja ligado" nao e
         * erro, seguimos e so o nosso driver precisa subir. */
        g_last_err = sceUsbStart(PSP_USBBUS_DRIVERNAME, 0, 0);
        g_bus_ours = (g_last_err >= 0);
        if ((rc = sceUsbStart(PCAST_DRIVER_NAME, 0, 0)) < 0) {
            g_last_err = rc;
            if (g_bus_ours)
                sceUsbStop(PSP_USBBUS_DRIVERNAME, 0, 0);
            g_bus_ours = 0;
            return -4;
        }
        g_started = 1;
    }
    rc = sceUsbActivate(PCAST_USB_PID);
    if (rc < 0) {
        g_last_err = rc;
        return -5;
    }
    g_activated = 1;
    return 0;
}

int usb_active(void)
{
    return g_activated || g_started || g_registered;
}

void usb_shutdown(void)
{
    if (g_activated) {
        /* Primeiro o flag: as outras threads param de abrir pedidos novos. */
        g_activated = 0;
        abort_xfer(&g_tx[0], ep_in(USB_EP_VIDEO));
        abort_xfer(&g_tx[1], ep_in(USB_EP_AUDIO));
        abort_xfer(&g_rx, EP_OUT);
        sceUsbDeactivate(PCAST_USB_PID);
    }
    if (g_started) {
        sceUsbStop(PCAST_DRIVER_NAME, 0, 0);
        if (g_bus_ours)
            sceUsbStop(PSP_USBBUS_DRIVERNAME, 0, 0);
        g_bus_ours = 0;
        g_started = 0;
    }
    if (g_registered) {
        sceUsbbdUnregister(&g_driver);
        g_registered = 0;
    }
    g_attached = 0;
}

static int usb_send_inner(int ep, void *buf, int len, unsigned int timeout_us)
{
    xfer *x = &g_tx[ep == USB_EP_AUDIO ? 1 : 0];
    int off, rc;

    if (len <= 0)
        return -1;
    if (!usb_ready())
        return -2;

    drop_stale(x, ep_in(ep), TX_STALE_US);
    /* Pedido antigo ainda na fila (timeout anterior): espera ele primeiro. */
    if (x->pending) {
        if (wait_xfer(x, timeout_us) == 0 && x->pending)
            return 0;
    } else if (x->done) {
        wait_xfer(x, 0);
    }

    sceKernelDcacheWritebackRange(buf, len);
    for (off = 0; off < len; off += TX_CHUNK) {
        int n = len - off < TX_CHUNK ? len - off : TX_CHUNK;
        if (start_xfer(x, ep_in(ep), (char *)buf + off, n, 1) < 0)
            return -3;
        rc = wait_xfer(x, timeout_us);
        if (rc <= 0)
            return rc;
    }
    return len;
}

/*
 * Durante o envio a thread sobe para prioridade alta. Enviar quase nao usa CPU
 * (pede o proximo pedaco e espera a DMA), mas entre um pedaco e outro a
 * thread precisa rodar: com a prioridade baixa do plugin, num jogo que ocupa a
 * CPU inteira (FF Type-0) o USB ficava parado esperando -- 70 ms por quadro em
 * vez de ~16. Fora do envio a thread volta ao nivel baixo (a conversao nao
 * pode passar na frente do jogo).
 */
#define USB_SEND_PRIO 0x18

int usb_send(int ep, void *buf, int len, unsigned int timeout_us)
{
    int old = sceKernelGetThreadCurrentPriority();
    int rc;
    if (old > USB_SEND_PRIO)
        sceKernelChangeThreadPriority(0, USB_SEND_PRIO);
    rc = usb_send_inner(ep, buf, len, timeout_us);
    if (old > USB_SEND_PRIO)
        sceKernelChangeThreadPriority(0, old);
    return rc;
}

int usb_recv(void *buf, int maxlen, unsigned int timeout_us)
{
    int rc;
    if (!usb_ready())
        return -2;
    drop_stale(&g_rx, EP_OUT, 0);
    if (!g_rx.pending && !g_rx.done) {
        sceKernelDcacheWritebackInvalidateRange(g_rxbuf, sizeof(g_rxbuf));
        if (start_xfer(&g_rx, EP_OUT, g_rxbuf, sizeof(g_rxbuf), 0) < 0)
            return -3;
    }
    rc = wait_xfer(&g_rx, timeout_us);
    if (rc > 0) {
        if (rc > maxlen) rc = maxlen;
        sceKernelDcacheInvalidateRange(g_rxbuf, sizeof(g_rxbuf));
        memcpy(buf, g_rxbuf, rc);
    }
    return rc;
}
