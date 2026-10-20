"""Diagnostico do PSP Cast: abre o USB, faz o handshake e mostra o que chega por alguns segundos."""
import sys
import time

import libusb_package
import usb.core
import usb.util

import pspcast as pc

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 6
fps = int(sys.argv[2]) if len(sys.argv) > 2 else 30
flags = (pc.CFG_INTERLACE if fps >= 60 else 0) | (pc.CFG_NOFLIP if 'noflip' in sys.argv else 0)
dev = libusb_package.find(idVendor=pc.VID, idProduct=pc.PID)
if dev is None:
    sys.exit("PSP nao encontrado (054C:01DC)")
try:
    dev.set_configuration()
except usb.core.USBError as e:
    print("set_configuration:", repr(e))
usb.util.claim_interface(dev, 0)
cfg = dev.get_active_configuration()
for ep in cfg[(0, 0)]:
    print(f"endpoint 0x{ep.bEndpointAddress:02X} maxpkt={ep.wMaxPacketSize}")

import threading


def status_reader():
    sbuf = usb.util.create_buffer(64 * 1024)
    while True:
        try:
            k = dev.read(pc.EP_AUDIO, sbuf, timeout=1000)
        except usb.core.USBTimeoutError:
            continue
        except Exception:
            return
        mm = memoryview(sbuf)[:k]
        off = 0
        while off + 16 <= k:
            magic, ptype, _, _, ln, _ = pc.HDR.unpack_from(mm, off)
            if magic != pc.MAGIC:
                break
            if ptype == pc.PKT_STATUS:
                d = dict(zip(pc.STATUS_KEYS, pc.STATUS.unpack_from(mm, off + 16)))
                print(f"        ESTADO: etapa={pc.STAGES.get(d['stage'], d['stage'])} voltas={d['loops']} flips={d['flips']} "
                      f"quadros={d['frames']} buf={d['top']:08X} bw={d['bw']} fmt={d['fmt']} "
                      f"{'flip' if d['flip_mode'] else 'vblank'} rc={d['last_rc']} pulados={d['skips']} "
                      f"cpu={d['busy_us']}us/s metodo={pc.METHODS.get(d['method'])}", flush=True)
            off += 16 + ln


threading.Thread(target=status_reader, daemon=True).start()
print("enviando HELLO...")
try:
    dev.write(pc.EP_OUT, pc.pkt(pc.PKT_HELLO, pc.CONFIG.pack(fps, flags, 0), pc.VERSION), timeout=1000)
    print("HELLO enviado")
except Exception as e:
    print("escrita falhou:", repr(e))

buf = usb.util.create_buffer(600 * 1024)  # pyusb so aceita array.array
t0 = time.monotonic()
frames = 0
nbytes = 0
while time.monotonic() - t0 < secs:
    try:
        n = dev.read(pc.EP_IN, buf, timeout=1000)
    except usb.core.USBTimeoutError:
        print(f"{time.monotonic()-t0:5.2f}s  (nada em 1 s)")
        continue
    except usb.core.USBError as e:
        print(f"{time.monotonic()-t0:5.2f}s  ERRO leitura: {e!r} errno={e.errno}")
        time.sleep(0.2)
        continue
    nbytes += n
    m = memoryview(buf)[:n]
    if n >= 16:
        magic, ptype, _, _, ln, arg = pc.HDR.unpack_from(m)
        if magic != pc.MAGIC:
            print(f"{time.monotonic()-t0:5.2f}s  {n} bytes sem magic")
        elif ptype == pc.PKT_FRAME:
            fno, y0, rows, stride, fmt, conv, cu, su, df, cv = pc.FRAME.unpack_from(m, 16)
            frames += 1
            if frames <= 3 or frames % 30 == 0:
                print(f"{time.monotonic()-t0:5.2f}s  FRAME #{fno} flags={m[5]} y0={y0} rows={rows} stride={stride} "
                      f"fmt={fmt} conv={conv} copia={cu}us conv={cv}us envio={su}us dma_falhou={df} ({n} bytes)")
        else:
            print(f"{time.monotonic()-t0:5.2f}s  tipo 0x{ptype:02X} len={ln} arg={arg} ({n} bytes)")
            if ptype == pc.PKT_HELLO_ACK:
                print("        info:", pc.INFO.unpack_from(m, 16))
    else:
        print(f"{time.monotonic()-t0:5.2f}s  {n} bytes")
dt = time.monotonic() - t0
print(f"\n{frames} quadros em {dt:.1f}s = {frames/dt:.1f} fps, {nbytes/dt/1024/1024:.2f} MB/s")
try:
    dev.write(pc.EP_OUT, pc.pkt(pc.PKT_BYE), timeout=500)
except Exception:
    pass
usb.util.release_interface(dev, 0)
usb.util.dispose_resources(dev)
