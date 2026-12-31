"""Deterministic visual surroundings for Jiading. Not a building survey.

All instances are map data. The coarse district layout is illustrative.
Keep the surveyed racing ribbon and the authored pit lane untouched.
"""
from pathlib import Path
import math
import random

from PIL import Image, ImageDraw
import numpy as np
from scipy.spatial import cKDTree


class Prototype:
    def __init__(self, folder, name):
        self.base = folder / name
        self.lines = [f"mtllib {name}.mtl", "usemtl finish"]
        self.vertices = self.triangles = 0

    def face(self, points, uv):
        assert len(points) == len(uv)
        start = self.vertices + 1
        for (x,y,z),(u,v) in zip(points,uv):
            self.lines.extend((f"v {x:.4f} {y:.4f} {z:.4f}", f"vt {u:.5f} {v:.5f}"))
        self.vertices += len(points)
        self.triangles += len(points)-2
        self.lines.append("f " + " ".join(f"{i}/{i}" for i in range(start,self.vertices+1)))

    def save(self, image):
        name = self.base.name
        self.base.with_suffix(".obj").write_text("\n".join(self.lines)+"\n")
        self.base.with_suffix(".mtl").write_text(f"newmtl finish\nKd 1 1 1\nmap_Kd {name}.png\n")
        image.save(self.base.with_suffix(".png"))
        return self.triangles


def district(folder, name, height, width, depth, glass):
    # Recessed window reveals and sun shades are baked into one repeatable
    # four-storey facade. Only the bevels, parapet and plant room need geometry.
    rng = random.Random(name)
    image = Image.new("RGB",(512,512), (126,146,156) if glass else (190,178,159))
    draw = ImageDraw.Draw(image)
    for y in range(0,512,128):
        draw.rectangle((0,y,511,y+12),fill=(113,119,120))
        draw.rectangle((0,y+2,511,y+5),fill=(223,224,218))
        for x in range(0,512,64):
            a, b = (2,119) if glass else (11,92)
            shade = rng.randrange(52,105)
            draw.rectangle((x+a,y+21,x+64-a,y+b),fill=(35,44,50))
            draw.rectangle((x+a+2,y+29,x+62-a,y+b-3),fill=(shade,shade+16,shade+25))
            draw.line((x+32,y+22,x+32,y+b),fill=(155,161,159),width=3)
            if not glass and x%128==0:
                draw.rectangle((x-1,y+86,x+63,y+103),fill=(213,207,188))
                draw.line((x,y+104,x+63,y+104),fill=(89,89,86),width=4)
    mesh = Prototype(folder,name)

    def tier(w,d,lo,hi,cap=False):
        a,b,c=w/2,d/2,min(1.6,w*.12,d*.12)
        outline=[(-a+c,-b),(a-c,-b),(a,-b+c),(a,b-c),(a-c,b),(-a+c,b),(-a,b-c),(-a,-b+c)]
        lower=[(x,lo,z) for x,z in outline]
        upper=[(x,hi,z) for x,z in outline]
        for j in range(8):
            k=(j+1)%8
            u=max(1,round(math.dist(lower[j],lower[k])/16))
            v=max(1,round((hi-lo)/13)) if not cap else .016
            mesh.face([lower[j],upper[j],upper[k],lower[k]],[(0,0),(0,v),(u,v),(u,0)])
        mesh.face(lower,[(.1,.99)]*8)
        mesh.face(upper[::-1],[(.1,.99)]*8)

    tier(width,depth,-2,height)
    tier(width+.6,depth+.6,height-.1,height+.6,True)
    tier(width*.39,depth*.62,height+.58,height+3.2,True)
    return mesh.save(image)


def grove(folder, name, seed):
    # Three foliage cards per tree. The small twigs are alpha-tested texels.
    rng=random.Random(seed)
    im=Image.new("RGBA",(512,512),(67,81,51,0))
    draw=ImageDraw.Draw(im)
    def branch(x,y,length,angle,level):
        end=(x+math.sin(angle)*length,y-math.cos(angle)*length)
        draw.line((x,y,*end),fill=(70,62,52,255),width=max(1,level*level//2))
        if level:
            for delta in (-.65,0,.65):
                branch(*end,length*rng.uniform(.58,.78),angle+delta+rng.uniform(-.27,.27),level-1)
        else:
            light=rng.randint(-14,14)+int((250-y)*.09)
            for _ in range(62):
                a,b=rng.gauss(end[0],10),rng.gauss(end[1],10)
                k=light+rng.randint(-15,12)
                if 6<a<504 and 6<b<504:
                    draw.ellipse((a-3,b-2,a+4,b+3),fill=(65+k,83+k,49+k,255))
    branch(256,512,147,0,5)
    mesh=Prototype(folder,name)
    for j in range(3):
        a=math.pi*j/3
        x,z=6*math.cos(a),6*math.sin(a)
        mesh.face([(-x,-.15,-z),(x,-.15,z),(x,12,z),(-x,12,-z)],
                  [(0,0),(1,0),(1,1),(0,1)])
    return mesh.save(im)


def populate(root):
    root=Path(root)
    folder=root/"props"
    rng=random.Random(545124)
    costs={"residence":district(folder,"residence",59,32,19,False),
           "office":district(folder,"office",84,28,26,True),
           "workshop":district(folder,"workshop",12,58,26,True),
           "elm":grove(folder,"elm",92), "plane":grove(folder,"plane",81)}
    path=root/"props.csv"
    rows=[row for row in path.read_text().splitlines() if row.split(",")[0] not in costs]
    authored=[row.split(",") for row in rows if row and not row.startswith("#")]
    occupied=[]
    for name,x,z,*_ in authored:
        vertices=[line.split() for line in (folder/(name+".obj")).read_text().splitlines()
                  if line.startswith("v ")]
        radius=max(math.hypot(float(v[1]),float(v[3])) for v in vertices)
        occupied.append((float(x),float(z),radius))
    centres=np.array([[float(t[0]),float(t[1])] for line in (root/"centerline.csv").read_text().splitlines()
                      if line and not line.startswith("#") for t in [line.split(",")]])
    track=cKDTree(centres)
    total=0
    def put(name,x,z,yaw,scale,radius,clearance):
        nonlocal total
        if not (-1140<x<535 and -1020<z<486): return
        if track.query((x,z))[0] < clearance+radius: return
        if any((x-u)**2+(z-v)**2 < (radius+r)**2 for u,v,r in occupied): return
        occupied.append((x,z,radius))
        rows.append(f"{name},{x:.2f},{z:.2f},0,{yaw:.1f},{scale:.3f}")
        total+=costs[name]
    # Broken clusters and staggered rooflines, with long open sightlines.
    for cx,cz in [(-185,425),(180,432),(-1060,-280),(-850,290),
                  (-460,-944),(426,-532),(445,-95),(174,-958)]:
        for i in range(-2,3):
            for j in range(2):
                name=rng.choice(("residence","residence","office","workshop"))
                scale=rng.uniform(.63,1.06)
                put(name,cx+65*i+rng.uniform(-7,7),cz+65*j,6+4*j,scale,
                    (34 if name=="workshop" else 21)*scale,108)
    # Follow the outside of the circuit in irregular groups. Test against
    # every corridor to avoid intrusions where the ribbon doubles back.
    main=np.array([[float(t[0]),float(t[1])] for t in (l.split(",") for l in
                    (root/"centerline.csv").read_text().splitlines()) if len(t)>3 and t[3]=="main"])
    for i in range(0,len(main),17):
        dx,dz=main[(i+5)%len(main)]-main[i]
        for side in (-1,1):
            if rng.random()<.35: continue
            distance=side*rng.uniform(55,105)
            x,z=main[i]+distance*np.array([dz,-dx])/math.hypot(dx,dz)
            put(rng.choice(("elm","plane")),x,z,rng.uniform(0,180),rng.uniform(.65,1.34),4.6,46)
    if total>12500: raise ValueError(f"surroundings exceed triangle budget: {total}")
    path.write_text("\n".join(rows)+"\n")
    print("scenery triangles",total,{n:sum(r.startswith(n+",") for r in rows) for n in costs})


if __name__=="__main__":
    populate(Path(__file__).resolve().parents[1]/"assets/maps/shanghai_intl")
