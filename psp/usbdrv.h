#ifndef PCAST_USBDRV_H
#define PCAST_USBDRV_H

int  usb_init(void);
void usb_shutdown(void);
int  usb_active(void);      /* registrado/ligado (mesmo sem PC)          */
int  usb_last_error(void);  /* codigo bruto do ultimo erro do usb_init   */
int  usb_ready(void);       /* ativado e com o PC conectado              */
int  usb_hispeed(void);

#define USB_EP_VIDEO 0   /* 0x81 */
#define USB_EP_AUDIO 1   /* 0x83 */

/*
 * Envia len bytes de buf (alinhado a 64, memoria de kernel) pelo endpoint IN
 * `ep`, em pedidos de ate 32 KB. Envios seguidos se juntam numa transferencia
 * so do lado do PC ate um pacote curto: quem chama garante que a mensagem
 * termine com tamanho NAO multiplo de 64. Retorna len, 0 em timeout (o pedido
 * fica na fila e a proxima chamada espera por ele antes) ou negativo em erro.
 * Uma thread por endpoint.
 */
int usb_send(int ep, void *buf, int len, unsigned int timeout_us);

/* Recebe ate 512 bytes de 0x02. Retorna bytes, 0 em timeout, negativo em erro. */
int usb_recv(void *buf, int maxlen, unsigned int timeout_us);

#endif
