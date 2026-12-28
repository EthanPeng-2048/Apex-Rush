"""Offline preview of the HUD top-down car diagram.

Renders the same normalized geometry as HudDrawCarDiagram so the silhouette can
be judged without a GPU window (the remote display session is down, the game
cannot create one).

Units: metres. y = 0 at the nose tip, y = 5.30 at the rear wing trailing edge.
x = 0 on the centreline; the widest point (front wing endplates) is +/-0.955.

Proportions come from the 2025 car asset: 5.300 m long, 1.909 m wide,
wheelbase 3.600 m, front tyre diameter 0.680 m, rear 0.754 m.
"""
from PIL import Image, ImageDraw

LEN = 5.30
HALF_W = 0.955
FRONT_AXLE_Y = 0.85
REAR_AXLE_Y = FRONT_AXLE_Y + 3.600
FRONT_TYRE = (0.680, 0.300)
REAR_TYRE = (0.754, 0.400)
FRONT_TRACK_X = 0.800
REAR_TRACK_X = 0.785

PPM = 104.0
PAD = 30
IMG_W = int(HALF_W * 2 * PPM) + PAD * 2
IMG_H = int(LEN * PPM) + PAD * 2

BODY = (58, 62, 70)
DARK = (28, 31, 36)
HALO = (96, 102, 112)


def X(m):
    return PAD + (m + HALF_W) * PPM


def Y(m):
    return PAD + m * PPM


def health(bad):
    """Same ramp as HudHealthColor: 0 damage = green, 1 = red."""
    stops = [(0.00, (58, 200, 96)), (0.45, (226, 208, 72)),
             (0.75, (232, 140, 48)), (1.00, (214, 56, 48))]
    for i in range(len(stops) - 1):
        a, ca = stops[i]
        b, cb = stops[i + 1]
        if bad <= b:
            t = (bad - a) / (b - a) if b > a else 0.0
            return tuple(int(ca[k] + (cb[k] - ca[k]) * t) for k in range(3))
    return stops[-1][1]


def taper(d, y0, y1, profile, fill, step=0.015):
    """Fill x in [-hw(y), +hw(y)] one thin slice at a time."""
    y = y0
    while y < y1 - 1e-6:
        yn = min(y + step, y1)
        hw = profile((y + yn) * 0.5)
        if hw > 0.001:
            d.rectangle([X(-hw), Y(y), X(hw), Y(yn)], fill=fill)
        y = yn


def lerp(pts):
    def f(y):
        if y <= pts[0][0]:
            return pts[0][1]
        for i in range(len(pts) - 1):
            (y0, w0), (y1, w1) = pts[i], pts[i + 1]
            if y <= y1:
                t = (y - y0) / (y1 - y0) if y1 > y0 else 0.0
                return w0 + (w1 - w0) * t
        return pts[-1][1]
    return f


def draw(d):
    fl = health(0.20)      # floor / monocoque stripe
    sp = health(0.15)      # sidepods
    fw = health(0.05)      # front wing
    rw = health(0.55)      # rear wing

    # --- sidepods first (widest body element after the wings)
    for s in (-1, 1):
        y = 1.92
        while y < 3.46 - 1e-6:
            yn = min(y + 0.015, 3.46)
            outer = lerp([(1.92, 0.26), (2.28, 0.50), (3.12, 0.48), (3.46, 0.26)])(y)
            xa, xb = sorted((X(s * 0.165), X(s * outer)))
            d.rectangle([xa, Y(y), xb, Y(yn)], fill=sp)
            y = yn

    # --- central floor / monocoque stripe (FL)
    taper(d, 0.72, 4.56, lerp([(0.72, 0.150), (2.20, 0.190),
                               (3.90, 0.160), (4.56, 0.105)]), fl)

    # --- nose cone, neutral, short so the body colour still reads up front
    taper(d, 0.10, 0.74, lerp([(0.10, 0.080), (0.74, 0.148)]), BODY)

    # --- engine cover: a darker shade of the floor colour, so the part colour
    #     stays legible instead of turning into a grey wedge at the back
    cover = tuple(int(c * 0.72) for c in fl)
    taper(d, 3.42, 4.56, lerp([(3.42, 0.155), (4.10, 0.115), (4.56, 0.070)]), cover)

    # --- cockpit opening + halo hoop
    d.rectangle([X(-0.135), Y(2.10), X(0.135), Y(2.62)], fill=DARK)
    d.rectangle([X(-0.200), Y(1.94), X(0.200), Y(2.10)], fill=HALO)
    d.rectangle([X(-0.055), Y(1.72), X(0.055), Y(1.94)], fill=HALO)

    # --- front wing + endplates (FW)
    d.rectangle([X(-HALF_W), Y(0.00), X(HALF_W), Y(0.075)], fill=fw)
    d.rectangle([X(-HALF_W), Y(0.00), X(-0.905), Y(0.185)], fill=DARK)
    d.rectangle([X(0.905), Y(0.00), X(HALF_W), Y(0.185)], fill=DARK)

    # --- rear wing: pylon + main plane + endplates (RW)
    d.rectangle([X(-0.045), Y(4.62), X(0.045), Y(5.06)], fill=DARK)
    d.rectangle([X(-0.505), Y(5.06), X(0.505), Y(5.24)], fill=rw)
    d.rectangle([X(-0.505), Y(5.06), X(-0.475), Y(5.30)], fill=DARK)
    d.rectangle([X(0.475), Y(5.06), X(0.505), Y(5.30)], fill=DARK)

    # --- suspension arms: thin links from the body out to each wheel, so the
    #     wheels read as part of the car instead of four floating blocks
    for (cx, cy), (tl, tw) in (((-FRONT_TRACK_X, FRONT_AXLE_Y), FRONT_TYRE),
                               ((FRONT_TRACK_X, FRONT_AXLE_Y), FRONT_TYRE),
                               ((-REAR_TRACK_X, REAR_AXLE_Y), REAR_TYRE),
                               ((REAR_TRACK_X, REAR_AXLE_Y), REAR_TYRE)):
        inner = 0.135 if cy < 2.0 else 0.115
        xa, xb = sorted((X(0.0), X(cx)))
        for dy in (-0.10, 0.10):
            d.rectangle([X(cx - (0 if cx > 0 else 0)) if False else
                         min(X(inner * (1 if cx > 0 else -1)), X(cx)),
                         Y(cy + dy) - 1.2,
                         max(X(inner * (1 if cx > 0 else -1)), X(cx)),
                         Y(cy + dy) + 1.2], fill=(74, 80, 92))

    # --- wheels (colour = wear), dark rim so they read as tyres
    for (cx, cy), (tl, tw), wear in (
            ((-FRONT_TRACK_X, FRONT_AXLE_Y), FRONT_TYRE, 0.10),
            ((FRONT_TRACK_X, FRONT_AXLE_Y), FRONT_TYRE, 0.38),
            ((-REAR_TRACK_X, REAR_AXLE_Y), REAR_TYRE, 0.82),
            ((REAR_TRACK_X, REAR_AXLE_Y), REAR_TYRE, 0.56)):
        hl, hw = tl / 2, tw / 2
        d.rectangle([X(cx - hw), Y(cy - hl), X(cx + hw), Y(cy + hl)], fill=health(wear))
        d.rectangle([X(cx - hw * 0.30), Y(cy - hl * 0.52),
                     X(cx + hw * 0.30), Y(cy + hl * 0.52)], fill=DARK)


img = Image.new("RGB", (IMG_W, IMG_H), (16, 18, 22))
draw(ImageDraw.Draw(img))
img = img.resize((IMG_W * 2, IMG_H * 2), Image.LANCZOS)
img.save("hud_car_preview.png")
print("wrote hud_car_preview.png", img.size)
