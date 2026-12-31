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
    rubber = Image.fromarray(tyre), Image.fromarray(arm)
    alloy = solid((109, 114, 122), 123, 168)
    return [alloy, coat, rubber, solid((206, 209, 211), 114, 92),
            solid((35, 38, 42), 145), alloy, solid((56, 57, 60), 148, 92), coat]
