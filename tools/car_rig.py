"""Bind the two licensed shells offline, in metres (+Z nose, +Y up)."""
import numpy as np
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components


def islands(pos, tri):
    # Weld only for connectivity. Preserve UV and normal seams in the output.
    _, ids = np.unique(pos.round(5), axis=0, return_inverse=True)
    ids = ids.ravel()
    t = ids[tri]
    edges = (t.ravel(), np.roll(t, 1, axis=1).ravel())
    count, labels = connected_components(coo_matrix((np.ones(t.size), edges),
                                         shape=(ids.max()+1,)*2), directed=False)
    groups = labels[t[:, 0]]
    for group in range(count):
        yield np.flatnonzero(groups == group)


def motion(lo, hi, concept):
    x,y,z = lo
    w,h,d = hi
    if w-x > 1 and y > (.71 if concept else .75) and d < -2:
        return 13  # upper rear flap only
    if concept and z > 2.30 and y > .20 and .45 < w-x < .6:
        return 14  # upper front pair
    if x*w <= 0 or z*d <= 0:
        return 0
    index = int(x>0) + 2*int(d<0)
    if concept and min(abs(x),abs(w)) > .55 and 1.3 < abs((z+d)/2) < 1.94 and h-y > .32:
        return 9+index  # non-rolling upright and brake duct
    if (.30 < w-x < .60 and max(abs(x),abs(w)) < .62 and
            .24 < y and h < .60 and 1.26 < abs((z+d)/2) < 1.86):
        return 5+index
    return 0


def bind(body, wheels, concept):
    # Preserve overall length. Blend wheelbase correction through the tub
    # and overhangs, leaving the cockpit and the flap hinges untouched.
    axle = 1.70 if concept else 1.80
    old = np.mean([abs(w["hub"][2]) for w in wheels])
    def align(p):
        z = abs(p[:,2])
        p[:,2] += np.sign(p[:,2])*(axle-old)*np.interp(z,[.85,old,2.08],[0,1,0])
    rig = []
    for pos,n,a,tri,mat in body:
        roles = np.zeros(len(tri),dtype=int)
        for group in islands(pos,tri):
            if not len(group): continue
            pts = pos[tri[group]].reshape(-1,3)
            roles[group] = motion(pts.min(0),pts.max(0),concept)
        align(pos)
        for role in np.unique(roles):
            indices, faces = np.unique(tri[roles==role],return_inverse=True)
            finish = mat
            attr = a[indices]
            if role == 14:
                # Repaint after splitting by kinematics. Splitting by paint
                # first would leave fragments of the movable flap behind.
                finish = 4
                attr[:,3:] = (pos[indices][:,[0,2]]+pos[indices,1:2]*[.47,.73])/.16
            rig.append((role,pos[indices],n[indices],attr,faces.reshape(-1,3),finish))
    for i,w in enumerate(wheels):
        w["hub"][:] = [(-.79 if i%2==0 else .79),w["radius"],axle if i<2 else -axle]
        for p,n,a,t,k in w["parts"]:
            if not concept and k==4:
                rig.append((9+i,p+w["hub"],n,a,t,k))
            else:
                rig.append((1+i,p,n,a,t,k))
    bound = {r for r,*_ in rig}
    if not set(range(14+int(concept))) <= bound:
        raise ValueError(f"Missing motion groups, got {bound}")
    # Source-specific checksums for complete flap islands. A partial
    # selection opens a hole in the wing even when total triangle count passes.
    expected = {13:512,14:1024} if concept else {13:1040}
    for role,count in expected.items():
        if sum(len(row[4]) for row in rig if row[0]==role)!=count:
            raise ValueError(f"Incomplete aero group {role}")
    return rig


def cockpit(material, concept):
    """Faceted carbon rim, shift paddles, controls and a seated driver."""
    centre = np.array([0.,.687 if concept else .612,.596])
    pts, normals, colours, faces = [], [], [], []
    dark, black, red, pearl = (37,40,47),(18,22,28),(183,24,39),(225,221,203)

    def oval(c, size, colour, sides=12, power=1.):
        start = len(pts)
        def curve(v):
            return np.sign(v)*abs(v)**power
        for j in range(7):
            b = np.pi*(j/6-.5)
            for i in range(sides):
                a = i*2*np.pi/sides
                u = np.array([np.cos(a)*np.cos(b),np.sin(b),np.sin(a)*np.cos(b)])
                pts.append(centre+c+curve(u)*size)
                n = np.sign(u)*abs(u)**(2-power)/size
                normals.append(n/np.linalg.norm(n))
                colours.append([*((np.array(colour)/255.)**2.2),0.,0.])
                if j:
                    k = start+j*sides+i
                    l = start+j*sides+(i+1)%sides
                    if j>1: faces.append((k-sides,k,l-sides))
                    if j<6: faces.append((k,l,l-sides))

    def finish(role):
        slab = (role,np.array(pts),np.array(normals),np.array(colours),np.array(faces),material)
        pts.clear(); normals.clear(); colours.clear(); faces.clear()
        return slab

    oval([0,0,0],[.126,.076,.022],dark,16,.28)
    oval([0,.012,-.024],[.065,.04,.004],black,12,.22)
    for s in (-1,1):
        oval([s*.127,0,0],[.021,.087,.024],black,12,.45)
        oval([s*.088,0,.031],[.028,.072,.009],pearl,8,.4)
        for j,col in enumerate([red,(39,161,192),(243,181,36)]):
            oval([s*.087,.051-j*.024,-.025],[.008,.008,.005],col,8)
        oval([s*.057,-.05,-.026],[.016,.016,.008],red,10,.5)
        oval([s*.057,-.05,-.035],[.003,.01,.002],pearl,6,.5)
        oval([s*.134,-.005,-.013],[.038,.059,.047],red,12,.74)
        oval([s*.13,-.008,-.055],[.025,.04,.008],black,10,.65)
        oval([s*.105,.009,-.038],[.017,.031,.019],pearl,10)
    yield finish(15)
    # Shoulder and collar. Sleeves pivot independently from the wheel.
    oval([0,-.153,-.375],[.174,.179,.104],red)
    oval([0,-.015,-.371],[.139,.041,.118],black)
    oval([0,0,.089],[.033,.033,.078],black)
    yield finish(0)
    # Both arms share two local +Z links. Their joints are 235 mm apart.
    centre = np.zeros(3)
    oval([0,0,.116],[.046,.046,.143],red,12,.68)
    oval([0,0,.196],[.044,.044,.026],pearl,10,.55)
    yield finish(17)
    oval([0,0,.119],[.053,.055,.15],red,12,.68)
    yield finish(18)
