"""Generate original schematic illustrations. Requires librsvg only for regeneration."""
from pathlib import Path
import subprocess

HERE = Path(__file__).resolve().parent


def render(board, w, h, color, pins, ports):
    left, top = (320-w)//2, (380-h)//2
    shapes = ['''<svg xmlns="http://www.w3.org/2000/svg" width="480" height="570" viewBox="0 0 320 380">
    <defs>
    <linearGradient id="metal" x2="1" y2=".3"><stop stop-color="#829599"/><stop offset=".4" stop-color="#eef3ef"/><stop offset="1" stop-color="#92a4a8"/></linearGradient>
    <linearGradient id="glass" x2=".45" y2="1"><stop stop-color="#2b4642"/><stop offset="1" stop-color="#0c1615"/></linearGradient>
    </defs>''', f'<g transform="translate({left} {top})">']

    def rect(x,y,a,b,r,c,extra=""):
        shapes.append(f'<rect x="{x}" y="{y}" width="{a}" height="{b}" rx="{r}" fill="{c}" {extra}/>')
    def dot(x,y,r,c):
        shapes.append(f'<circle cx="{x}" cy="{y}" r="{r}" fill="{c}"/>')
    metal = 'url(#metal)'
    gold = '#e3b46c'
    ink = '#10191d'
    rect(0,5,w,h,14,'#071411')
    rect(0,0,w,h,14,color,'stroke="#77948c" stroke-width="1.5"')
    for x in [9,w-9]:
        for n in range(pins):
            y=15+n*(h-30)/(pins-1)
            dot(x,y,5.6,gold)
            dot(x,y,3,ink)
    if pins:
        for i in range(5):
            x=22+8*i
            shapes.append(f'<path d="M{x} 22v82l{w//4} 38v{h-180}" stroke="#c6f7df" opacity=".22" fill="none"/>')
        rect(24,22,w-48,h*.39,4,metal)
        rect(29,27,w-58,h*.39-10,3,"none",'stroke="#8d9a98"')
        shapes.append(f'<text x="{w/2}" y="{h*.25}" text-anchor="middle" fill="#435754" font-size="12" font-family="Helvetica" font-weight="bold">ESP32-C5</text>')
        rect(w/2-18,h*.58,36,36,4,ink)
        dot(w/2-11,h*.58+7,2,'#a4bdb4')
        for side in [23,w-35]:
            for n in range(4):
                rect(side,h*.55+n*10,12,5,1,metal)
                rect(side+3,h*.55+n*10,6,5,1,'#856141')
            rect(side-2,h-37,16,19,3,metal)
            dot(side+6,h-28,6,ink)
        dot(w-31,15,7,gold)
        dot(w-31,15,4,ink)
        dot(w-31,15,1.8,gold)
        if board.startswith("otm"):
            for i in range(5):
                rect(62+19*i,h-83,13,13,3,'#c7ef69')
            for x in [35,w-35]:
                dot(x,h-77,9,gold)
                dot(x,h-77,6,ink)
        if board.startswith("waveshare"):
            rect(w/2-7,h-51,14,12,3,'#d7e9ed')
            dot(w/2,h-45,4,'#86fae2')
    else:
        rect(4,4,w-8,h-8,43,ink)
        rect(12,12,w-24,h-24,36,'url(#glass)')
        rect(w,64,5,37,2,metal)
        shapes.append(f'<g transform="translate({w/2-58} {h/2-37})"><path d="M0 74L44 36Q52 29 62 29H81L103 0H119L94 35Q88 41 80 41H62Q55 41 50 46L17 74ZM26 74L54 50Q58 47 64 47H93L84 59H65L46 74Z" fill="#f3f6f1"/><path d="M69 23L81 6H96L84 23Z" fill="#c6ee68"/></g>')
    for x in ports:
        rect(x-22,h-15,44,21,5,metal)
        rect(x-19,h-5,38,10,5,ink)
        rect(x-13,h-1,26,2,1,'#bccacf')
    shapes.append('</g></svg>')
    svg = HERE / (board+'.svg')
    svg.write_text('\n'.join(shapes)+'\n')
    subprocess.run(['rsvg-convert','-o',str(svg.with_suffix('.png')),str(svg)],check=True)


render('xiao-esp32c5',146,182,'#135243',7,[73])
render('waveshare-c5-zero',142,214,'#244883',10,[71])
render('waveshare-c5-touch-lcd-169',244,284,'#374644',0,[122])
render('joyit-sbc-esp32c5',160,318,'#253139',18,[54,106])
render('otm-i5r-r1',218,304,'#154b44',14,[78,140])
