"""Draws the disk image's background: background.png and background@2x.png.

    python3 tools/dmg/draw_background.py        (needs Pillow)

Pixel art on the CPC's 320 x 200 grid in its 27 hardware colours, shown at 2x
(640 x 400 points) and at 4x on a Retina screen. The icons stand at (85, 90)
and (235, 90) on this grid, which is where settings.py puts them. Their labels
are black or white with the user's theme, so the strips behind them are one
mid-tone both can be read on. Drawn by GPT Astra.
"""
from math import sqrt
from pathlib import Path

from PIL import Image, ImageDraw

K, N, B, U, C, L, W, G = ((0,0,0), (0,0,128), (0,0,255), (0,128,255),
                         (0,255,255), (128,255,255), (255,255,255), (128,128,128))
Y, O, R, F, P, V, M, H = ((255,255,0), (255,128,0), (255,0,0), (255,255,128),
                         (255,0,128), (128,0,255), (128,0,128), (255,0,255))
T, E, J, D, A = ((0,128,128), (0,128,0), (128,255,0), (128,0,0), (128,128,0))
# Seven ink rows in an 8x8 cell, with the low bit reserved for spacing.
glyphs = {
 'D':(0xf8,0xcc,0xc6,0xc6,0xc6,0xcc,0xf8),
 'R':(0xfc,0xc6,0xc6,0xfc,0xd8,0xcc,0xc6),
 'A':(0x38,0x6c,0xc6,0xc6,0xfe,0xc6,0xc6),
 'G':(0x7c,0xc6,0xc0,0xce,0xc6,0xc6,0x7c),
 'T':(0xfe,0x38,0x38,0x38,0x38,0x38,0x38),
 'O':(0x7c,0xc6,0xc6,0xc6,0xc6,0xc6,0x7c),
 'P':(0xfc,0xc6,0xc6,0xfc,0xc0,0xc0,0xc0),
 'L':(0xc0,0xc0,0xc0,0xc0,0xc0,0xc0,0xfe),
 'I':(0x7e,0x18,0x18,0x18,0x18,0x18,0x7e),
 'C':(0x7c,0xc6,0xc0,0xc0,0xc0,0xc6,0x7c),
 'N':(0xc6,0xe6,0xf6,0xde,0xce,0xc6,0xc6),
 'S':(0x7c,0xc6,0xc0,0x7c,0x06,0xc6,0x7c),
 ' ':(0,)*7,
}
message = 'DRAG TO APPLICATIONS'
def canvas(c):
    global im, draw, px
    im = Image.new("RGB",(320,200),c)
    draw = ImageDraw.Draw(im)
    px = im.load()

def box(x,y,r,b,c):
    draw.rectangle((x,y,r,b),fill=c)

def line(c,*pts):
    draw.line(pts,fill=c)

def poly(c,*pts):
    draw.polygon(pts,fill=c)

def dot(x,y,c):
    draw.point((x,y),fill=c)

def disc(x,y,r,c):
    for i in range(-r,r+1):
        w=int(sqrt((r+.32)**2-i*i))
        box(x-w,y+i,x+w,y+i,c)

def cut(x,y,r,b,s,c):
    box(x,y+s,r,b-s,c)
    for i in range(1,s+1):
        box(x+i,y+s-i,r-i,y+s-i,c)
        box(x+i,b-s+i,r-i,b-s+i,c)

def title(y,inks,shade,outline=None):
    points=[(80+i*8+j,y+k) for i,a in enumerate(message)
            for k,row in enumerate(glyphs[a]) for j in range(8) if row & (128>>j)]
    if outline:
        for x,t in points: box(x-1,t-1,x+1,t+2,outline)
    for x,t in points: dot(x,t+1,shade)
    for x,t in points: dot(x,t,inks[t-y] if isinstance(inks,list) else inks)

def arrow(x,mid,tip,neck,width,depth,colors,streaks=()):
    # Draw a stepped arrow in scanlines, then extrude, keyline and light its edges.
    border,shadow,hi,body,lo=colors
    shape={}
    for d in range(-depth,depth+1):
        end=tip-(abs(d)*(tip-neck)+depth//2)//depth
        start=x if abs(d)<=width else neck
        shape[d]=[(start,end)]
    for l,r,offset,h in streaks:
        for d in range(offset,offset+h): shape.setdefault(d,[]).append((l,r))
    for dy,col in [(3,border),(2,shadow),(0,border)]:
        for d,spans in shape.items():
            for a,b in spans: box(a-1,mid+d+dy-1,b+1,mid+d+dy+(dy<3),col)
    for d,spans in shape.items():
        for a,b in spans:
            box(a,mid+d,b,mid+d+2,shadow)
    for d,spans in shape.items():
        for a,b in spans:
            box(a,mid+d,b,mid+d,body)
            for i in range(a,b+1):
                def present(row): return any(l<=i<=r for l,r in shape.get(row,()))
                if not present(d-1): dot(i,mid+d,hi)
                elif not present(d+1): dot(i,mid+d,lo)

def monitor():
    canvas(K)
    # Molded case, recessed glass and a clipped reflection around the tube.
    cut(0,0,319,157,4,N)
    box(5,0,314,0,G)
    cut(5,4,314,154,10,K)
    cut(8,7,311,151,10,B)
    cut(9,8,310,149,10,N)
    for i in range(2):
        x=10+i*299
        box(x,23,x,52,B)
        box(x,55,x,60,B)
        box(x,107,x,127,B)
    line(U,(10,30),(10,17),(18,9),(43,9))
    line(U,(276,148),(301,148),(309,140),(309,127))
    line(C,(13,14),(18,9),(26,9))
    title(24,W,B)
    for side in (-1,1):
        for i,col in enumerate((R,O,Y,J,C)):
            x=(29 if side<0 else 248)+i*8
            poly(col,(x,32),(x+6,32),(x+12,22),(x+6,22))
    for x in (85,235):
        cut(x-49,123,x+49,145,4,K)
        cut(x-43,44,x+43,130,6,K)
        cut(x-42,43,x+42,134,5,U)
        cut(x-41,44,x+41,135,5,B)
        for flip in [-1,1]:
            a=x+flip*42
            line(C,(a,56),(a,48),(a-flip*5,43),(a-flip*14,43))
        cut(x-48,124,x+48,142,2,U)
    arrow(138,89,189,166,8,18,(K,R,W,Y,O),[(131,134,-8,17)])
    # Power lamps and horizontal join.
    box(0,157,319,161,K)
    box(8,155,311,155,B)
    box(278,153,291,157,K)
    for x,c in [(280,R),(286,J)]:
        box(x,154,x+3,156,c)
        box(x,154,x+1,154,W)
    # The sloping keyboard deck.
    poly(N,(0,199),(6,161),(313,161),(319,199))
    box(7,161,312,161,G)
    for x in range(19,224,4):
        box(x,163,x+1,165,K)
    poly(K,(13,198),(18,167),(227,167),(232,198))
    def key(x,y,w,offset,color=F):
        x+=offset
        box(x,y+1,x+w-1,y+4,G)
        box(x+1,y,x+w-2,y+3,color)
        box(x+1,y,x+w-2,y,W)
        box(x,y+1,x,y+3,color)
        if w<40:
            box(x+2,y+2,x+2+(x%3),y+2,A)
    for i,layout in enumerate([[11]*13+[18],[15]+[11]*12+[15],[18]+[11]*11+[24],[23]+[11]*10+[31],[14,14,92,16,15,14]]):
        x=20
        for w in layout:
            key(x,169+i*6,w-1,-i)
            x+=w
        for j in range(3):
            key(184+j*14,169+i*6,13,i)
    # Drive with ribbed faceplate and eject button
    cut(238,166,306,193,2,G)
    cut(238,165,306,192,2,K)
    box(240,167,304,190,N)
    for y in range(168,173,2): box(243,y,301,y,K)
    box(242,176,302,181,G)
    box(242,175,302,180,K)
    box(266,179,278,181,K)
    box(245,185,251,187,R)
    box(246,185,249,185,F)
    box(287,185,300,189,K)
    box(287,184,299,187,G)
    box(287,184,299,184,W)


if __name__ == '__main__':
    monitor()
    assert all(t in (0, 128, 255) for _, c in im.getcolors() for t in c)
    here = Path(__file__).parent
    for name, scale in (('background.png', 2), ('background@2x.png', 4)):
        im.resize((320 * scale, 200 * scale), Image.Resampling.NEAREST).save(
            here / name, optimize=True)
