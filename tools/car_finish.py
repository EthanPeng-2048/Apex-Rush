"""Procedural UV material definitions for the untextured 2025 mesh."""
import numpy as np
from PIL import Image


def formula_finish():
    def solid(rgb, roughness, metal=0):
        return Image.new("RGB", (1, 1), rgb), Image.new("RGB", (1, 1), (255, roughness, metal))

    # Twin pearl pinstripes taper into the dark dorsal panel and sidepods.
    z, x = np.mgrid[-1:1:1024j, -1:1:512j]
    edge = abs(x) - (.042 + .09 * np.exp(-((z + .21) / .29)**2))
    paint = np.full((*x.shape, 3), [188, 13, 34], dtype=np.uint8)
    paint[edge < 0] = [29, 34, 43]
    paint[abs(edge) < .009] = [236, 224, 194]
    paint[(abs(x) > .38 + .19*z) & (z < .22)] = [37, 40, 47]
    paint[(abs(x) > .38 + .19*z) & (z < .22) & (z > .18)] = [232, 92, 49]
    coat = Image.fromarray(paint), Image.new("RGB", (512, 1024), (255, 94, 24))

    y, x = np.mgrid[-1:1:512j, -1:1:512j]
    r = np.hypot(x, y)
    tyre = np.full((*x.shape, 3), [36, 37, 40], dtype=np.uint8)
    tyre[(r > .66) & (r < .90)] = [46, 46, 48]
    tyre[(abs(r-.864) < .012) | (abs(r-.697) < .005)] = [203, 143, 37]
    tyre[(abs(r-.78) < .032) & (np.cos(2*np.arctan2(x, y)) > .78) &
         (np.sin(66*np.arctan2(x, y)) > -.4)] = [189, 149, 66]
    # Wheel covers share the otherwise unused centre of the sidewall map.
    theta = np.arctan2(y, x)
    cover = r < .64
    tyre[cover] = [54, 57, 62]
    tyre[(r < .53) & (np.cos(36 * theta) > .72)] = [40, 42, 47]
    tyre[(abs(r - .54) < .009) | (abs(r - .165) < .01)] = [155, 157, 164]
    tyre[abs(r - .48) < .016] = [179, 24, 41]
    tyre[(abs(r - .235) < .02) & (np.cos(8 * theta) > .85)] = [188, 188, 185]
    tyre[r < .14] = [21, 23, 26]
    arm = np.full_like(tyre, [255, 204, 0])
    arm[cover] = [255, 105, 131]
    # Scrubbed rubber on the slick shoulders, softer variation on sidewalls.
    rng = np.random.default_rng(771)
    wear = rng.normal(0, 1, r.shape) * np.where(r > .90, 6, 2)
    wear += np.where(r > .90, 4*np.sin(theta*119) + 3*np.sin(theta*237), 0)
    tyre = np.clip(tyre.astype(float)+wear[...,None],0,255).astype(np.uint8)
    arm[...,1] = np.clip(arm[...,1].astype(float)-wear*1.8,0,255).astype(np.uint8)
    # Twill highlights alternate direction with the strand crossing.
    i, j = np.indices((256,256))
    x, y = i+j, i-j
    weave = np.where((x//8-y//8)%4 < 2, np.cos(x*np.pi/4), np.cos(y*np.pi/4))
    base = np.array([31,34,37])+weave[...,None]*5
    finish = np.zeros_like(base)
    finish[...,0] = 255
    finish[...,1] = 137+weave*26
    carbon = Image.fromarray(base.astype(np.uint8)), Image.fromarray(finish.astype(np.uint8))
    rubber = Image.fromarray(tyre), Image.fromarray(arm)
    alloy = solid((109, 114, 122), 123, 168)
    return [alloy, coat, rubber, solid((206, 209, 211), 114, 92),
            carbon, alloy, solid((56, 57, 60), 148, 92), coat]


def shade_body(parts):
    """Approximate static sky occlusion on the original vertices.

    Project area-weighted surface samples into small orthographic depth
    maps. Exclude moving wheels so no tyre shadows get baked into the car.
    Only tint diffuse vertex RGB. UVs, indices and material maps are intact.
    """
    pos = np.concatenate([p[0] for p in parts])
    normals = np.concatenate([p[1] for p in parts])
    triangles = np.concatenate([p[0][p[3]] for p in parts])
    a, b, c = triangles.transpose(1, 0, 2)
    area = np.linalg.norm(np.cross(b-a, c-a), axis=1)
    rng = np.random.default_rng(1827)
    faces = rng.choice(len(a), 180000, p=area/area.sum())
    u, v = rng.random((2, len(faces), 1))
    u, v = np.minimum(u, v), np.maximum(u, v)
    samples = a[faces]*u + b[faces]*(v-u) + c[faces]*(1-v)
    total = np.zeros(len(pos))
    blocked = np.zeros_like(total)
    for i in range(36):
        elevation = (i+.5)/36
        radius = np.sqrt(1-elevation**2)
        angle = i*2.39996323
        light = np.array([radius*np.cos(angle), elevation, radius*np.sin(angle)])
        side = np.array([-np.sin(angle), 0., np.cos(angle)])
        basis = np.stack([side, np.cross(light, side), light], axis=1)

        def project(points):
            q = points @ basis
            # 512 x 512, 15.625 mm per texel, covers the entire 5.3 m car.
            x, y = np.floor(q[:, :2]*64 + 256).astype(np.int32).T
            return y*512+x, q[:, 2]

        depth = np.full(512*512, -np.inf)
        pixels, z = project(samples)
        np.maximum.at(depth, pixels, z)
        weight = np.maximum(0., normals @ light)
        pixels, z = project(pos + normals*.014)
        total += weight
        blocked += weight * (depth[pixels] > z+.014)
    visibility = 1.-.63*blocked/np.maximum(total, 1.)
    for points, _, attrs, _, _ in parts:
        attrs[:, :3] *= visibility[:len(points), None]
        visibility = visibility[len(points):]


def helmet(material, concept):
    """Original closed racing helmet in the space under the halo, +Z forward."""
    # Rings follow the chin bar, visor lip, brow and crown. Duplicate only UV
    # seam vertices. Triangles at the poles use a single shared centre.
    rings = [(.00,.093,.097),(.035,.109,.137),(.091,.120,.145),
             (.10,.122,.151),(.159,.124,.150),(.172,.125,.143),
             (.215,.112,.120),(.249,.084,.086),(.271,.046,.046)]
    bottom = .716 if concept else .65
    centre = .182 if concept else .184
    segments = 24
    pts, norms, uv, faces = [], [], [], []
    for j,(h,w,d) in enumerate(rings):
        for i in range(segments+1):
            a = (i/segments-.5)*2*np.pi
            pts.append((w*np.sin(a), bottom+h, centre+d*np.cos(a)))
            norms.append((np.sin(a), (h-.129)/max(w,.04), np.cos(a)))
            uv.append((i/segments, h/.28))
            if j and i:
                k = len(pts)-1
                f = k-segments-1
                faces.extend([(f-1,f,k),(f-1,k,k-1)])
    for upper in (False, True):
        cap = len(pts)
        pts.append((0,bottom+(.28 if upper else 0),centre))
        norms.append((0,1 if upper else -1,0))
        uv.append((.5,float(upper)))
        start = (len(rings)-1)*(segments+1) if upper else 0
        for i in range(start,start+segments):
            faces.append((cap,i,i+1) if upper else (cap,i+1,i))
    normals = np.array(norms)
    normals /= np.linalg.norm(normals,axis=1,keepdims=True)
    v,u = np.mgrid[0:1:256j,0:1:512j]
    visor = (abs(u-.5)<.22)&(v>.352)&(v<.60)
    paint = np.full((*v.shape,3), [242,197,52], dtype=np.uint8)
    paint[(v<.28)|(abs(v-.70-.06*np.cos(4*u*np.pi))<.065)] = [27,37,57]
    paint[(abs(v-.295)<.018)|(v>.88)] = [218,60,32]
    paint[visor] = [18,30,43]
    paint[visor&(v>.515)] = [55,96,114]
    arm = np.full_like(paint,[255,91,28])
    arm[visor] = [255,50,128]
    attrs = np.column_stack((np.ones((len(pts),3)),uv))
    return ((np.array(pts),normals,attrs,np.array(faces),material),
            (Image.fromarray(paint),Image.fromarray(arm)))


def micro_normal(index, size):
    """Tangent-space relief from material-specific heights, not base colour."""
    from scipy.ndimage import gaussian_filter
    w,h = size
    rng = np.random.default_rng(1950+index)
    y,x = np.indices((h,w))
    grain = rng.standard_normal((h,w))
    if index == 4:  # crossing bundles of carbon fibres
        a,b = x+y,x-y
        height = np.where((a//8-b//8)%4 < 2, np.sin(a*np.pi/4), np.sin(b*np.pi/4))*.195
    elif index == 2:
        r = np.hypot(x/(w-1)-.5,y/(h-1)-.5)*2
        height = np.where(r>.64,.067,.016)*grain
        height += np.where(r<.54,.075*np.sin(36*np.arctan2(y-h/2,x-w/2)),0.)
        for radius in (.165,.54,.64,.697,.864):
            height += .26*np.exp(-((r-radius)/.008)**2)
    elif index in (1,7):
        height = gaussian_filter(grain,1.1,mode="wrap")*.058  # clearcoat
    elif index == 10:
        height = .105*grain+.09*np.sin(x*.71+.4*np.sin(.018*y))
    else:
        height = np.zeros_like(x,dtype=float)
    def derivative(axis):
        return .5*(np.roll(height,1,axis)-np.roll(height,-1,axis))
    n = np.stack([derivative(1),derivative(0),np.ones_like(height)],axis=-1)
    n /= np.linalg.norm(n,axis=-1,keepdims=True)
    return Image.fromarray(np.rint(128+127*n).astype(np.uint8))


def slick():
    rng = np.random.default_rng(489)
    y,x = np.indices((512,256))
    scuff = rng.normal(0,3,x.shape)+2*np.sin(x*.71+.4*np.sin(.018*y))
    scuff += 6*np.cos((x-128)/42)
    gray = np.clip(36+scuff,20,56)
    return (Image.fromarray(np.stack([gray,gray+1,gray+3],-1).astype(np.uint8)),
            Image.fromarray(np.stack([np.full_like(x,255),192-scuff,np.zeros_like(x)],-1).astype(np.uint8)))
