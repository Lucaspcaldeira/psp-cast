"""Gera assets/pspcast.ico e assets/pspcast.png (PSP estilizado com ondas de transmissao)."""
import os

from PIL import Image, ImageDraw

S = 1024   # desenha grande e reduz (bordas suaves)
img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)

# corpo do PSP
body = (40, 300, S - 40, 760)
d.rounded_rectangle(body, radius=230, fill=(28, 30, 38, 255), outline=(90, 96, 112, 255), width=14)
# tela
scr = (270, 370, S - 270, 690)
d.rounded_rectangle(scr, radius=22, fill=(30, 110, 200, 255))
d.rounded_rectangle((scr[0] + 18, scr[1] + 18, scr[2] - 18, scr[1] + 110), radius=14, fill=(80, 160, 235, 255))
# direcional e botoes
cx, cy = 155, 530
d.rectangle((cx - 22, cy - 70, cx + 22, cy + 70), fill=(150, 156, 170, 255))
d.rectangle((cx - 70, cy - 22, cx + 70, cy + 22), fill=(150, 156, 170, 255))
for dx, dy in ((0, -55), (55, 0), (0, 55), (-55, 0)):
    d.ellipse((S - 155 + dx - 24, cy + dy - 24, S - 155 + dx + 24, cy + dy + 24), fill=(150, 156, 170, 255))
# ondas de transmissao saindo da tela
ox, oy = S // 2, 530
for r, w in ((70, 26), (130, 24), (190, 22)):
    d.arc((ox - r, oy - r, ox + r, oy + r), start=-50, end=50, fill=(255, 255, 255, 255), width=w)
d.ellipse((ox - 30, oy - 30, ox + 30, oy + 30), fill=(255, 255, 255, 255))

out = os.path.join(os.path.dirname(__file__), "..", "assets")
os.makedirs(out, exist_ok=True)
img.resize((256, 256), Image.LANCZOS).save(os.path.join(out, "pspcast.png"))
img.save(os.path.join(out, "pspcast.ico"), sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
print("ok")
