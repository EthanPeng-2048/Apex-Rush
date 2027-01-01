"""Trackside models built in local metres, shared by the Shanghai map instances."""
import math
import random
from PIL import Image, ImageDraw


def mast(mesh):
    # Tapered galvanized column, crossarm and two banks of tilted lamps.
    image = Image.new("RGB",(128,128),(94,103,108))
    draw = ImageDraw.Draw(image)
    for x in (15,48,81):
        draw.rounded_rectangle((x,24,x+29,102),5,fill=(48,56,61))
        for y in (29,67):
            draw.rounded_rectangle((x+3,y,x+26,y+31),4,fill=(189,198,199))
            draw.ellipse((x+6,y+4,x+23,y+24),fill=(234,231,213))
    uv = [(0,0),(1,0),(1,1),(0,1)]
    for bottom,top,r0,r1 in [(-.65,1.1,.29,.24),(.95,16,.18,.085)]:
        def point(i,y,r):
            return r*math.cos(i*math.pi/4), y, r*math.sin(i*math.pi/4)
        for i in range(8):
            mesh.face([point(i,bottom,r0), point(i,top,r1),
                       point(i+1,top,r1),point(i+1,bottom,r0)],[(.02,.02)]*4)
    for x,y in [(-1.56,-.03),(.03,1.56)]:
        mesh.face([(x,15.2,0),(x,15.3,0),(y,15.3,0),(y,15.2,0)],[(.02,.02)]*4)
        mesh.face([(x,15.25,-.08),(y,15.25,-.08),(y,16.46,-.38),(x,16.46,-.38)],uv)
    return mesh.save(image)


def board(mesh, distance):
    # Geometric numerals so regenerated assets need no system fonts.
    im = Image.new("RGB",(384,176),(235,235,224))
    pen = ImageDraw.Draw(im)
    pen.rectangle((2,2,381,173),outline=(31,34,38),width=7)
    start = (384-106*len(str(distance)))//2
    for i,d in enumerate(str(distance)):
        x = start+106*i
        if d=="0":
            pen.rounded_rectangle((x+11,21,x+95,155),radius=31,outline="black",width=23)
        elif d=="1":
            pen.line([(x+14,53),(x+61,27),(x+61,155)],fill="black",width=23)
        else:
            pen.line([(x+93,33),(x+23,33),(x+20,82),(x+75,82),
                      (x+87,95),(x+87,130),(x+74,144),(x+10,144)],fill="black",width=22)
    mesh.face([(.96,0,0),(-.96,0,0),(-.96,.88,0),(.96,.88,0)],[(0,0),(1,0),(1,1),(0,1)])
    for x in (-.62,.62):
        mesh.face([(x,-1.72,.04),(x+.05,-1.72,.04),(x+.05,.84,.04),(x,.84,.04)],[(.01,.02)]*4)
    return mesh.save(im)


def audience(mesh, path):
    """Add rows to sloping seating panels only, preserving stairs and aisles."""
    rng = random.Random(path.stem)
    im = Image.new("RGBA",(1024,96),(61,65,67,0))
    pen = ImageDraw.Draw(im)
    colours = ["#ae2b2c","#bca78a","#dcdcd2","#1c405d","#27303e","#444952",
               "#e8e4d9","#cf7844","#172537","#b71f28","#1b2734","#584f5b"]
    for x in range(15,1024,32):
        if rng.random()<.09:
            continue
        y=rng.randint(7,21)
        jacket = rng.choice(colours)
        pen.rounded_rectangle((x-13,y+17,x+13,95),9,fill=jacket)
        pen.ellipse((x-8,y,x+8,y+21),fill=rng.choice(["#d29e7a","#b27958","#92634b"]))
        pen.arc((x-8,y,x+8,y+17),180,359,fill=rng.choice(["#27252b",jacket]),width=7)
        pen.line((x-12,y+28,x-9,86),fill="#3a3940",width=3)
    pos,tex=[],[]
    for line in path.read_text().splitlines():
        tokens=line.split()
        if not tokens: continue
        if tokens[0]=="v": pos.append(tuple(map(float,tokens[1:4])))
        if tokens[0]=="vt": tex.append(tuple(map(float,tokens[1:3])))
        if tokens[0]!="f": continue
        indices=[tuple(map(int,v.split("/")[:2])) for v in tokens[1:]]
        tile=tuple(int(sum(tex[j-1][a] for _,j in indices)*8/len(indices)) for a in range(2))
        if tile not in ((6,6),(5,6)): continue
        pts=sorted(pos[i-1] for i,_ in indices)
        # One triangle of each quad has the two left edge vertices.
        (x,y,z),(xx,yy,zz),(right,_,_)=pts
        if xx!=x or yy-y<.25 or zz<=z or right-x<1: continue
        rows=max(1,round((zz-z)/.93))
        for r in range(rows):
            t=(r+.5)/rows
            h=y+(yy-y)*t-.04
            depth=z+(zz-z)*t
            u=rng.random()
            v=u+(right-x)/18
            mesh.face([(right,h,depth),(x,h,depth),(x,h+.84,depth),(right,h+.84,depth)],
                      [(u,0),(v,0),(v,1),(u,1)])
    if not mesh.triangles: raise ValueError(f"No seating panels in {path}")
    return mesh.save(im)


def fascia(mesh):
    """Front of our main stand, below the bottom rail. Read from local -Z."""
    image = Image.new("RGB", (1024, 124), "#942123")
    pen = ImageDraw.Draw(image)
    glyphs = {"S": (31,16,16,31,1,1,31), "H": (17,17,17,31,17,17,17),
              "A": (14,17,17,31,17,17,17), "N": (17,25,25,21,19,19,17),
              "G": (31,16,16,23,17,17,31), "I": (31,4,4,4,4,4,31)}
    for i, letter in enumerate("SHANGHAI"):
        for row, bits in enumerate(glyphs[letter]):
            for col in range(5):
                if bits & (16 >> col):
                    x = 200 + 80*i + 13*col - row*2
                    y = 20 + 12*row
                    pen.polygon([(x,y),(x+13,y),(x+11,y+12),(x-2,y+12)], "#f1eae1")
    for x in (26,78,872,924):
        pen.polygon([(x,109),(x+54,15),(x+88,15),(x+34,109)], "#ce773f")
    pen.rectangle((0,0,4,123), "#651d21")
    mesh.face([(198,.25,-29.59),(-198,.25,-29.59),(-198,2.1,-29.59),(198,2.1,-29.59)],
              [(0,0),(26,0),(26,1),(0,1)])
    return mesh.save(image)
