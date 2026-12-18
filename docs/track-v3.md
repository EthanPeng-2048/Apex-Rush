# 赛道与地图模型 v3（规范）

状态：**已被 [track-v4.md](track-v4.md) 取代（历史文档）**。v3 的"具名断面 + 逐折点引用 + 一个样品混合"机制已判定为问题根源（护栏横穿路面、发车线折痕、T1 波纹三个症状共用一条根因），v4 不再保留该机制，也不做 v3 运行时兼容。本文只作为实现历史与门禁清单保留。  
关联：[track-v4.md](track-v4.md)（现行） · [architecture.md](architecture.md) · [history/kvrec-migration.md](history/kvrec-migration.md)

---

## 1. 为什么重做（场景变了）

v2 是为"玩具赛道 + 程序化树"设计的。现在目标变成**真实赛道导入**（上海：5.451 km / 16 弯 / 螺旋段带横坡 / 大面积蓝白沥青缓冲 / pit lane / 看台建筑群），判据不再是有没有现成代码可复用，而是：**未来加一层缓冲面、加一条走廊、换一个材质，要不要动核心？**

v2 的四个结构性问题，单独打补丁都治不好：

1. **几何双写**。`Track::BuildMesh` 与 `Track::BuildPhysics` 各自推算横向偏移（width / grass / gravel 各写一遍），改一处忘一处 = 视觉与碰撞漂移。这是最脆的一根弦。
2. **断面不可表达**。`WayPoint` 只有宽度 + 左右各 2 个缓冲宽度，没有横坡/路拱、没有沥青缓冲面、没有逐段材质；路缘石固定 0.8 m 红白，标线只有边线。
3. **概念分裂**。`decor`（硬编码树、只按尺寸分 2 个桶、>4.5k 棵会撞 raylib u16 索引上限）和 `buildings`（原型网格）是"往图里放东西"的两套实现；加第三种东西就得再开第三套。
4. **单体构建**。`BuildMesh` 300+ 行，每加一层（标线 / 护栏 / 沥青缓冲）都要改同一个函数。

**v2 数据不做运行时兼容**：`.rushmap` 本来不入库（gitignore）且只由 mapconv 生成，全部重烘焙；`mapconv --upgrade` 提供 v2 作者源的一次性迁移。运行时只认 v3。

## 2. 分层与所有权

```
┌───────────────────────────────────────────────────────────────┐
│ L3  src/game                                                  │
│     比赛规则 · 发车 · AI · HUD · 联机                          │
│     只调 Track 的查询面（进度/曲率/表面），不写任何几何          │
└──────────────────────────┬────────────────────────────────────┘
┌──────────────────────────▼────────────────────────────────────┐
│ L2  rush.engine.track（新模块）                                │
│     TrackModel（唯一几何真源）· 剖面求值 · 分层构建器           │
│     合并分块 · 走廊查询 · 环境应用                              │
├───────────────────────────────────────────────────────────────┤
│ L2  rush.engine.core    MapData v3 + IO + 作者源导入            │
│ L2  rush.engine.physics IPhysicsWorld（不变）                  │
│ L2  rush.engine.render  IRenderer + SetEnvironment（小幅扩）    │
└───────────────────────────────────────────────────────────────┘
┌───────────────────────────────────────────────────────────────┐
│ tools/mapconv   作者 CSV/OBJ → rushmap v3 · 往返校验 · upgrade   │
│ tools/mapimport 测绘数据（GeoJSON/KML）→ 作者 CSV               │
└───────────────────────────────────────────────────────────────┘
```

| 位置 | 职责 | 明确不做 |
|---|---|---|
| `rush.engine.core` | 地图数据模型、KVRec 读写、CSV/OBJ 导入 | 不碰渲染/物理句柄 |
| `rush.engine.track` | 采样后的 `TrackModel`、剖面求值、网格与碰撞构建、查询 | 不读游戏规则、不读赛季/UI |
| L3 `src/game` | 规则、AI、HUD、网络 | 不推算横向偏移、不建 mesh |
| `tools/*` | 作者源转换与校验 | 不 link 渲染后端 |

**Track 从 L3 迁到 L2**：几何构建是任何用这套引擎的游戏都要的能力，且需要无窗口可测（headless 门禁）。L3 保留规则层，用 `import rush.engine.track`。

## 3. 数据模型 v3（契约）

### 3.1 三张表 + 四个段

```cpp
// rush.engine.core
enum class SurfaceClass : uintptr_t { None, Road, Grass, Gravel, Wall };
// rush.engine.physics 里 `using SurfaceType = SurfaceClass;` —— 物理行为类只
// 有一个枚举一处定义，材质的 surface 字段就是它。

struct Material {                 // 材质 = 表面语义的唯一真源
    std::string id;               // "asphalt" / "kerb" / "asphalt_runoff" / "grass" / ...
    float friction = 0.9f;        // 物理：库仑摩擦
    float restitution = 0.f;
    float color[4] = {1,1,1,1};   // 渲染：顶点色
    float altColor[4] = {1,1,1,1};// 沿弧长交替的第二色（路缘红白、上海蓝白缓冲）
    float altPeriod = 0.f;        // 米，0 = 不交替
    SurfaceClass surface = SurfaceClass::Road;   // 物理行为类（摩擦之外的那部分语义）
};

struct ProfilePoint {             // 断面折线的一个折点
    float lateral = 0.f;          // 米，中线为 0；正方向 = Cross(up, forward)
                                  // （车头朝 +Z 时指向 +X，即车手的左手侧）
    float dh = 0.f;               // 米，相对中线平面（负 = 下沉；路拱/倾角靠它）
    int material = 0;             // Material 索引，作用于从该点向右那一段
};

struct CrossSection {             // 命名剖面，例如 "straight" / "bank8"
    std::string name;
    std::vector<ProfilePoint> points;   // 按 lateral 严格升序，点数 ≥ 2
};

struct CorridorSample {
    Vec3 position;
    int section = 0;              // CrossSection 索引；相邻样品不同 → 过渡插值（§4.3）
    // distance 不入盘：弧长由采样求出，派生数据不当第二份真源。
};

struct Zone   { ZoneKind kind; float startFrac, endFrac; };  // Drs / PitSpeed / Sector

struct Corridor {                 // 主赛道 / pit lane
    std::string name;
    std::vector<CorridorSample> samples;
    std::vector<Zone> zones;      // 语义区只挂在走廊上（[0] 的 Drs 即全局 DRS）
    bool closed = true;           // pit lane 是 open 走廊
    bool terrainBlend = true;     // false = 不参与地形混合（上跨桥/隧道）
};

struct Marking { MarkingKind kind; float startFrac, endFrac; float param0, param1; };
// MarkingKind: StartFinish（param0 宽, param1 长）/ DrsLine / SectorLine

struct BoxCollider { Vec3 center, halfExtents; };

struct PropProto {                // 程序化几何（builtin >= 0）或内嵌网格（builtin == -1）
    std::string name;
    int builtin = -1;             // 0 = tree
    std::vector<float> positions, normals, uvs;
    std::vector<uint8_t> colors;
    std::vector<uint32_t> indices;
    std::vector<uint8_t> textureBytes;      // 原样保存的压缩字节
    std::vector<BoxCollider> colliders;     // 仅持久化，运行时见 §12
};

struct PropInstance { int proto; Vec3 position; float yawDeg; float scale; };

struct Environment {
    float skyTop[3], skyBottom[3];
    float fogColor[3] = {0.6f, 0.7f, 0.8f};
    float fogDensity = 0.f;       // 0 = 无雾
    float sunDir[3] = {0.4f, 0.8f, 0.2f};
    float sunIntensity = 1.f;
    float ambient[3] = {0.30f, 0.33f, 0.37f};
};

struct MapData {
    std::string name;
    std::vector<Material> materials;      // 空 = 内置缺省表（DefaultMaterials 顺序即索引）
    std::vector<CrossSection> sections;
    std::vector<Corridor> corridors;      // [0] = 主赛道
    std::vector<Marking> markings;
    std::vector<PropProto> propProtos;
    std::vector<PropInstance> props;
    std::vector<float> gridX, gridZ, gridY;  // 地形高度柱（沿用 v2）
    Environment environment;
    bool hasEnvironment = false;          // 作者没写 environment.csv 时由渲染端兜底
    bool ok = false;
};

// 材质表：缺省表与运行时兜底读同一份；mapconv/构建器/校验器都走它。
std::vector<Material> DefaultMaterials();
const std::vector<Material>& MaterialTable(const MapData& map);

// 结构校验（作者源与写盘前的统一门禁）：材质索引、折点 lateral 升序、剖面/原型
// 引用、语义区与标线比例越界、内嵌网格索引越界、地形柱数量。
bool ValidateMap(const MapData& map, std::string& why);
```

查询面（给 L3）由 `Track` 本身提供（`corridorId` 默认 0），不另立 `TrackQuery`
类——P0 只有一个走廊，多出来的类只会让 L3 多跳一层。

```cpp
int   Track::SurfaceAt(const Vec3& worldPos, int corridorId = 0) const;  // 材质索引，-1 = 无
float Track::ProjectDistance(int corridorId, const Vec3& pos, float hint = -1.f) const;
Vec3  Track::PositionAt(int corridorId, float distance) const;
float Track::CurvatureAt(int corridorId, float distance) const;
bool  Track::InZone(ZoneKind kind, float distance, int corridorId = 0) const;
```

### 3.2 关键决定

| 决策 | 选择 | 理由 | 否决项 |
|---|---|---|---|
| 断面表达 | **折线 + 每段材质** | 路拱、沥青缓冲、抬高的路缘、护栏基座、堤坡是同一个机制；左右不对称天然成立 | 逐侧字段（v2 路线，每加一种面就加两个 float）；专用分层结构（要枚举所有层类型） |
| 材质 | **表 + 索引**（不再用枚举） | 物理摩擦、渲染颜色、L3 判罚读同一处，一处改全局一致 | 继续 `SurfaceType` 枚举 + 各处硬编码常量 |
| 剖面绑定 | **每样品可不同剖面 + 过渡插值** | 直道加宽、弯道加倾角只需换剖面引用 | 全走廊一个剖面（真实赛道表达不了）；逐样品存全部折点（数据爆炸） |
| 材质换色 | **altColor + altPeriod（沿弧长）** | 路缘红白、上海蓝白沥青缓冲是同一个机制；逐段存两份材质会把材质表撑爆 | 用两份材质 + 标线硬编码交替 |
| 物理行为类 | **Material.surface 直接复用 core 的 SurfaceClass** | 摩擦是连续量、碰撞语义是离散量，两者都需要；物理侧只 `using SurfaceType = SurfaceClass` | 物理另建一套枚举（迟早漂移） |
| 放置物 | **统一 props（原型 + 实例）** | 树/护栏条/标志/看台是同一件事 | `decor` + `buildings` 并存（v2） |
| 走廊 | **列表**，`[0]` 为主赛道 | pit lane 与主赛道同构，进度/查询按走廊 | 给 MapData 加"pitLane 字段"（第三样东西又要新字段） |
| v2 兼容 | **不保留**，mapconv `--upgrade` 迁移 | `.rushmap` 不入库，重烘焙零成本；双格式维护是纯负担 | 运行时读 v1/v2/v3 三态 |

## 4. 构建器：一份断面，两个消费者

### 4.1 同源原则（唯一几何真源）

```
MapData ──► Track（Resample 采样 + AlignProfiles 剖面求值）──┬──► BuildGeometry → MeshChunker → CreateMesh
                                                          └──► BuildCollision → CreateBody（静态斜盒）
```

**硬规则**：两个构建器只通过同一份"对齐剖面 + 剖面求值"取几何，禁止任何构建器自己推算横向偏移或高度。v2 的双写问题从结构上消失。

`AlignProfiles(corridor, sample)` 把相邻两个样品引用的剖面按**归一化横向参数**展开成
一一对应的点列（`latA/dhA` 是样品 i、`latB/dhB` 是样品 i+1，`material` 是段的材质）。
网格与碰撞都只读这一份。`--drive-test` 的断面门禁实测：平坦赛道 0.7 mm，带 8°
倾角的收紧螺旋段 2.0 cm（差值来自斜盒是平面矩形这一近似，见 §11）。

静态斜盒的取向由**每块子面自己**推出来（不是整段一个法线）：扭转大的段先按横向
切成若干块（`kSlabPlanarTwist`，网格用同一个规则），不然倾斜过渡处"顶点对、平面
不对"，射线高度会差几十厘米。

### 4.2 剖面求值

```cpp
struct ProfileHit {
    float height;    // 世界高度（含路拱、横坡）
    int material;    // 命中段材质
    float lateral;   // 裁剪后的横向偏移
    bool inside;     // false = 超出最外折点（无障碍区）
};

// TrackModel 成员
ProfileHit ProfileAt(const Corridor&, const CorridorSample&, float lateral) const;
Vec3       PointAt(const Corridor&, const CorridorSample&, float lateral, float heightOverride) const;
```

求值规则：折点之间线性插值、相邻样品之间线性插值（即双线性参考面）；超出首/末折点 =
`inside=false`（交给地形/护栏处理）。`ProfileAt` 求出的就是**参考面**，网格与碰撞用
平面斜盒逼近它，逼近误差由 §11 的门禁盯着。

段的材质取该段**起点**折点的 `material`，末折点的材质不参与求值（仍须是合法索引）。这样作者写的是"从这一点往右是什么面"，与草图的读法一致。
### 4.3 剖面过渡

相邻样品剖面不同时（直道→弯道），按**归一化横向参数**插值：`l ∈ [0,1]` 映射到两剖面各自的折线，再按 `l` 线性混合 `lateral/dh`。材质不混——两份剖面在该段材质不同时，取 `|lateral|` 更靠外的那一份（过渡带里不会冒出第三种颜色）。

**绕序是硬规则**：所有四边形按"几何法线 = 传入的着色法线"发三角形（路面这类水平面从**上方**看必须是正面）。rlgl 初始化就开着背面剔除（`glEnable(GL_CULL_FACE)`），绕序反了的后果是整片路面在真机上消失，而 headless 一切正常：导出 OBJ 有面、物理照常能开、断面门禁全绿。这条规则由 `--drive-test` 的绕序门禁盯着（§11），`PushQuad` 的注释里也写了为什么不能按 `(a,b,c)` 顺手发。

**采样间距按曲率自适应**：弦高目标 1 cm（`step = 2*sqrt(2*R*sagitta)`，下限 1.5 m、上限 4 m）。固定 4 m 在 R=45 m 的弯上弦高 4.5 cm、每 4 m 拐 5°，真机上两侧路肩就是肉眼可见的锯齿；门禁 `section: polyline is smooth enough` 盯相邻样品转角 ≤ 4°。间距因此不再均匀——`FindSample` 是二分（按 `samples[].distance`），任何"按 `d / spacing` 取下标"的写法都会在弯道错位。

**地形只许待在路面底下**：地形高度 = 走廊剖面底下 10 cm 的薄壳，向外 30 m 平滑过渡到作者地形高度柱（`Track::TerrainHeightAt`，渲染构建器与门禁读同一份）。取高度时**必须对所有覆盖该点的走廊剖面取最低**，不能只跟"最近样品"——相邻样品的剖面是混合的，两条走廊也可以并排而高度不同（pit 末端旁边就是主赛道缓冲带，差 13 cm）。拿中线高度、或只跟一个样品，都会得到一圈咬进路肩的绿色三角齿，而这在 headless 里完全看不出来。

**归一化必须以中线为锚**：`lateral = 0` 恒对应 `l = 0.5`，左右两侧各自线性映射到
`[0,0.5]`/`[0.5,1]`。按 `[min,max]` 整体归一化在左右缓冲带不对称时会把中线推走
（上海和测试赛道都不对称），过渡带里的路面会整体侧移。

**剖面切换只发生在折点上，混合跨度是一个样品（4 m）**。所以带宽/倾角的变化要靠
作者源"加密"表达，不能把 20 m 的差异塞进一个交界：测试赛道按 20 m 加密、每个节点
一个剖面（等价于 v2 的逐样品带宽插值），上海雏形按路段给剖面（螺旋段内部是同一份
剖面，只有进出弯的交界处过渡）。

### 4.4 构建器清单（每个都是小函数，`BuildMesh` 不再存在）

| 构建器 | 输入 | 产出 |
|---|---|---|
| 条带（`BuildGeometry`） | 相邻折点对 × 材质 | 顶点色网格；路拱/倾角/沥青缓冲/草地/砂石全靠材质参数区分，颜色按 `altColor/altPeriod` 沿弧长交替 |
| 护栏（同上） | 材质 `surface == Wall` 的剖面段 | 竖面 + 顶盖网格；碰撞是竖直斜盒（墙高 1.2 m，横跨 = 剖面里那一段的宽度） |
| 标线（同上） | `Marking` 列表 | 起跑格 / DRS 线 / 分段线（顶点色网格，与路面同一个 mesh 流） |
| 地形（同上） | 高度柱 + 走廊混合 | 走廊 62–115 m 内贴合路面高度，远处回到作者地形 |
| props（同上） | `PropProto.builtin == 0` 或内嵌网格 | 树 / 内嵌网格（yaw+scale 烘进顶点，每原型一张贴图） |
| `ApplyEnvironment` | `MapData.environment` | **P5**：`IRenderer::SetEnvironment`（渐变天空 / 雾 / 光照） |

护栏不走单独的"barrier 段列表"：它就是一个 `wall` 材质的剖面段，所以"从这里往外
是护栏"和"从这里往外是砂石"是同一句话。

查询面见 §3.1（`Track` 直接实现，`corridorId` 默认 0）。

### 4.5 线程切分（沿用 v2 的两段式）

`TrackModel` 构建后**只读** → 碰撞构建可在后台线程（私有 `IPhysicsWorld`），网格构建在主线程（`IRenderer` 非线程安全）。接口保持 `BuildOffline(world)` / `BuildMeshes(renderer)` 的语义，但内部走新构建器。

## 5. 合并分块（MeshChunker）

```cpp
class MeshChunker {          // rush.engine.track
    uint32_t Push(const Vec3& p, const Vec3& n, float u, float v, const Color& c); // 返回块内索引
    void PushTriangle(uint32_t a, uint32_t b, uint32_t c);   // 相对当前块
    bool WouldOverflow(size_t extra) const;   // 写一整个图元前问一次
    std::vector<MeshData> Flush();            // 每块 ≤ 60000 顶点（raylib u16 索引上限余量）
};
```

**所有**大网格（分层条带、props 合并、树）统一走它。这直接修掉 v2 的两处隐患：树只按尺寸分 2 个桶（>4.5k 棵静默截断）、建筑的分桶是手写的。分块是机制，不再是个别构建器的自觉。

## 6. 走廊：pit lane 与多层道路

（P3 已实现，下面是落地后的写法与决定。）

- **pit lane = 走廊**（`corridors[1]`）：独立样条 + 独立剖面 + `Zone{PitSpeed}` 区。可驶入、可判限速；进出口与主赛道之间用 `Marking`（融合线）+ pit 建筑 props 表达。**可驶入不是特判**：主赛道在同一段弧长上换用裁边剖面（上海夹具里是 `straight_pit`，把左外侧的缓冲带与草地让出去），pit 剖面正好覆盖让步出来的那条带，两条走廊**边对边**相接。作者源因此只描述几何，运行时不认识"pit 入口"这个特殊位置。
- **多层道路**：`Corridor.terrainBlend=false` 的走廊段不参与地形混合（桥面/隧道）；桥体外观是 prop（桥体原型），物理块仍按走廊剖面生成，上下两层走廊互不干扰。作者源用 `track.csv` 第 7 列 `terrain_blend` 表达，二进制段 `blend` 已在 P0a 落盘。
- **进度归属（P3 决定）**：**比赛进度永远取主走廊的投影，pit 内也一样**。`ProjectDistance(0, pos, hint)` 在 pit 里依然单调前进（pit 与主赛道平行，投影点垂足唯一），所以车在 pit 里不丢进度、名次不乱。
  - 为什么不做"按走廊分段进度"：那需要在作者源里维护 pit 进出口与主赛道弧长的对应关系，并把圈速、名次、复活点全部改成两段式；而 pit 与主赛道并排时，主走廊投影本来就正确。多一个真源，多一类对不上的 bug。
  - 车在哪条走廊由 `Track::CorridorIdAt(pos)` 给出（多层时按"与该层剖面表面的高度差最小"分层，并排共面时退化为比横向偏移）。L3 判限速用 `CorridorIdAt` + `InZone(PitSpeed, d, corridorId)`。
  - `hint` 必须一帧一帧传下去（上一帧的进度）：不给 hint 是全量扫描，给了 hint 只在 ±20 m 窗口里找。
- **进度精度**：`ProjectDistance` 先找最近样品，再投影到相邻线段上取插值弧长（闭环的收尾段按走廊总长插值）。只返回最近样品的距离会把进度量化到采样间距（4 m）——80 m/s 下就是 50 ms 的圈速误差。门禁 `section: progress projection is sub-metre` 实测 ≤ 0.25 m。

## 7. 表面语义扩展点（不做模拟，只留接口）

- **track limits**：`SurfaceAt` 已给出每点材质与横向偏移，L3 判"四轮出白线"不需要引擎改一行。
- **颠簸**：`CrossSection` 可选 `bumpAmplitude`（沿弧长低频噪声位移），网格与物理从同一份求值生成 → 不会出现"看着颠、开着不颠"。**不做真实测绘颠簸导入**。
- **橡胶线 / 脏线**：不做（需要轮胎-路面状态耦合，属于过度设计；见 §13）。

## 8. 环境

`Environment` 存在地图里（一条赛道一种天光），两个消费方：

- `IRenderer::SetEnvironment(const Environment&)`（新增）：raylib 后端实现天空渐变清屏 + 雾 + 方向光；null 后端忽略；车身 lit shader 的 `ambient/lightDir/lightColor` 从同一份数据取（现在硬编码在 shader 里）。
- `MapData.environment` 由 mapconv 从 `environment.csv` 读（`key, value[,value,value]` 行）；`hasEnvironment=false`（作者没写这个文件）时渲染端用内置天色，不拿全零当"黑天"。

## 9. 工具链

### 9.1 作者源布局（替代 v2）

```
assets/maps/<map>/
  track.csv        # x, z, y, profile[, corridor[, closed[, terrain_blend]]]
                   # corridor 缺省 = main，closed 缺省 = 1，terrain_blend 缺省 = 1
                   # 闭合由 closed 表达：**末点不要再写一遍首点**。两套写法引擎都吃，
                   # 但只该有一种——重复写会让"首尾相距一格"看起来像没接上。
  sections.csv     # profile_name, lateral, dh, material(id)
  materials.csv    # id, friction, restitution, r,g,b,a[, alt_period, alt_r..alt_a, surface]
  markings.csv     # kind, start_frac, end_frac, param0, param1
  props.csv        # proto, x, z, y, yaw_deg, scale           proto=tree 或 props/<proto>.obj
  props/<name>.obj # 内嵌网格原型（+ .mtl / .png / .colliders.csv）
  zones.csv        # kind, start_frac, end_frac[, corridor]    kind: drs/pit_speed/sector
  environment.csv  # key, value[, value, value]
  terrain.csv      # x, z, y  高度柱。没写就没有地形网格，赛道之外是虚空
```

约定：`sections.csv` 的 `material` 写 **id**（不是下标），由导入器解析成索引；
`materials.csv` **按 id 覆盖/追加**内置缺省表，所以作者可以只写要改的那几行，也可以
整表照抄。`track.csv` 里同一条走廊的行必须连续；`corridors[0]` 必须是主赛道。
剖面名**不要用纯数字**：v2/v3 行靠第 4 列是不是数字来区分（`--upgrade` 要读得懂老目录）。

**剖面尽量密**：两份剖面的混合只跨一个样品跨度（4 m）。带宽/倾角要渐进变化就用
中间剖面表达（`tools/make_test_track.py` 沿中心线每 20 m 生成一份断面），否则交界处
会变成"4 m 内收窄 20 m"的扭面——视觉像被拧了一下，斜盒也追不上。

### 9.2 mapconv（扩展现有）

| 子命令 | 作用 |
|---|---|
| `mapconv <dir> <out>` | 作者源 → v3。转换前跑结构校验，写完再读回**逐段逐字段**比对（材质/剖面/走廊/标线/props/环境/地形/v2 镜像） |
| `mapconv --verify <dir>` | 只校验作者源，不产出文件（改图后先跑它） |
| `mapconv --upgrade <dir>` | v2 作者源 → v3：`width/grass/gravel` 合成三段剖面；`decor` → tree props；`buildings` → 内嵌网格 props。**P2 实现**（要它先有 v3 运行时） |
| `mapconv --preview <dir> <out.svg>` | 俯视图：中线、剖面外沿、标线、实例位置、走廊重叠检查（无窗口目检）。**已实现**（P4 前半）。画的是**作者折线**（不是重采样后的样条），闭环走廊画 n+1 个顶点把收尾段闭上 |

校验（错误级，`ValidateMap`）：材质 id 为空/重复、剖面折点未按 lateral 严格升序、
`profile` 引用不存在、标线/语义区比例越界或倒置、内嵌网格索引越界、地形柱数量不符。

### 9.3 mapimport（已实现）

`mapimport <in.geojson|in.kml> <out_dir> [--tolerance m] [--step m] [--profile name]`

1. 读文件里**所有**坐标环（GeoJSON LineString/MultiLineString、或 KML `<coordinates>`），取最长的一条当赛道——KML 里通常还带着 pit lane、缓冲区、看台轮廓。
2. 经纬度 → 本地米：以首点为原点的等距圆柱投影（确定性，几公里内漂移远小于 1 m）。文件里已经是米的投影坐标时不要用它。
3. Douglas-Peucker（`--tolerance`，缺省 1.5 m）：保留下来的折点**就是**作者源折点，所以作者看到的位置误差就是赛道的位置误差。90° 弯不会被拉直：DP 递归看的是弓高，弓高超过容差就保留点。
4. 长段切分（`--step`，缺省 50 m）：DP 很乐意把 700 m 直道留成两个折点，但引擎是"一个折点段一个剖面"，折点太稀，作者就没地方挂倾角/宽度变化。共线补点几何上不花钱。
5. 写 `track.csv`（profile 名可 `--profile`）、默认 `sections.csv` / `materials.csv`，目录可直接 `mapconv`。闭合由首尾点距 <5 m 判定并去掉重复点。

**导入只给中线。** 断面（宽度/倾角/缓冲/路缘）和语义区（DRS/pit 限速）要作者填——真实赛道这些数据不在几何文件里。导入的图跑 `mapconv --verify` 通过、断面连续性门禁 0 失败，说明中线与剖面自洽。

## 10. 迁移（v2 → v3）

`.rushmap` 不入库且只由 mapconv 产出 → **运行时只读 v3，不保留 v2 读路径**。

1. `mapconv --upgrade assets/maps/<map>` 生成 v3 作者源（现有 `buildings.csv`/`buildings/*.obj` 由 upgrade 原样搬运）。
2. `mapconv` 重烘焙。
3. 内嵌建筑管线（OBJ/MTL、贴图字节、colliders 持久化、60k 分桶）**原样保留**，只是挂到 props 段下，字段与语义不变。

迁移期（v3 数据层落地、L2 构建器未切换）的临时状态，明确写在这里以免被当成设计：
`.rushmap` 同时写 v3 段与 v2 镜像（`centerline`/`decor`/`buildings`/`drsZones`），
运行时仍读 v2 镜像。L2 切换那一步把镜像写路径、v2 MapData 字段与 v2 作者源读路径
一起删掉，`--upgrade` 在那之前没有意义（没有消费者）。

## 11. 门禁与测试

| 门禁 | 内容 |
|---|---|
| `mapconv` 往返 | 全部段写入→读回逐项比对（已实现：材质/剖面/走廊/标线/props/环境/地形/v2 镜像） |
| `mapconv --verify` | 作者源结构校验（已实现，`ValidateMap`） |
| `mapimport` 往返（已实现） | 把上海夹具的主中线导成 GeoJSON 再导入：124 点 → 63 折点、长度 2314→2312 m、闭合识别正确；产物 `mapconv --verify` 绿、烘焙后 `--drive-test --map import_demo` 0 failures（含断面连续性门禁） |
| `mapconv --preview`（已实现） | 确定性 SVG（无时间戳/无随机数，连跑两次字节相同）：中线 + 剖面左右外沿（按剖面的真实左右区间，不是对称带宽）+ 标线 + props；重叠检查 = 「某条走廊的中线落进另一条走廊的剖面带且高度对得上」。上海夹具 0 / test_circuit 0；退出码非 0 表示有重叠 |
| `--drive-test: 三角形绕序`（已实现） | 从 `NullBackend` 收回上传过的网格，逐三角形检查：水平面几何法线必须朝上（正面朝上）、树干竖直面必须背离树心。用内存里的小地图（带地形柱与一棵程序化树），有条件门槛防止空转。背景：v3 的条带/标线/地形曾经整片内翻，真机上路面、看台、树干全被剔除 |
| `mixins` / `mapconv --verify: prop 绕序`（已实现） | 内嵌网格的有符号体积为负＝内外翻，硬失败并指出是哪个 proto（负数只有闭合网格才有意义，开放的薄片体积为 0 不误报） |
| `--drive-test: 地形覆盖`（已实现） | 沿走廊每 4 个样品、横向每 2 m 取点：地形高度必须低于路面（实测薄壳恒 10 cm、0 穿透），走廊外沿正外侧不许出现悬崖。上海夹具 5459 点、test_circuit 7776 点 |
| `--drive-test: 折线平滑度`（已实现） | 相邻样品转角 ≤ 4°（实测 test_circuit 2.60°、上海 2.57°；固定 4 m 间距时是 5° 以上，路肩肉眼可见锯齿） |
| `--drive-test: 闭环收尾段`（已实现） | 最后样品与 `samples[0]` 的中点打射线必须命中：作者源不重复写首点，闭合靠 `closed`，这一段要是没建碰撞体，赛车会在起终点掉进 4 m 的沟里，而按 10 m 步长扫中线的门禁照样全绿 |
| `--drive-test: 进度精度`（已实现） | 沿主中线每 1 m 取点回投，`ProjectDistance` 的误差 ≤ 0.25 m（实测 0.1 m 量级）；量化回 4 m 采样间距会立刻失败 |
| `--drive-test: 断面连续性`（已实现） | 沿主走廊每 10 m、横向取中线与两侧 0.3×半宽，物理射线高度与 `ProfileAt` 期望差 ≤ 3 cm；实测平坦赛道 0.7 mm、8° 倾斜螺旋段 2.0 cm（差值来自"斜盒是平面矩形"这一近似，不是两套几何） |
| `--drive-test: 材质语义`（已实现） | 同一批采样点的物理表面类必须与材质表的 `surface` 一致（砂石/缓冲分界） |
| `--drive-test: pit 走廊`（已实现） | 上海夹具：pit 中线 40 个采样点归 pit 走廊、主中线归主走廊；pit 碰撞面与 `ProfileAt` 差 ≤ 3 cm 且表面类为 road；pit 内主赛道进度单调（实测每 20 m 步进 20.0 m，无跳变）；`PitSpeed` 区只在 pit 走廊上；在 pit 里踩油门 7 s 实跑 108 m、偏离中线 ≤ 2.0 m、从不离开走廊 |
| `--drive-test: 多层走廊`（已实现） | 上下两层（8 m 桥面）：自上而下的射线先打到 8.05 m 的桥面，桥外只有 0.05 m 的下层；`CorridorIdAt` 按高度分层各归各的走廊；车在下层开过桥下 67 m 不被打扰、不下沉 |
| `--engine <name>`（已实现） | `--drive-test` / `--bench` 只跑一个后端。默认三后端全跑（完整门禁），迭代用 `--engine rpc` |
| `bench: 5.5 km 规模` | 构建耗时预算 + 静态体数量上限断言。口径只认 RPC，落在 P4 的真上海图上（合成环不是真数据，规模断言跟着真图走） |
| `--dump-scene` | 不变（视觉回归） |
| `--ui-selftest` / `--net-selftest` | 不受影响（L3 只换 import） |
| `--map <name>` | 门禁/截图换地图跑同一套用例（`--drive-test --map shanghai_p0`） |

**性能与规模口径只认 RPC。** `qu3e` 是参考实现，`nudge` 是引擎内窄相 + 每步全静态体
扫描；两者比的是窄相实现，不是赛道管线，所以不作性能指标，RPC 成熟后一并下线。
同一套 `--drive-test` 的实测：`rpc` 1.2 s、`qu3e` 20.4 s、`nudge` 213.5 s。
这条口径也取消了 P1 原本的静态体合并：RPC 建满 8k 静态体的开销已经在预算内，
为 nudge 的扫描成本去合并共线段是给已判死的后端做优化。

pit / 多层门禁在只有一条走廊的地图（`test_circuit`）上打 `[SKIP]`，不静默通过。

断面门禁顺带修掉一个物理后端的老 bug：`qu3e` 与 `rpc` 的单盒（legacy）建体路径
从来没把 `BodyDesc.userData` 挂到盒子上，而射线命中上报的是**盒子**负载——于是这两个
后端上"路面/草地/砂石/护栏"语义全部丢失，车辆一直拿不到表面信息。现在两条路径都设
`box->SetUserdata(desc.userData)`，三个后端行为一致。

## 12. 明确不做

- **通用场景图 / ECS**：地图数据是静态的，props 列表 + 原型够用。
- **运行时地形雕刻 / 道路动态变形**：赛道是烘焙资产。
- **真实颠簸与橡胶线测绘导入、脏线模拟**：需要轮胎-路面状态耦合，收益不抵复杂度。
- **pit 策略玩法**（加油/换胎/维修时长）：只做几何 + 限速/进站语义，规则留在 L3。
- **L3 的 pit 规则**（限速判罚、进站计圈、把 `CorridorIdAt` 接进比赛逻辑）：引擎这一轮只交出查询面（`CorridorIdAt` / `InZone(PitSpeed,…)`）；规则要连判罚与 HUD，属于 L3 的独立一轮。
- **天空盒美术资源**：先渐变 + 雾 + 方向光，贴图天空盒是独立设计。
- **可视化参数编辑 GUI**：`--preview` 只读，不做编辑器。
- **v2 运行时兼容**：重烘焙。
- **props 运行时碰撞**：`colliders` 继续只持久化，等下一个碰撞专题（与 v2 约定一致）。

## 13. 分期

| 期 | 内容 | 交付判据 |
|---|---|---|
| P0a | MapData v3 数据层：材质/剖面/走廊/props/环境 + 落盘 + 作者源 + 校验 | `mapconv` 往返与 `--verify` 绿；上海雏形作者源（`assets/maps/shanghai_p0`，含 8° 倾角螺旋段）可烘焙 |
| P0b（已完成） | L2 `rush.engine.track`：采样/ProfileAt/条带/护栏/标线/地形/props 构建器 + 双消费同源；L3 切 `import`，删 v2 字段、镜像与 v2 作者源 | 上海雏形可开（`--drive-test --map shanghai_p0` 三后端 0 failures）、断面连续性门禁绿 |
| P1（已完成） | 性能口径切 RPC（`--engine`）+ 断面门禁的表面类断言落地；**静态体合并不做**（见 §11） | `--engine rpc` 全套门禁 1.2 s / 0 failures；三后端兼容扫描仍绿 |
| P2 | props 统一（建筑管线挂入，已随 P0b 完成）+ `mapconv --upgrade`（v2 作者源 → v3，欠） | 现有 test_circuit 重烘焙后行为不变；旧 v2 CSV 能一键升级 |
| P3（已完成） | 走廊：pit lane + 多层道路 + `terrain_blend` 作者列 + `CorridorIdAt`/`ForwardAt(corridor)`/`RotationAt` | 上海夹具 pit 可驶入（实跑 108 m 不出走廊）、pit 内主进度单调；8 m 桥面上下互不干扰 |
| P4a（已完成） | `mapconv --preview`：确定性俯视 SVG + 走廊重叠检查 | 两张夹具 0 重叠；连跑两次字节相同 |
| P4b（已完成） | `mapimport`：GeoJSON/KML 折线 → 作者源（DP + 长段切分 + 等距圆柱投影） | 往返导出自上海夹具中线：长度差 2 m、导入图 `--drive-test` 0 failures。**真·公开数据没验过**：本机到 Overpass 的 TLS 被拦，夹具是自造 GeoJSON |
| P5 | Environment（天空/雾/光照统一真源） | 车身光照与本机天空一致 |

真机返工记录（都是 headless 全绿、只有上屏才看得见的）：四边形绕序整体内翻（`PushQuad` 发了朝下的面）、程序化树环形顺时针（树干与树冠全内翻）、地形压穿路面、固定间距在弯道上画锯齿、内嵌 prop 网格内外翻。每一条现在都有门禁：绕序、地形覆盖、折线平滑度、`mapconv --verify` 的有符号体积检查。

欠账（不藏）：`mapconv --upgrade`（v2 作者源 → v3）仍未做；P5 Environment 未做。

每期结束都跑全量门禁（drive-test / net / ui / mapconv 往返 / dump-scene）。为省时间，兼容扫描（`qu3e` / `nudge`）只在默认地图上跑，RPC 每期跑两张图。
