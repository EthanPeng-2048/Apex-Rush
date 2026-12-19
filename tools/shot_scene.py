"""把 --dump-scene 导出的 OBJ 光栅化，用来在没有显示器时"看见"赛道几何。
为什么要有这个工具：路面走的是 unlit 顶点色（渲染端只加雾不打光），所以
"路面有折痕"这种真机反馈在无头环境里没有任何门禁能自证——门禁量的是高度
误差和法线夹角，量不出"看起来像折纸"。这里用与游戏**同一条顶点色**做无光照
光栅化（plus 一张打了光的对照图，专门放大几何折角），把画面摊到 PNG 上。
用法：
    python tools/shot_scene.py <scene.obj> <out.png> [--bank] [--lit]
        --bank  自动挑"倾角最陡的沥青区"作为取景点（不写就看全图俯视）
        --lit   叠加一盏方向光，几何折角会被放大（游戏里看不到，只用来判形）
"""
import sys
import numpy as np
from PIL import Image
ASPHALT = np.array([0.23, 0.24, 0.27])

def load_obj(path):
    verts, cols, faces, groups = [], [], [], []
    group = 0
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            if line.startswith("v "):
                p = line.split()
                verts.append((float(p[1]), float(p[2]), float(p[3])))
                if len(p) >= 7:
                    cols.append((float(p[4]), float(p[5]), float(p[6])))
                else:
                    cols.append((0.8, 0.8, 0.8))
            elif line.startswith("g "):
                group = int(line.split()[1].replace("draw", ""))
            elif line.startswith("f "):
                p = line.split()[1:]
                idx = [int(x.split("/")[0]) - 1 for x in p]
                faces.append(idx[:3])
                groups.append(group)
    V = np.array(verts, dtype=np.float64)
    C = np.array(cols, dtype=np.float64)
    F = np.array(faces, dtype=np.int64)
    G = np.array(groups, dtype=np.int64) if groups else np.zeros(len(F), dtype=np.int64)
    return V, C, F, G

def face_normals(V, F):
    a = V[F[:, 0]]
    b = V[F[:, 1]]
    c = V[F[:, 2]]
    n = np.cross(b - a, c - a)
    L = np.linalg.norm(n, axis=1)
    L[L < 1e-12] = 1.0
    return n / L[:, None]

def pick_bank_camera(V, F, C):
    """倾角最陡的沥青三角面 → 取景点（相机压低、朝路面方向看）。"""
    n = face_normals(V, F)
    cen = V[F].mean(axis=1)
    col = C[F].mean(axis=1)
    is_asphalt = np.linalg.norm(col - ASPHALT, axis=1) < 0.06
    if not is_asphalt.any():
        is_asphalt = np.linalg.norm(col - np.array([0.30, 0.36, 0.52]), axis=1) < 0.08
    bank = np.degrees(np.arccos(np.clip(np.abs(n[:, 1]), -1, 1)))
    score = np.where(is_asphalt, bank, -1.0)
    k = int(np.argmax(score))
    center = cen[k]
    # 局部切向：用附近沥青三角面中心的 PCA 第一主轴近似行车方向
    near = (is_asphalt & (np.linalg.norm(cen - center, axis=1) < 25.0))
    pts = cen[near] if near.sum() > 8 else cen[is_asphalt]
    p = pts - pts.mean(axis=0)
    w, vec = np.linalg.eigh(p.T @ p)
    fwd = vec[:, -1]
    fwd[1] = 0.0
    fwd /= max(np.linalg.norm(fwd), 1e-9)
    # 相机摆在弯外侧 18 m、路面上方 4 m，朝弯心方向斜看，正是"倾斜弯道"最显形的位置。
    # PCA 主轴的正负号是任意的：两个朝向都试，交给调用方挑"画出来东西多"的那个。
    right = np.cross([0, 1, 0], fwd)
    right /= max(np.linalg.norm(right), 1e-9)
    eye = center - fwd * 16.0 + np.array([0, 4.5, 0]) + right * 10.0 * np.sign(
        np.dot(center - pts.mean(axis=0), right) or 1.0)
    return eye, center, bank[k], fwd

def render(V, C, F, eye, target, w, h, lit):
    n = face_normals(V, F)
    up = np.array([0.0, 1.0, 0.0])
    fwd = target - eye
    fwd /= max(np.linalg.norm(fwd), 1e-9)
    right = np.cross(fwd, up)
    right /= max(np.linalg.norm(right), 1e-9)
    realup = np.cross(right, fwd)
    rel = V - eye
    xc = rel @ right
    yc = rel @ realup
    zc = rel @ fwd
    fov = np.radians(55.0)
    fl = 0.5 * h / np.tan(0.5 * fov)
    img = np.zeros((h, w, 3), dtype=np.float64)
    img[:] = np.array([0.52, 0.73, 0.90])          # 天空色（P4 渐变的中段）
    # 深度存**倒数**：屏幕空间的 1/z 线性可插值，z 不行。直接插值 z 会让大三角形
    # （地形 10 m 格子）在掠射角下抢到路面之前，看起来像 z-fighting。
    zbuf = np.full((h, w), -np.inf)
    tri = F
    z0, z1, z2 = zc[tri[:, 0]], zc[tri[:, 1]], zc[tri[:, 2]]
    keep = (z0 > 0.3) & (z1 > 0.3) & (z2 > 0.3)
    tri = tri[keep]
    z0, z1, z2 = z0[keep], z1[keep], z2[keep]
    sx = np.stack([fl * xc[tri[:, i]] / zc[tri[:, i]] + 0.5 * w for i in range(3)], axis=1)
    sy = np.stack([-fl * yc[tri[:, i]] / zc[tri[:, i]] + 0.5 * h for i in range(3)], axis=1)
    col = C[tri].mean(axis=1)
    flat = lit or ("--normals" in sys.argv)
    if "--normals" in sys.argv:
        # 法线当颜色：面片朝向一变就变色，几何折角在这里是**硬的色阶**。
        # 游戏里路面 unlit 看不到折角，这张图就是把折角放大到肉眼能读。
        gain = 1.0
        if "--gain" in sys.argv:
            gain = float(sys.argv[sys.argv.index("--gain") + 1])
        nn = n[keep]
        col = np.clip(0.5 + 0.5 * gain * (nn - np.array([0.0, 1.0, 0.0])), 0.0, 1.0)
    if lit:
        L = np.array([0.42, 0.78, 0.22])
        L /= np.linalg.norm(L)
        d = np.clip(np.abs(n[keep] @ L), 0.0, 1.0)
        col = col * (0.35 + 0.75 * d)[:, None]
    hits = 0
    for t in range(len(tri)):
        xs, ys = sx[t].copy(), sy[t].copy()
        x_lo = max(int(np.floor(xs.min())), 0)
        x_hi = min(int(np.ceil(xs.max())), w - 1)
        y_lo = max(int(np.floor(ys.min())), 0)
        y_hi = min(int(np.ceil(ys.max())), h - 1)
        if x_hi < x_lo or y_hi < y_lo:
            continue
        if (np.abs(sx[t]) > 4.0 * w).any() or (np.abs(sy[t]) > 4.0 * h).any():
            continue
        px = np.arange(x_lo, x_hi + 1) + 0.5
        py = np.arange(y_lo, y_hi + 1) + 0.5
        PX, PY = np.meshgrid(px, py)
        def edge(ax, ay, bx, by):
            return (bx - ax) * (PY - ay) - (by - ay) * (PX - ax)
        area = (xs[1] - xs[0]) * (ys[2] - ys[0]) - (xs[2] - xs[0]) * (ys[1] - ys[0])
        if abs(area) < 1e-9:
            continue
        flipped = area < 0.0
        if flipped:
            xs = xs[[0, 2, 1]]
            ys = ys[[0, 2, 1]]
            zs = np.array([z0[t], z2[t], z1[t]])
            z0[t], z1[t], z2[t] = zs[0], zs[1], zs[2]
            area = -area
        w0 = edge(xs[1], ys[1], xs[2], ys[2]) / area
        w1 = edge(xs[2], ys[2], xs[0], ys[0]) / area
        w2 = 1.0 - w0 - w1
        # 顶点顺序已经带着 z 一起换过了，重心坐标不用再换（换两次等于没换，
        # 而深度必须和顶点顺序一致，所以这里保持不动）。
        inside = (w0 >= -1e-6) & (w1 >= -1e-6) & (w2 >= -1e-6)
        if not inside.any():
            continue
        z = w0 * (1.0 / z0[t]) + w1 * (1.0 / z1[t]) + w2 * (1.0 / z2[t])
        sub = zbuf[y_lo:y_hi + 1, x_lo:x_hi + 1]
        hit = inside & (z > sub)
        if not hit.any():
            continue
        sub[hit] = z[hit]
        if flat:
            img[y_lo:y_hi + 1, x_lo:x_hi + 1][hit] = col[t]
        else:
            # 顶点色按重心坐标插值（游戏里就是逐顶点色插值），
            # 平铺一格色会把渐变误判成"折面"
            c3 = C[tri[t]]
            if flipped:
                c3 = c3[[0, 2, 1]]
            pix = (w0[hit][:, None] * c3[0] + w1[hit][:, None] * c3[1] +
                   w2[hit][:, None] * c3[2])
            img[y_lo:y_hi + 1, x_lo:x_hi + 1][hit] = pix
        hits += int(hit.sum())
    return np.clip(img, 0, 1), hits

def main():
    path = sys.argv[1]
    out = sys.argv[2]
    V, C, F, G = load_obj(path)
    if "--hide" in sys.argv:
        hide = int(sys.argv[sys.argv.index("--hide") + 1])
        keepf = G != hide
        remap = np.zeros(len(V), dtype=np.int64)
        remap[F[keepf].ravel()] = 1
        keepv = remap.astype(bool)
        idx = -np.ones(len(V), dtype=np.int64)
        idx[keepv] = np.arange(int(keepv.sum()))
        V = V[keepv]
        C = C[keepv]
        F = idx[F[keepf]]
        G = G[keepf]
        print(f"hid group {hide}: {len(F)} tris left")
    if "--groups" in sys.argv:
        rng = np.random.default_rng(7)
        pal = rng.random((int(G.max()) + 2, 3)) * 0.8 + 0.15
        cv = np.zeros_like(V)
        for f, gi in zip(F, G):
            cv[f] = pal[gi]
        C = cv
        print(f"groups: {len(np.unique(G))}, ids={np.unique(G)[:12]}")
    print(f"{len(V)} verts, {len(F)} tris, bbox {V.min(axis=0).round(1)} .. {V.max(axis=0).round(1)}")
    lit = "--lit" in sys.argv
    if "--eye" in sys.argv:
        i = sys.argv.index("--eye")
        eye = np.array([float(x) for x in sys.argv[i + 1].split(",")])
        j = sys.argv.index("--target")
        target = np.array([float(x) for x in sys.argv[j + 1].split(",")])
        img, hits = render(V, C, F, eye, target, 1100, 620, lit=lit)
        print(f"explicit camera: eye={eye} target={target} pixels={hits}")
        Image.fromarray((img * 255).astype(np.uint8)).save(out)
        print(f"wrote {out}")
        return
    if "--bank" in sys.argv:
        eye, target, slope, fwd = pick_bank_camera(V, F, C)
        best = None
        for sign in (1.0, -1.0):
            tgt = target + fwd * sign * 22.0
            img, hits = render(V, C, F, eye, tgt, 1100, 620, lit=lit)
            if best is None or hits > best[0]:
                best = (hits, img, tgt, sign)
        hits, img, target, sign = best
        print(f"bank camera: eye={eye.round(1)} target={target.round(1)} fwd_sign={sign:+.0f} "
              f"local bank={slope:.2f} deg, pixels={hits}")
    else:
        lo, hi = V.min(axis=0), V.max(axis=0)
        eye = np.array([lo[0] - 60.0, 240.0, lo[2] - 60.0])
        target = 0.5 * (lo + hi)
        target[1] = 0.0
        img, _ = render(V, C, F, eye, target, 1100, 620, lit=lit)
    Image.fromarray((img * 255).astype(np.uint8)).save(out)
    print(f"wrote {out}")

if __name__ == "__main__":
    main()
