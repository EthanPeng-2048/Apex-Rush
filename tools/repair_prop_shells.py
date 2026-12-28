#!/usr/bin/env python3
"""把交付/生成的建筑薄壳封成水密网格。

    python tools/repair_prop_shells.py --check assets/maps/shanghai_intl/props
    python tools/repair_prop_shells.py --write assets/maps/shanghai_intl/props

为什么需要它：`mapconv` 对道具做水密检查（开放边 / 多于 2 面共用的边），不通过就拒绝
整张图、不生成 `.rushmap`。外包交付的 15 栋都是"薄壳"（屋面、座席、幕墙各自成片），
四周有自由边，于是整张图加载不了。

做四件事，只动拓扑、不动形体：
  1. **焊位置**：位置相同（1e-3）但索引不同的顶点合并——接缝不共用顶点是开放边的主因。
  2. **删重复面**：三个顶点集合相同的面只留一个（共面重叠面会让远处的面打架出闪）。
  3. **补边界环**：把只剩一个面用到的边串成闭环，用环心扇形三角化封上。
     封板 UV 一律指到图集里那块纯灰的空白区（`--cap-uv`），看起来就是素混凝土。
  4. **重算法线**：按面积加权求顶点法线，保证与绕序同向（引擎按绕序剔除）。

**绕序方向**：封板朝哪边不影响正确性——道具在引擎里已经按**双面**绘制
（`DrawMesh(..., twoSided=true)`），何况封板基本都在底部/背面。
"""
import argparse
import os
import sys
from collections import defaultdict

WELD_TOL = 1e-3
CAP_UV = (0.50, 0.20)   # 图集底部那块纯灰


def load_obj(path):
    verts, uvs, faces = [], [], []
    header = []          # 只有 mtllib 提到头部
    mat_of = []          # 每个面的材质（usemtl 原来夹在面之间，必须按面组保留）
    current = ""
    for line in open(path, encoding="utf-8", errors="replace"):
        if line.startswith("mtllib"):
            header.append(line.rstrip("\r\n"))
        elif line.startswith("usemtl"):
            current = line.split(None, 1)[1].strip() if len(line.split()) > 1 else ""
        if line.startswith("v "):
            verts.append([float(x) for x in line.split()[1:4]])
        elif line.startswith("vt "):
            uvs.append([float(x) for x in line.split()[1:3]])
        elif line.startswith("f "):
            corner = []
            for tok in line.split()[1:]:
                p = tok.split("/")
                vi = int(p[0]) - 1
                ti = int(p[1]) - 1 if len(p) > 1 and p[1] else -1
                corner.append((vi, ti))
            for k in range(1, len(corner) - 1):
                faces.append([corner[0], corner[k], corner[k + 1]])
                mat_of.append(current)
    return verts, uvs, faces, header, mat_of


def weld(verts):
    key, out = {}, [0] * len(verts)
    for i, p in enumerate(verts):
        k = (round(p[0] / WELD_TOL), round(p[1] / WELD_TOL), round(p[2] / WELD_TOL))
        out[i] = key.setdefault(k, i)
    return out


def edge_counts(faces):
    cnt = defaultdict(int)
    for f in faces:
        a, b, c = (f[0][0], f[1][0], f[2][0])
        for e in ((a, b), (b, c), (c, a)):
            cnt[tuple(sorted(e))] += 1
    return cnt


def boundary_loops(faces, nverts):
    """把只被一个面使用的边，按**有向**走法串成闭环。

    必须用有向边：薄壳相接处一个顶点上可能挂着 4 条以上边界边，按无向邻接追会分叉、
    漏掉整段（实测 `expo_stand` 漏 22 段、看台群漏 8–12 段）。按面遍历的方向走，
    每个边界顶点出度唯一，天然分解成互不相交的环。
    """
    undirected = edge_counts(faces)
    directed = defaultdict(int)
    for f in faces:
        a, b, c = (f[0][0], f[1][0], f[2][0])
        for e in ((a, b), (b, c), (c, a)):
            directed[e] += 1
    out = defaultdict(list)
    for (a, b), n in directed.items():
        if n == 1 and undirected[tuple(sorted((a, b)))] == 1:
            out[a].append(b)
    loops, orphan = [], 0
    seen = set()
    for start in list(out.keys()):
        if start in seen:
            continue
        loop = [start]
        seen.add(start)
        cur = start
        while True:
            nxt = out.get(cur)
            if not nxt:
                orphan += 1
                break
            nxt = nxt[0]
            if nxt == start:
                loops.append(loop)
                break
            if nxt in seen:
                orphan += 1
                break
            loop.append(nxt)
            seen.add(nxt)
            cur = nxt
    return loops, orphan


def repair(path, write, cap_uv, do_cap=True):
    verts, uvs, faces, header, mat_of = load_obj(path)
    remap = weld(verts)
    new_verts, pos_of = [], {}
    for i, p in enumerate(verts):
        j = remap[i]
        if j not in pos_of:
            pos_of[j] = len(new_verts)
            new_verts.append(p)
    vmap = {old: pos_of[remap[old]] for old in range(len(verts))}

    welded, welded_mat = [], []
    for fi, f in enumerate(faces):
        welded.append([(vmap[f[0][0]], f[0][1]), (vmap[f[1][0]], f[1][1]),
                       (vmap[f[2][0]], f[2][1])])
        welded_mat.append(mat_of[fi] if fi < len(mat_of) else "")

    # 删重复面（三角顶点集合相同）+ 退化面（某两边重合）
    seen, kept, kept_mat = set(), [], []
    dropped_dup = dropped_degen = 0
    for fi, f in enumerate(welded):
        tri = (f[0][0], f[1][0], f[2][0])
        if len(set(tri)) < 3:
            dropped_degen += 1
            continue
        k = tuple(sorted(tri))
        if k in seen:
            dropped_dup += 1
            continue
        seen.add(k)
        kept.append(f)
        kept_mat.append(welded_mat[fi])

    # 共面重合面去重：同法线 + 同平面偏移 + 同面积 + 同质心 = 同一块面被导出两次
    def face_key(face):
        ia, ib, ic = face[0][0], face[1][0], face[2][0]
        a, b, c = new_verts[ia], new_verts[ib], new_verts[ic]
        e1 = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
        e2 = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        n = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
             e1[0] * e2[1] - e1[1] * e2[0])
        L = (n[0] ** 2 + n[1] ** 2 + n[2] ** 2) ** 0.5
        if L < 1e-12:
            return None
        n = (n[0] / L, n[1] / L, n[2] / L)
        cx = (a[0] + b[0] + c[0]) / 3.0
        cy = (a[1] + b[1] + c[1]) / 3.0
        cz = (a[2] + b[2] + c[2]) / 3.0
        off = n[0] * cx + n[1] * cy + n[2] * cz
        return (round(n[0], 3), round(n[1], 3), round(n[2], 3), round(off, 3),
                round(L / 2.0, 3), round(cx, 2), round(cy, 2), round(cz, 2))

    plane_seen, deduped, deduped_mat = {}, [], []
    for fi, f in enumerate(kept):
        k = face_key(f)
        if k is not None and k in plane_seen:
            dropped_dup += 1
            continue
        if k is not None:
            plane_seen[k] = True
        deduped.append(f)
        deduped_mat.append(kept_mat[fi])
    kept, kept_mat = deduped, deduped_mat

    cnt_before = edge_counts(kept)
    open_before = sum(1 for n in cnt_before.values() if n == 1)
    dup_before = sum(1 for n in cnt_before.values() if n > 2)

    loops, orphan = boundary_loops(kept, len(new_verts))
    name = os.path.basename(path)
    print(f"{name:34} 顶点 {len(verts):6,}->{len(new_verts):6,}  面 {len(faces):6,}->{len(kept):6,}"
          f"  删重复 {dropped_dup:4,} 退化 {dropped_degen:3}  开放边 {open_before:5,}"
          f"  重复边 {dup_before:4}  闭环 {len(loops):3}  孤单 {orphan}")
    if not write:
        return open_before == 0 and dup_before == 0

    # 封板：按**连通分量**取质心，对每条开放边补一片反向扇形。
    #
    # 为什么不是"先把边界串成环再扇形三角化"：薄壳相接处一个顶点上会挂 4 条以上边界边，
    # 环追踪必然分叉漏段（实测 expo_stand 漏 22 段、看台群漏 8–12 段，main_grandstand
    # 封完仍剩 34 条开放边）。逐**边**补、共用同一质心，则每条开放边恰好被反向补一次，
    # 扇形之间的内部边自然成对配平，分叉也能封死。
    cap_uv_index = len(uvs)
    uvs_out = [list(u) for u in uvs] + [[cap_uv[0], cap_uv[1]]]
    if not do_cap:
        # 只焊位置 + 删重复面，不补面：补面在凹边界上会糊出大面积假面。
        # 开放边界交给双面绘制（见 rush-engine 的 Draw::twoSided）。
        loops, orphan, caps = [], 0, 0

    directed = defaultdict(int)
    undirected = defaultdict(int)
    for f in kept:
        a, b, c = (f[0][0], f[1][0], f[2][0])
        for e in ((a, b), (b, c), (c, a)):
            directed[e] += 1
            undirected[tuple(sorted(e))] += 1
    open_directed = [(a, b) for (a, b), n in directed.items()
                     if n == 1 and undirected[tuple(sorted((a, b)))] == 1]

    # 连通分量（按无向邻接）→ 每分量一个质心
    parent = {}

    def find(x):
        while parent.get(x, x) != x:
            parent[x] = parent.get(parent[x], parent[x])
            x = parent[x]
        return x

    def union(x, y):
        rx, ry = find(x), find(y)
        if rx != ry:
            parent[rx] = ry

    for a, b in open_directed:
        parent.setdefault(a, a)
        parent.setdefault(b, b)
        union(a, b)

    # **拆顶点**：一个顶点上挂几条边界出边，就复制成几个顶点，每条出边一个。
    # 不拆的话分叉处的扇形内部边会重复出现，封完仍不配平（实测 main_grandstand 剩 18 条）。
    out_edges = defaultdict(list)
    for a, b in open_directed:
        out_edges[a].append(b)
    for v, targets in out_edges.items():
        if len(targets) <= 1:
            continue
        for _ in range(len(targets) - 1):
            new_verts.append(list(new_verts[v]))
            targets_copy = targets
            clone = len(new_verts) - 1
            anchor = targets_copy.pop()
            for i, (a, b) in enumerate(open_directed):
                if a == v and b == anchor:
                    open_directed[i] = (clone, b)
                    break

    # 拆完每个顶点的边界出度都 ≤ 1，边界分解成互不相交的简单环
    succ = {}
    for a, b in open_directed:
        succ[a] = b
    comp_verts = defaultdict(list)
    for a, b in open_directed:
        comp_verts[find(a)].append(a)

    caps = 0
    for root, members in comp_verts.items():
        if len(members) < 3:
            continue
        cx = sum(new_verts[i][0] for i in members) / len(members)
        cy = sum(new_verts[i][1] for i in members) / len(members)
        cz = sum(new_verts[i][2] for i in members) / len(members)
        centroid = len(new_verts)
        new_verts.append([cx, cy, cz])
        for a in members:
            b = succ.get(a)
            if b is None:
                continue
            # 原面里是 a→b，封板必须走 b→a
            kept.append([(centroid, cap_uv_index), (b, cap_uv_index), (a, cap_uv_index)])
            kept_mat.append(kept_mat[0] if kept_mat else "")
            caps += 1
            caps += 1

    # 面积加权的顶点法线
    normals = [[0.0, 0.0, 0.0] for _ in new_verts]
    for f in kept:
        ia, ib, ic = f[0][0], f[1][0], f[2][0]
        a, b, c = new_verts[ia], new_verts[ib], new_verts[ic]
        e1 = [b[0] - a[0], b[1] - a[1], b[2] - a[2]]
        e2 = [c[0] - a[0], c[1] - a[1], c[2] - a[2]]
        n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
             e1[0] * e2[1] - e1[1] * e2[0]]
        for idx in (ia, ib, ic):
            normals[idx][0] += n[0]
            normals[idx][1] += n[1]
            normals[idx][2] += n[2]

    def unit(v):
        L = (v[0] ** 2 + v[1] ** 2 + v[2] ** 2) ** 0.5
        return [0.0, 1.0, 0.0] if L < 1e-12 else [v[0] / L, v[1] / L, v[2] / L]

    normals = [unit(n) for n in normals]

    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# repaired by tools/repair_prop_shells.py —— 焊位置/删重复面/封边界环\n")
        for h in header:
            f.write(h + "\n")
        for p in new_verts:
            f.write(f"v {p[0]:.4f} {p[1]:.4f} {p[2]:.4f}\n")
        for u in uvs_out:
            f.write(f"vt {u[0]:.5f} {u[1]:.5f}\n")
        for n in normals:
            f.write(f"vn {n[0]:.5f} {n[1]:.5f} {n[2]:.5f}\n")
        last_mat = None
        for fi, face in enumerate(kept):
            mat = kept_mat[fi] if fi < len(kept_mat) else ""
            if mat and mat != last_mat:
                f.write(f"usemtl {mat}\n")
                last_mat = mat
            # OBJ 索引是 1-based；内部 0-based，写出去必须 +1
            f.write("f " + " ".join(f"{v+1}/{t+1}/{v+1}" for v, t in face) + "\n")

    after = edge_counts(kept)
    print(f"{'':34} 封板 {caps:5,} 面  ->  开放边 {sum(1 for n in after.values() if n == 1):5,}"
          f"  重复边 {sum(1 for n in after.values() if n > 2):4}")
    return sum(1 for n in after.values() if n == 1) == 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--no-cap", action="store_true")
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()
    files = sorted(f for f in os.listdir(args.dir) if f.endswith(".obj"))
    bad = 0
    for f in files:
        if not repair(os.path.join(args.dir, f), args.write, CAP_UV, not args.no_cap):
            bad += 1
    print(f"\n{'仍不水密' if args.write else '不水密'}: {bad} / {len(files)}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

