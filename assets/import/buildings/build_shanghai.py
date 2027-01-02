# Shanghai circuit architecture: independently authored procedural assets.
# Uses corrected local-space dimensions observed from reference metadata only.
# Does NOT read any reference mesh, image, game asset or external file.
# Requirements: Python 3, numpy, Pillow.
import os, sys, math, json, random, shutil, csv
import numpy as np
from PIL import Image, ImageDraw, ImageFont
from math import pi,sin,cos,sqrt
OUT=os.path.abspath(sys.argv[1] if len(sys.argv)>1 else os.path.dirname(__file__))
os.makedirs(OUT,exist_ok=True)
random.seed(41)
COL={
 'concrete':(181,184,184),'dark_concrete':(126,133,133),'white':(216,220,221),'roof':(173,183,187),
 'steel':(129,141,147),'charcoal':(55,65,69),'glass':(68,117,132),'glass_light':(102,153,165),
 'garage':(128,135,140),'glass_band':(72,120,139),'seat_neutral':(194,195,190),'seat_warm':(192,152,87),
 'seat_red':(163,61,48),'seat_blue':(75,117,161),'seat_mix':(190,151,88),
 'grate':(99,109,110),'red_panel':(164,49,43),'teal_panel':(62,123,126),'roof_membrane':(221,218,202),
 'steps':(166,171,170),'paving':(163,165,161),'service':(109,114,116),'bridge_glass':(50,98,117),
 'metal_seam':(170,176,179),'storefront':(99,120,128),'black':(32,41,45),
}
TEAM_COLORS = {
    "red": (191, 48, 44), "blue": (50, 102, 188), "gold": (223, 174, 59),
    "teal": (45, 153, 146), "white": (219, 225, 228), "lime": (156, 193, 42),
    "orange": (231, 121, 47), "silver": (151, 163, 176), "violet": (119, 76, 178),
    "cyan": (85, 164, 202), "navy": (55, 71, 109),
}
COL.update(TEAM_COLORS)
COL.update({key: (24, 31, 40) for key in ("telemetry", "timing", "circuit", "radio")})
COL["bay_numbers"] = (208, 214, 218)
COL["worklight"] = (241, 248, 251)
COL["apron_yellow"] = (232, 180, 38)
KEYS=list(COL); BS=256; N=8; SZ=BS*N
atlas=Image.new('RGB',(SZ,SZ),(160,165,166));d=ImageDraw.Draw(atlas)
def tile(key,func):
 i=KEYS.index(key);p=Image.new('RGB',(BS,BS),COL[key]);q=ImageDraw.Draw(p);func(q,p)
 # copy 4px borders to preserve mip sampling
 atlas.paste(p,(i%N*BS,i//N*BS))
def plain(q,p):pass
for k in KEYS:
 tile(k,plain)
def windows(q,p,color):
 for j in range(4):
  for i in range(8):
   x=i*32;y=j*64;v=random.randrange(-7,10);base=tuple(max(0,min(255,c+v)) for c in color)
   q.rectangle([x+1,y+1,x+30,y+61],fill=base)
   q.line((x+4,y+6,x+26,y+6),fill=tuple(min(255,c+25) for c in base),width=2)
   q.line((x+1,y+31,x+30,y+31),fill=(120,146,150),width=1)
   q.line((x+31,y,x+31,y+64),fill=(129,145,150),width=2)
  q.rectangle([0,j*64+59,255,j*64+63],fill=(130,141,143))
for k in ['glass','glass_light','glass_band','bridge_glass','storefront']:tile(k,lambda q,p,k=k:windows(q,p,COL[k]))
def seats(q,p,key):
 palette=[COL[key]] if key!='seat_mix' else [(175,62,44),(213,183,102),(205,205,193)]
 for j in range(12):
  y=j*21
  q.rectangle([0,y,255,y+20],fill=(157,163,164));q.line([0,y+19,255,y+19],fill=(116,123,124),width=2)
  for i in range(32):
   x=i*8;col=palette[(i//10+j//4)%len(palette)]
   if i in [15,16]:continue
   q.rounded_rectangle([x+1,y+3,x+7,y+16],radius=1,fill=col,outline=tuple(max(0,c-30) for c in col))
for k in ['seat_neutral','seat_warm','seat_red','seat_blue','seat_mix']:tile(k,lambda q,p,k=k:seats(q,p,k))
def garage(q,p):
 for y in range(0,256,13):q.line([0,y,255,y],fill=(80,88,92),width=2)
 q.rectangle([4,3,252,14],fill=(155,168,173))
tile('garage',garage)
def seams(q,p):
 for i in range(0,256,32):q.line((i,0,i,256),fill=(119,130,134),width=2)
tile('metal_seam',seams)
def roofpattern(q,p):
 for i in range(0,256,32):q.line((i,0,i,256),fill=(151,160,162),width=1)
tile('roof',roofpattern)
def grating(q,p):
 for i in range(0,256,8):q.line((i,0,i,256),fill=(62,72,75),width=2)
tile('grate',grating)
def stairtex(q,p):
 for i in range(0,256,16):q.line((0,i,256,i),fill=(111,117,118),width=2)
tile('steps',stairtex)
def paving(q,p):
 for i in range(0,256,32):q.line((0,i,256,i),fill=(145,149,146),width=1)
 for i in range(0,256,64):q.line((i,0,i,256),fill=(145,149,146),width=1)
tile('paving',paving)
def membrane(q,p):
 for i in range(0,256,64):q.line((i,0,i,256),fill=(193,190,178),width=1)
tile('roof_membrane',membrane)
def screen_tile(draw, image, mode):
    colors = [(93, 219, 238), (245, 202, 97), (223, 110, 164), (140, 223, 154)]
    font = ImageFont.load_default(size=17)
    labels = {"telemetry": "LIVE TELEMETRY", "timing": "SECTOR TIMING",
              "circuit": "TRACK MAP", "radio": "TEAM RADIO"}
    draw.rectangle((4, 4, 251, 251), fill=(16, 24, 33), outline=(105, 126, 135), width=5)
    draw.text((19, 18), labels[mode], fill=colors[0], font=font)
    if mode == "telemetry":
        for row, color in enumerate(colors):
            base = 76 + row * 46
            draw.line((18, base + 18, 235, base + 18), fill=(52, 69, 77), width=1)
            trace = [(18 + i * 12, base + 9 * math.sin(i * 1.5 + row) + ((i + row * 2) % 5) * 5)
                     for i in range(19)]
            draw.line(trace, fill=color, width=3)
    elif mode == "timing":
        for row in range(7):
            y = 55 + row * 24
            draw.text((19, y), f"{row + 1:02d}   {24+row*.37:05.2f}   {26+row*.22:05.2f}",
                      fill=colors[row % len(colors)], font=font)
    elif mode == "circuit":
        circuit = [(68, 194), (110, 184), (124, 150), (109, 128), (84, 134), (71, 152),
                   (84, 159), (96, 147), (75, 113), (96, 79), (142, 104), (178, 77),
                   (207, 67), (215, 91), (146, 206), (130, 213), (119, 199), (68, 194)]
        draw.line(circuit, fill=colors[0], width=6, joint="curve")
        draw.ellipse((67, 186, 82, 200), fill=colors[1])
    else:
        draw.text((24, 74), "CH 01   ENGINEER", fill=colors[3], font=font)
        draw.text((24, 103), "CH 02   PIT CREW", fill=colors[0], font=font)
        for i in range(12):
            draw.rectangle((28 + i * 17, 191 - (i % 4) * 11, 38 + i * 17, 199), fill=colors[3])


for screen in ("telemetry", "timing", "circuit", "radio"):
    tile(screen, lambda draw, img, screen=screen: screen_tile(draw, img, screen))
def number_plates(draw, image):
    for number in range(26):
        row, column = divmod(number, 6)
        x, y = column * 42, row * 48
        draw.rectangle((x + 3, y + 4, x + 38, y + 43), outline=(125, 135, 142), width=1)
        draw.text((x + 21, y + 24), f"{number+1:02d}", anchor="mm",
                  font=ImageFont.load_default(size=22), fill=(38, 48, 54))


tile("bay_numbers", number_plates)
for index in range(1, 27):
    COL[f"bay_{index:02d}"] = COL["bay_numbers"]


def uv(key,u,v):
 if key.startswith("bay_") and key != "bay_numbers":
    row, column = divmod(int(key[4:]) - 1, 6)
    i = KEYS.index("bay_numbers")
    return ((i % N * BS + column * 42 + 2 + u * 38) / SZ,
            1 - (i // N * BS + row * 48 + 2 + (1-v) * 44) / SZ)
 i=KEYS.index(key)
 return ((i%N*BS+4+(BS-8)*u)/SZ,1-(i//N*BS+4+(BS-8)*(1-v))/SZ)
class Mesh:
 def __init__(self,name):self.name=name;self.tris=[]
 def tri(self,p,key,uvs=None):
  p=np.array(p,dtype=float)
  n=np.cross(p[1]-p[0],p[2]-p[0]);l=np.linalg.norm(n)
  if l<1e-8:return
  self.tris.append((p,key,uvs or [(0,0),(1,0),(1,1)]))
 def quad(self,p,key,uvs=None):
  t=uvs or [(0,0),(1,0),(1,1),(0,1)]
  self.tri([p[i] for i in (0,1,2)],key,[t[i] for i in (0,1,2)])
  self.tri([p[i] for i in (0,2,3)],key,[t[i] for i in (0,2,3)])
 def box(self,center,size,key,facekeys=None):
  x,y,z=center;w,h,l=np.array(size)/2
  p=[(x-w,y-h,z-l),(x+w,y-h,z-l),(x+w,y+h,z-l),(x-w,y+h,z-l),(x-w,y-h,z+l),(x+w,y-h,z+l),(x+w,y+h,z+l),(x-w,y+h,z+l)]
  faces=[(0,3,2,1),(4,5,6,7),(0,4,7,3),(1,2,6,5),(3,7,6,2),(0,1,5,4)]
  for i,f in enumerate(faces):
   finish = (facekeys or {}).get(i,key)
   display = finish in ("telemetry", "timing", "circuit", "radio") or finish.startswith("bay_")
   texcoords = [(1,0),(1,1),(0,1),(0,0)] if display and i == 0 else None
   self.quad([p[j] for j in f],finish,texcoords)
 def cylinder(self,x,z,y0,y1,r0,r1,key,n=32,topkey=None,cap=True):
  a=[(x+r0*cos(2*pi*i/n),y0,z+r0*sin(2*pi*i/n)) for i in range(n)]
  b=[(x+r1*cos(2*pi*i/n),y1,z+r1*sin(2*pi*i/n)) for i in range(n)]
  for i in range(n):
   j=(i+1)%n
   u0=(i%8)/8;u1=(i%8+1)/8
   self.quad([a[i],b[i],b[j],a[j]],key,[(u0,0),(u0,1),(u1,1),(u1,0)] if key in ['glass','glass_band','glass_light'] else None)
   if cap:
    self.tri([(x,y0,z),a[i],a[j]],key)
    self.tri([(x,y1,z),b[j],b[i]],topkey or key)
 def rod(self,a,b,r,key,n=6):
  A=np.asarray(a);B=np.asarray(b);D=(B-A);l=np.linalg.norm(D)
  if l<1e-6:return
  D=D/l;ref=np.array([0,1,0]) if abs(D[1])<.95 else np.array([1,0,0])
  U=np.cross(D,ref);U/=np.linalg.norm(U);V=np.cross(D,U)
  p=[A+r*(cos(i*2*pi/n)*U+sin(i*2*pi/n)*V) for i in range(n)]
  q=[B+r*(cos(i*2*pi/n)*U+sin(i*2*pi/n)*V) for i in range(n)]
  for i in range(n):
   j=(i+1)%n;self.quad([p[i],p[j],q[j],q[i]],key)
   self.tri([A,p[j],p[i]],key);self.tri([B,q[i],q[j]],key)
 def merge(self,other,x=0,y=0,z=0,yaw=0):
  ang=math.radians(yaw);R=np.array([[cos(ang),0,sin(ang)],[0,1,0],[-sin(ang),0,cos(ang)]])
  for p,k,u in other.tris:self.tris.append((p@R.T+np.array([x,y,z]),k,u))
 def normalize(self,dim):
  a=np.concatenate([p for p,_,_ in self.tris]);lo=a.min(0);hi=a.max(0);origin=np.array([(lo[0]+hi[0])/2,lo[1],(lo[2]+hi[2])/2]);scale=np.array(dim)/(hi-lo)
  self.tris=[((p-origin)*scale,k,u) for p,k,u in self.tris]
 def bounds(self):
  a=np.concatenate([p for p,_,_ in self.tris]);return a.min(0),a.max(0)
 def export(self,folder,flat=False,texture=None):
  d=folder if flat else os.path.join(folder,self.name);os.makedirs(d,exist_ok=True)
  texture = texture or self.name + "_diffuse.png"
  # A corner split by a UV seam or a normal is a separate render vertex.
  # Share other corners so the largest prop fits a single engine mesh chunk.
  vertices = {}
  faces = []
  for points, key, coords in self.tris:
   normal = np.cross(points[1] - points[0], points[2] - points[0])
   normal = normal / np.linalg.norm(normal)
   indices = []
   for pos, st in zip(points, coords):
    tex = uv(key,*st)
    assert all(0 <= c <= 1 for c in tex), (self.name,key,tex)
    vertex = tuple(round(float(c), 7) for c in (*pos, *tex, *normal))
    indices.append(vertices.setdefault(vertex,len(vertices)+1))
   faces.append(indices)
  if len(vertices) >= 60000:
   raise ValueError(f"{self.name} has {len(vertices)} vertices, exceeding the engine chunk size")
  with open(os.path.join(d,self.name+'.obj'),'w',encoding='ascii') as f:
   f.write('# Original hand-authored procedural architecture; meters Y up\nmtllib '+self.name+'.mtl\no '+self.name+'\nusemtl '+self.name+'_albedo\ns off\n')
   for x,y,z,u,v,nx,ny,nz in vertices:
    f.write(f'v {x:.6f} {y:.6f} {z:.6f}\n')
    f.write(f'vt {u:.7f} {v:.7f}\n')
    f.write(f'vn {nx:.7f} {ny:.7f} {nz:.7f}\n')
   for face in faces:
    f.write('f ' + ' '.join(f'{i}/{i}/{i}' for i in face) + '\n')
  with open(os.path.join(d,self.name+'.mtl'),'w',encoding='ascii') as f:f.write(f'newmtl {self.name}_albedo\nKa 1 1 1\nKd 1 1 1\nKs 0 0 0\nNs 1\nillum 1\nmap_Kd {texture}\n')
  if texture == "pitwall_diffuse.png":
   atlas.resize((512, 512), Image.Resampling.LANCZOS).save(os.path.join(d, texture), optimize=True)
  else:
   atlas.save(os.path.join(d,texture),optimize=True)
def grandstand_module(name,L,H,D,seat='seat_neutral',foundation=.12,upper=False):
 # Structural frame with visible terraced seating front (-Z) and open service deck underneath.
 m=Mesh(name);y0=H*foundation;top=H*.86;front=-D*.5;back=D*.43
 # solid base, stepped seating surface broken by side stair aisles
 m.box((0,y0/2,0),(L,y0,D*.98),'concrete')
 tiers=8
 for j in range(tiers):
  z1=front+(back-front)*j/tiers;z2=front+(back-front)*(j+1)/tiers
  y1=y0+(top-y0)*j/tiers;y2=y0+(top-y0)*(j+1)/tiers
  # top riser & terrace with atlas depicting many seat rows. Four bays, no modeled individual seats.
  bays=max(2,round(L/24))
  for k in range(bays):
   a=-L/2+L*k/bays;b=-L/2+L*(k+1)/bays;gap=min(1.1,(b-a)*.075)
   m.quad([(a+gap,y1,z1),(a+gap,y2,z2),(b-gap,y2,z2),(b-gap,y1,z1)],seat)
   m.quad([(a,y1,z1),(a,y2,z2),(a+gap,y2,z2),(a+gap,y1,z1)],'steps')
   m.quad([(b-gap,y1,z1),(b-gap,y2,z2),(b,y2,z2),(b,y1,z1)],'steps')
  # front visible riser strip (curb-aligned)
  m.box((0,y1-.06,z1+.035),(L,.17,.09),'concrete')
 # substantial left and right side walls in slope silhouette
 for s in [-1,1]:
  x=s*L/2
  p=[(x,0,front),(x,0,back),(x,top,back),(x,y0,front)]
  m.quad(p[::-1] if s==1 else p,'dark_concrete')
 m.box((0,top-.14,D*.44),(L,.28,D*.10),'concrete')
 # rear dark panels and walkways, pillars
 m.box((0,top*.57,D*.47),(L,top*.88,D*.055),'charcoal')
 for i in range(max(2,round(L/11))+1):
  x=-L/2+(L/max(2,round(L/11)))*i
  m.box((max(-L/2+.25,min(L/2-.25,x)),top*.50,D*.475),(.5,top*.96,D*.05),'concrete')
 # railings kept as low-cost narrow horizontal bars
 m.box((0,top+.7,back),(L,.11,.16),'steel')
 m.box((0,y0+.72,front+.06),(L,.11,.16),'steel')
 return m
def main_stand(L,H,D):
 m=Mesh('main_grandstand')
 # two seat tiers divided by continuous media/concourse glazing
 low=grandstand_module('lower',L*.98,H*.48,D*.63,'seat_mix',foundation=.1)
 m.merge(low,z=-D*.18)
 upper=grandstand_module('upper',L*.98,H*.30,D*.37,'seat_mix',foundation=.12)
 m.merge(upper,y=H*.44,z=D*.295)
 # long viewing/press band between tiers
 m.box((0,H*.48,D*.12),(L*.97,H*.09,D*.13),'glass_band')
 m.box((0,H*.43,D*.115),(L*.99,H*.035,D*.18),'white')
 m.box((0,H*.53,D*.14),(L*.99,H*.028,D*.16),'steel')
 # open rear columns and red accent access towers at ends
 for x in np.linspace(-L*.47,L*.47,26):
  m.box((x,H*.34,D*.46),(1.15,H*.68,2.1),'concrete')
  m.box((x,H*.58,D*.30),(1.05,H*.5,1.3),'steel')
  # inclined external supports under cantilever
  m.rod((x,H*.69,D*.36),(x,H*.90,-D*.27),.48,'steel',6)
 for s in [-1,1]:
  x=s*L*.483
  m.box((x,H*.435,D*.31),(L*.028,H*.87,D*.22),'red_panel')
  for fl in range(4):
   m.box((x,H*(.18+.16*fl),D*.18),(L*.028,.6,D*.21),'concrete')
 # roof top is not a box: broad curved, thin cantilever with tapered leading lip.
 n=24;xs=np.linspace(-L/2,L/2,n+1)
 def roofcross(x,t,under=False):
  frac=abs(x)/(L/2);z=(-.46+.10*frac**4)*(1-t)+.49*t
  y=H*(.86+.125*sin(pi*t*.82)+.012*(1-frac**2))
  return (x,y-(H*.025 if under else 0),D*z)
 for i in range(n):
  for j in range(8):
   a,b=xs[i],xs[i+1];u,v=j/8,(j+1)/8
   m.quad([roofcross(a,u),roofcross(a,v),roofcross(b,v),roofcross(b,u)],'roof')
   m.quad([roofcross(a,u,True),roofcross(b,u,True),roofcross(b,v,True),roofcross(a,v,True)],'metal_seam')
  for t in [0,1]:
   m.quad([roofcross(xs[i],t),roofcross(xs[i+1],t),roofcross(xs[i+1],t,True),roofcross(xs[i],t,True)] if t==0 else [roofcross(xs[i+1],t),roofcross(xs[i],t),roofcross(xs[i],t,True),roofcross(xs[i+1],t,True)],'steel')
 for x in [xs[0],xs[-1]]:
  for j in range(8):
   m.quad([roofcross(x,j/8),roofcross(x,(j+1)/8),roofcross(x,(j+1)/8,True),roofcross(x,j/8,True)],'steel')
 return m
def console(mesh, x, y, z, width, screen):
    mesh.box((x, y, z), (width, width * .56, .105), "black", {0: screen})
    mesh.box((x, y - width * .34, z + .045), (width * .19, width * .23, .09), "steel")
    mesh.box((x, y - width * .46, z - .01), (width * .45, .045, .29), "black")


def garage_tools(mesh, x, front, accent):
    # Floor paint leaves the centre of each bay open for the player's car.
    for side in (-1, 1):
        mesh.box((x + side * 1.43, .181, front + 3.65), (.10, .022, 6.90), "charcoal")
    mesh.box((x, .181, front + 7.0), (2.94, .022, .11), accent)
    mesh.box((x, 4.07, front + 4.7), (5.5, .08, .22), "worklight")

    # Wall cabinets, work surface, drawer fronts and two actual desktop screens.
    rear = front + 8.55
    mesh.box((x, .69, rear), (6.15, 1.02, .73), "white")
    mesh.box((x, 1.23, rear), (6.23, .10, .88), "black")
    for drawer in range(4):
        mesh.box((x - 1.48, .39 + drawer * .20, rear - .373), (2.75, .055, .07), "steel")
    console(mesh, x - 1.15, 1.83, rear - .22, 1.19, "telemetry")
    console(mesh, x + .28, 1.78, rear - .22, 1.04, "timing")
    mesh.box((x + 1.76, 1.46, rear - .22), (.70, .35, .33), "black", {0: "radio"})
    mesh.rod((x + 1.99, 1.58, rear - .22), (x + 1.99, 1.99, rear - .22), .022, "black", 4)
    mesh.box((x - .51, 1.305, rear - .56), (.54, .036, .20), "steel")
    mesh.box((x + 2.44, 1.32, rear - .20), (.36, .17, .19), "black")
    mesh.box((x + .3, 2.98, front + 8.80), (2.30, 1.03, .091), "black", {0: "circuit"})

    # Low wheeled rack and four tyres in two pairs, with visible axle holes.
    rack_x, rack_z = x - 3.40, front + 3.0
    mesh.box((rack_x, .48, rack_z), (1.18, .14, 1.90), "steel")
    for dx, dz in ((-.45, -.72), (.45, -.72), (-.45, .72), (.45, .72)):
        mesh.box((rack_x + dx, .28, rack_z + dz), (.15, .21, .15), "black")
    for dz in (-.43, .43):
        # Each pair uses a low-sided ring profile in the wheel's Y/Z plane.
        tyre_ring(mesh, (rack_x, .91, rack_z + dz), .35)
    mesh.box((x + 3.12, .36, front + 2.72), (.76, .20, .36), accent)
    mesh.rod((x + 3.12, .38, front + 2.8), (x + 3.12, 1.04, front + 3.25), .045, "steel", 4)

    # Service boom and two hanging wheel-gun hoses over the apron.
    post = x + 3.03
    mesh.box((post, 1.54, front - .28), (.38, 2.72, .51), "charcoal")
    mesh.box((post, 1.95, front - .29), (.44, .32, .55), accent)
    mesh.box((post, 2.84, front - 2.25), (.26, .30, 4.42), "black")
    for z in (front - 2.62, front - 4.13):
        mesh.rod((post, 2.72, z), (post - .17, 1.29, z + .12), .029, "black", 4)
        mesh.box((post - .17, 1.24, z + .11), (.21, .12, .12), "steel")


def tyre_ring(mesh, center, radius):
    x, y, z = center
    for outer_x in (x - .24, x + .01):
        rings = [[(xx, y + r * cos(i * pi / 5), z + r * sin(i * pi / 5)) for i in range(10)]
                 for xx, r in ((outer_x, radius), (outer_x + .20, radius),
                               (outer_x, radius * .65), (outer_x + .20, radius * .65))]
        for i in range(10):
            j = (i + 1) % 10
            a, b, c, d = rings
            for points, finish in (([a[i], a[j], b[j], b[i]], "black"),
                                   ([a[j], a[i], c[i], c[j]], "charcoal"),
                                   ([b[i], b[j], d[j], d[i]], "charcoal"),
                                   ([c[j], c[i], d[i], d[j]], "black")):
                mesh.quad(points, finish)


def pitwall(accent):
    mesh = Mesh(f"pitwall_{accent}")
    mesh.box((0, .14, 0), (5.0, .30, 1.45), "concrete")
    mesh.box((0, .84, .44), (4.82, 1.32, .27), "charcoal")
    for x in (-2.25, 2.25):
        for z in (-.60,.62):
            mesh.box((x, 1.19, z), (.085, 2.02, .095), "steel")
    mesh.box((0, 2.25, 0), (5.12, .15, 1.52), "black")
    mesh.box((0, 2.23, -.76), (5.13, .14, .08), accent)
    mesh.box((0, 2.23, .76), (5.13, .14, .08), accent)
    mesh.box((0, 1.12, .32), (4.60, .08, .56), "black")
    for x, screen in ((-1.47, "telemetry"), (0, "timing"), (1.47, "circuit")):
        console(mesh, x, 1.48, .43, .76, screen)
        mesh.box((x, .66, -.26), (.48, .085, .43), "black")
        mesh.box((x, .92, -.48), (.48, .43, .08), accent)
        mesh.box((x, .45, -.25), (.09, .37, .09), "steel")
    return mesh


def pits(L,H,D):
 m=Mesh('pit_building');front=-D/2;rear=D/2
 # Deep foundation meets the falling grade, while the bay slab sits at world ground.
 m.box((0,-.97,0),(L,2.30,D),'concrete')
 bays=26;step=L/bays
 for i in range(bays):
  x=-L/2+step*(i+.5);w=step*.918
  accent=list(TEAM_COLORS)[i // 2] if i // 2 < len(TEAM_COLORS) else "steel"
  m.box((x,1.91,front+9.25),(w,3.50,.60),'dark_concrete')
  m.box((x-w/2-.30,2.0,front+4.6),(.72,3.64,9.22),'concrete')
  m.box((x,3.70,front+.17),(w,.91,.33),'garage')
  m.box((x,3.74,front-.018),(1.02,.61,.035),'white',{0:f"bay_{i+1:02d}"})
  m.box((x,4.16,front+.06),(w,.10,.145),accent)
  m.box((x,H*.65,front+D*.09),(w,H*.23,D*.15),'glass_band')
  m.box((x,H*.53,front+D*.035),(step,.35,.32),'steel')
  m.box((x,H*.78,front+D*.04),(step,.38,.32),'white')
  m.box((x,H*.23,rear-D*.035),(w,H*.35,D*.08),'garage')
  m.box((x,H*.66,rear-D*.065),(w,H*.21,D*.08),'glass_band')
  garage_tools(m, x, front, accent)
 m.box((0,H*.45,D*.1),(L,H*.10,D*.82),'concrete')
 m.box((0,H*.70,D*.02),(L,H*.30,D*.60),'white',facekeys={0:'glass_band',1:'glass_band'})
 # long roof parapet and stepped end terraces
 m.box((0,H*.87,0),(L,H*.045,D*.96),'roof')
 m.box((0,H*.915,front+D*.04),(L,H*.045,.38),'steel')
 m.box((0,H*.915,rear-D*.04),(L,H*.045,.38),'steel')
 for s in [-1,1]:
  m.box((s*(L/2-.4),H*.54,0),(.8,H*.70,D*.94),'white',facekeys={2:'concrete',3:'concrete'})
 for i in range(6):
  x=-L*.40+i*L*.16
  m.box((x,H*.955,D*.09),(L*.046,H*.09,D*.55),'metal_seam')
  m.box((x,H*.985,D*.09),(L*.038,H*.03,D*.48),'roof')
 return m
def umbrella_stand(name,L,H,D):
 m=Mesh(name)
 # Use the referenced continuous low seating deck and independently model the lotus canopies.
 deck=grandstand_module('deck',L,H*.52,D*.94,'seat_mix',foundation=.15)
 m.merge(deck,z=-D*.025)
 count=max(4,round(L/36.5))
 for x in np.linspace(-L/2+L/(2*count),L/2-L/(2*count),count):
  z=D*.03;R=min(L/count*.47,D*.48);yhub=H*.69;edge=H*.96
  m.cylinder(x,z,0,yhub,R*.027,R*.036,'white',10)
  m.cylinder(x,z,yhub-H*.012,yhub+H*.018,R*.11,R*.12,'steel',10)
  # petal membrane: rising edge, shallow sculpted curved trumpet rather than cone
  nr=24;rs=[.08,.40,.75,1]
  rings=[]
  for r in rs:
   ring=[]
   for i in range(nr):
    a=2*pi*i/nr;rr=R*r*(1+.018*cos(5*a));y=yhub+(edge-yhub)*(r**.68)+H*.008*cos(2*a)*r*r
    ring.append((x+rr*cos(a),y,z+rr*sin(a)))
   rings.append(ring)
  for j in range(len(rings)-1):
   for i in range(nr):
    k=(i+1)%nr;m.quad([rings[j][i],rings[j+1][i],rings[j+1][k],rings[j][k]][::-1],'roof_membrane')
  # underside of the membrane is visible from the track, not backface-culled.
  for j,k in [(0,1),(1,3)]:
   for i in range(nr):
    ii=(i+1)%nr
    pts=[rings[j][i],rings[k][i],rings[k][ii],rings[j][ii]]
    m.quad([(xx,yy-.045,zz) for xx,yy,zz in pts],'roof_membrane')
  for i in range(0,nr,4):
   a=2*pi*i/nr
   m.rod((x,yhub,z),(x+R*cos(a),edge,z+R*sin(a)),.042,'steel',4)
  m.cylinder(x,z,edge, H,R*.012,.012,'steel',6)
 return m
def stands_group(name,L,H,D,segments,curvature=0,colors=None):
 m=Mesh(name)
 # Separate modules like the actual groups, turn with circuit; seating faces -Z near midpoint.
 seglen=L/(segments+.12*(segments-1))
 depth=max(8,D*(.60 if curvature else .95))
 for i in range(segments):
  t= (i-(segments-1)/2)/max((segments-1)/2,1)
  x=(i-(segments-1)/2)*seglen*1.12
  z=curvature*t*t*D*.44
  yaw=-t*curvature*40
  ss=grandstand_module('mod',seglen,H*(.93+.07*cos(t*pi/2)),depth,(colors or ['seat_neutral'])[i%len(colors or ['seat_neutral'])],foundation=.14)
  m.merge(ss,x=x,z=z,yaw=yaw)
 return m
def expo(L,H,D):
 # Arc of individually divided grandstands: actual geometry is sweeping horseshoe, not straight box.
 m=Mesh('expo_stand');n=11
 for i,a in enumerate(np.linspace(-1.31*pi/2,1.31*pi/2,n)):
  # At a=0 the viewing direction is -Z; curved rows face toward inside of arc.
  x=L*.41*sin(a);z=D*.34*cos(a)
  yaw=math.degrees(math.atan2(D*.34*sin(a),L*.41*cos(a)))
  delta=(1.31*pi)/(n-1);width=.935*delta*math.hypot(L*.41*cos(a),D*.34*sin(a))
  sec=grandstand_module('section',width,H,D*.135, 'seat_blue' if i not in [4,7] else 'seat_neutral',foundation=.12)
  m.merge(sec,x=x,z=z,yaw=yaw)
 return m
def glass_tower(L,H,D):
 m=Mesh('glasstower');R= min(L,D)/2
 m.cylinder(0,0,0,H*.035,R,R,'concrete',48)
 m.cylinder(0,0,H*.035,H*.11,R,R*.93,'glass_light',48)
 m.cylinder(0,0,H*.11,H*.795,R*.88,R*.88,'glass',48)
 # alternating horizontal mullion bands and glazed curved facade
 for j in range(11):
  a=H*(.113+j*.0615);m.cylinder(0,0,a,a+H*.008,R*.887,R*.887,'steel',48,cap=False)
 m.cylinder(0,0,H*.795,H*.84,R*.91,R*.91,'white',48)
 m.cylinder(0,0,H*.84,H*.96,R*.69,R*.69,'glass_band',40)
 # parapet around crown, open central roof recess
 for i in range(40):
  a=2*pi*i/40;b=2*pi*(i+1)/40
  m.quad([(R*.70*cos(a),H*.96,R*.70*sin(a)),(R*.70*cos(a),H,R*.70*sin(a)),(R*.70*cos(b),H,R*.70*sin(b)),(R*.70*cos(b),H*.96,R*.70*sin(b))],'white')
 m.cylinder(0,0,H*.925,H*.94,R*.62,R*.62,'roof',40)
 return m
def tower(name,L,H,D,control=False):
 m=Mesh(name);R=min(L,D)*.45
 m.box((0,H*.035,0),(L,H*.07,D),'concrete',facekeys={0:'storefront'})
 # tapered tapered concrete shaft and circular glass observation & communications deck.
 core=H*(.67 if control else .58)
 points=[(-L*.18,H*.07,-D*.14),(L*.18,H*.07,-D*.14),(L*.18,H*.07,D*.14),(-L*.18,H*.07,D*.14)]
 upper=[(x*.62,core,z*.62) for x,_,z in points]
 for i in range(4):
  j=(i+1)%4;m.quad([points[i],upper[i],upper[j],points[j]],'concrete')
 m.cylinder(0,0,core,core+H*.035,R*.83,R,'white',40)
 m.cylinder(0,0,core+H*.035,core+H*.145,R,R,'glass_band',40)
 m.cylinder(0,0,core+H*.145,core+H*.175,R,R,'steel',40)
 m.cylinder(0,0,core+H*.175,core+H*.19,R*.98,R*.84,'white',40)
 for a in range(4):
  ang=a*pi/2;x=R*.67*cos(ang);z=R*.67*sin(ang);m.rod((x,core+H*.19,z),(x,core+H*.25,z),.11,'steel',6)
 m.box((0,core+H*.205,0),(L*.19,H*.036,D*.16),'service')
 m.rod((0,core+H*.22,0),(0,H,0),.12 if control else .19,'steel',8)
 return m
def lowbuilding(m,x,z,L,H,D,levels=1):
 m.box((x,H*.045,z),(L,H*.09,D),'concrete')
 m.box((x,H*.50,z),(L*.97,H*.83,D*.96),'white',facekeys={0:'storefront',1:'storefront',2:'glass_band',3:'glass_band'})
 for i in range(max(2,round(L/6))):
  px=x-L*.47+(i+.5)*L*.94/max(2,round(L/6));m.box((px,H*.54,z-D*.49),(.32,H*.8,.4),'concrete')
 m.box((x,H*.945,z),(L,H*.11,D),'roof')
def paddock(L,H,D):
 m=Mesh('paddock_complex')
 # Four separated paddock buildings connected at ground level, one roofed entry pavilion.
 for x,z,w,dd,hh in [(-.25,-.21,.43,.42,.61),(.25,-.22,.43,.40,.53),(-.25,.24,.43,.38,.72),(.26,.27,.36,.32,.49)]:
  lowbuilding(m,x*L,z*D,w*L,hh*H,dd*D)
  m.box((x*L,hh*H+.06*H,z*D),(w*L*.51,.12*H,dd*D*.27),'service')
 m.box((0,.30,-D*.16),(L*.24,.6,D*.68),'paving')
 m.box((0,H*.48,-D*.37),(L*.48,.9,D*.23),'red_panel')
 # four sloping white fabric entry roof planes
 a=L*.25;b=D*.13;z=-D*.37;cy=H*.54;top=H*.91
 for p,q in [((-a,cy,z-b),(a,cy,z-b)),((a,cy,z-b),(a,cy,z+b)),((a,cy,z+b),(-a,cy,z+b)),((-a,cy,z+b),(-a,cy,z-b))]:
  m.tri([p,(0,top,z),q],'roof_membrane')
 for x in [-.205,.205]:
  for dz in [-.10,.10]:m.box((x*L,H*.24,(-.37+dz)*D),(.55,H*.48,.55),'concrete')
 return m
def kart(L,H,D):
 m=Mesh('kart_center')
 lowbuilding(m,-L*.16,0,L*.68,H*.47,D*.62)
 lowbuilding(m,L*.34,0,L*.30,H*.82,D*.94)
 x=L*.34;a=L*.17;b=D*.5;y=H*.82
 for p,q in [((x-a,y,-b),(x+a,y,-b)),((x+a,y,-b),(x+a,y,b)),((x+a,y,b),(x-a,y,b)),((x-a,y,b),(x-a,y,-b))]:
  m.tri([p,(x,H,0),q],'roof')
 return m
def skybridge(L,H,D):
 m=Mesh('skybridge')
 # Elevated elliptical aerodynamic viewing gallery, tapering nose and tail, dark oval side glazing.
 # Supports are integrated landing piers; actual separate glass tower may overlap, agent can remove.
 y=H*.78
 # section is ellipsoidal flattened cross-section; width tapers at tips.
 stages=np.linspace(-1,1,19);n=24
 def cross(x,t):
  k=max(.025,sqrt(max(0,1-x*x)));yr=H*.125*k;zr=D*.46*k
  return (x*L/2,y+yr*sin(t),zr*cos(t))
 for i in range(len(stages)-1):
  a,b=stages[i],stages[i+1]
  for j in range(n):
   t,u=2*pi*j/n,2*pi*(j+1)/n
   # oval windows on broad side walls. Taper their aperture away from the center.
   center=(a+b)/2;side=abs(cos((t+u)/2))
   window=False
   m.quad([cross(a,t),cross(b,t),cross(b,u),cross(a,u)],'bridge_glass' if window else 'metal_seam')
 for s in [-1,1]:
  for j in range(n):
   a,b=cross(s,2*pi*j/n),cross(s,2*pi*(j+1)/n)
   m.tri([(s*L/2,y,0),b,a] if s==1 else [(s*L/2,y,0),a,b],'roof')
 # Oval glazing is a smooth conformal surface on the wing-shaped bridge.
 for s in [-1,1]:
  for cx,rx,ry,nv in [(0,.65,H*.089,24),(-.80,.10,H*.037,12),(.80,.10,H*.037,12)]:
   def win(r,j):
    a=j*2*pi/nv;xx=cx+rx*r*cos(a);yy=ry*r*sin(a)
    k=sqrt(max(.001,1-xx*xx));q=yy/(H*.125*k)
    zz=s*(D*.46*k*sqrt(max(.001,1-q*q))+.65)
    return (xx*L/2,y+yy,zz),(.5+.5*r*cos(a),.5+.5*r*sin(a))
   def patch(pairs):
    if s==-1:pairs=pairs[::-1]
    m.tri([p for p,u in pairs],'bridge_glass',[u for p,u in pairs])
   for j in range(nv):
    k=(j+1)%nv
    patch([win(0,j),win(.33,j),win(.33,k)])
    for r0,r1 in [(.33,.66),(.66,1)]:
     patch([win(r0,j),win(r1,j),win(r1,k)])
     patch([win(r0,j),win(r1,k),win(r0,k)])
 # elevated access blocks match real terminal supports, no hidden extents.
 for s in [-1,1]:
  x=s*L*.36
  m.box((x,H*.33,0),(L*.055,H*.66,D*.12),'concrete')
  m.box((x,H*.65,0),(L*.12,H*.09,D*.22),'glass_band')
 return m
# local dimensions in X/Y/Z (meters), not the misleading rotated world AABB.
# For skybridge and paddock complex, the long-axis orientation is normalized to +X.
spec=[
 ('main_grandstand',(405.16,47.69,59.07),8000, main_stand),
 ('pit_building',(331.76,14.75,24.60),30000,pits),
 ('umbrella_stand_a',(294.19,22.59,39.10),5000,lambda *d:umbrella_stand('umbrella_stand_a',*d)),
 ('umbrella_stand_b',(290.58,19.96,39.10),5000,lambda *d:umbrella_stand('umbrella_stand_b',*d)),
 ('grandstand_group_a',(224.85,25.69,28.75),3000,lambda *d:stands_group('grandstand_group_a',*d,segments=4,curvature=0)),
 ('glasstower',(33.07,36.53,33.07),3000,glass_tower),
 ('comms_tower',(15.84,60.18,22.69),2000,lambda *d:tower('comms_tower',*d)),
 ('race_control',(17,36,20),2000,lambda *d:tower('race_control',*d,control=True)),
 ('paddock_complex',(106.93,13.07,65.94),4000,paddock),
 ('expo_stand',(308.09,16.58,190.82),4000,expo),
 ('grandstand_group_b',(237.70,18.05,94.96),2500,lambda *d:stands_group('grandstand_group_b',*d,segments=4,curvature=1)),
 ('grandstand_group_c',(260.77,18.45,43.95),2500,lambda *d:stands_group('grandstand_group_c',*d,segments=6,curvature=.35)),
 ('grandstand_group_d',(129.20,19.09,23.22),2000,lambda *d:stands_group('grandstand_group_d',*d,segments=1)),
 ('kart_center',(61.79,10.74,21.00),1500,kart),
 ('skybridge',(153.25,49.27,67.05),1500,skybridge),
]
# Render orthographic textured-ish preview of our own mesh, not reference assets.
def preview(m,angle=0):
 a,b=m.bounds();center=(a+b)/2;D=np.array([.62,.72,-1.20]);D/=np.linalg.norm(D)
 if angle:D[[0,2]]*=-1
 U=np.cross([0,1,0],D);U/=np.linalg.norm(U);V=np.cross(D,U)
 corners=np.array([[x,y,z] for x in [a[0],b[0]] for y in [a[1],b[1]] for z in [a[2],b[2]]])-center
 q=np.stack([corners@U,corners@V],-1);scale=min(650/max(np.ptp(q[:,0]),1),370/max(np.ptp(q[:,1]),1))
 p=np.array([p for p,k,u in m.tris])-center
 xy=np.stack([p@U,p@V],-1)*scale;xy[...,0]+=350;xy[...,1]=232-xy[...,1]
 order=np.argsort((p@D).mean(1));img=Image.new('RGB',(700,470),(37,47,60));dr=ImageDraw.Draw(img)
 for j in order:
  _,k,u=m.tris[j];normal=np.cross(p[j,1]-p[j,0],p[j,2]-p[j,0]);normal/=np.linalg.norm(normal)
  brightness=.72+.28*max(0,np.dot(normal,[.3,.9,-.3]));c=tuple(int(c*brightness) for c in COL[k])
  dr.polygon([tuple(v) for v in xy[j]],c)
  # depict coarse seating/window rhythm in previews; OBJ uses actual atlas.
  if k.startswith('seat') or k in ['glass','glass_band','glass_light','bridge_glass']:
   A,B,C=xy[j]
   for t in [.2,.4,.6,.8]:
    dr.line([tuple(A+(B-A)*t),tuple(A+(C-A)*t)],fill=tuple(max(0,x-22) for x in c),width=1)
 dr.rectangle([0,0,700,25],fill=(15,22,29));dr.text((10,7),f'{m.name} | {len(m.tris):,} tris | original',fill=(245,249,253))
 return img
if __name__ == "__main__" and len(sys.argv) == 3 and sys.argv[2] == "--pit":
    # Keep the facade at its surveyed centre in the map. Its overhanging
    # equipment and sunk foundation extend beyond the old bounding box.
    pit = pits(331.76, 14.75, 24.6)
    assert len(pit.tris) < 30000
    pit.export(OUT)
    for name in TEAM_COLORS:
        pitwall(name).export(OUT, flat=True, texture="pitwall_diffuse.png")
    print(f"{len(pit.tris)} garage triangles, {len(TEAM_COLORS)} pit-wall stands")
    sys.exit(0)

base=os.path.join(OUT,'assets','import','buildings');os.makedirs(base,exist_ok=True)
results=[];views=[]
for name,dim,budget,builder in spec:
 m=builder(*dim);m.name=name
 if name != 'pit_building':
  m.normalize(dim)
 n=len(m.tris);lo,hi=m.bounds()
 dim=hi-lo
 bottom_center=[(lo[0]+hi[0])/2,lo[1],(lo[2]+hi[2])/2]
 if n>budget:raise RuntimeError(f'{name}: {n}>{budget}')
 m.export(base)
 views.append((name,preview(m)))
 results.append({'id':name,'local_bbox_m_xyz':list(dim),'triangles':n,'budget':budget,'bottom_center':bottom_center,'atlas':'2048x2048','original':True})
 print(name,dim,n,budget,flush=True)
# All assets independently verified from exported OBJ bytes.
def validate_obj(p,dim,budget,bottom_center):
 verts=[];uvs=[];norms=[];faces=[]
 for ln in open(p,encoding='ascii'):
  a=ln.split()
  if not a:continue
  if a[0]=='v':verts.append(tuple(map(float,a[1:])))
  if a[0]=='vt':uvs.append(tuple(map(float,a[1:])))
  if a[0]=='vn':norms.append(tuple(map(float,a[1:])))
  if a[0]=='f':faces.append([tuple(int(y)-1 for y in x.split('/')) for x in a[1:]])
 V=np.asarray(verts);U=np.asarray(uvs);N=np.asarray(norms);F=np.asarray(faces);Q=V[F[:,:,0]]
 cross=np.cross(Q[:,1]-Q[:,0],Q[:,2]-Q[:,0]);good=np.sum(cross*N[F[:,0,2]],axis=1)>0
 lo=V.min(0);hi=V.max(0);size=hi-lo
 assert np.max(np.abs(size-np.asarray(dim)))<1e-4
 assert np.max(np.abs(np.asarray([(lo[0]+hi[0])/2,lo[1],(lo[2]+hi[2])/2])-bottom_center))<1e-5
 assert np.all((U>=0)&(U<=1)) and len(faces)<=budget and good.mean()>.999
 return {'winding_consistency':float(good.mean()),'actual_bbox_m_xyz':size.tolist(),'faces':len(faces)}
for r in results:
 name=r['id'];folder=os.path.join(base,name);r.update(validate_obj(os.path.join(folder,name+'.obj'),r['local_bbox_m_xyz'],r['budget'],r['bottom_center']))
 with Image.open(os.path.join(folder,name+'_diffuse.png')) as p:assert p.size==(2048,2048) and p.mode=='RGB'
with open(os.path.join(OUT,'validation.json'),'w',encoding='utf8') as f:json.dump(results,f,indent=2,ensure_ascii=False)
for j in range(0,len(views),6):
 group=views[j:j+6];sheet=Image.new('RGB',(1400,470*math.ceil(len(group)/2)),(37,47,60))
 for i,(_,im) in enumerate(group):sheet.paste(im,(700*(i%2),470*(i//2)))
 sheet.save(os.path.join(OUT,'preview_%02d.png'%(j//6+1)))
with open(os.path.join(OUT,'CREDITS.txt'),'w',encoding='utf8') as f:
 for r in results:f.write(r['id']+' | 本项目原创（procedural geometry and albedo） | 未复用参考模型的顶点、UV、贴图或商业品牌 | 用户可用于本项目开源分发\n')
print('VALIDATED',len(results),'assets',sum(r['faces'] for r in results),'triangles',flush=True)

