# 赛道与地图模型 v3（规范）

状态：**规范（设计定稿，待实现）**。取代 v2 的 `WayPoint` 断面字段、`Decor`/`buildings` 两套并存、L3 `Track` 单体构建。  
关联：[architecture.md](architecture.md) · [history/kvrec-migration.md](history/kvrec-migration.md)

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
    float lateral = 0.f;          // 米，+右 −左，中线为 0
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
MapData ──► TrackModel（采样 + 剖面求值 ProfileAt）──┬──► GeometryBuilder → MeshChunker → CreateMesh
                                                    └──► CollisionBuilder → CreateBody（静态斜盒）
```

**硬规则**：两个构建器只通过 `ProfileAt` 取几何，禁止任何构建器自己推算横向偏移或高度。v2 的双写问题从结构上消失。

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

求值规则（网格与物理共用同一份实现）：折点之间线性插值；超出首/末折点 = `inside=false`（交给地形/护栏处理）。

段的材质取该段**起点**折点的 `material`，末折点的材质不参与求值（仍须是合法索引）。这样作者写的是"从这一点往右是什么面"，与草图的读法一致。
### 4.3 剖面过渡

相邻样品剖面不同时（直道→弯道），网格按**归一化横向参数**插值：`l ∈ [0,1]` 映射到两剖面各自的折线，再按 `l` 线性混合 `lateral/dh`，材质取远离 `l=0` 的一侧（过渡带内不混材质，避免出现半透明的第三种颜色）。同一样品内不做插值。

### 4.4 构建器清单（每个都是小函数，`BuildMesh` 不再存在）

| 构建器 | 输入 | 产出 |
|---|---|---|
| `BuildStrips` | 相邻折点对 × 材质 | 带状网格 + 静态斜盒（camber 自动成立；沥青/路缘/沥青缓冲/草地/砂石全靠材质参数区分） |
| `BuildBarriers` | 走廊 zones 里的 barrier 段 + 规格（类型/高度/后退） | 挤出外观 + 实体盒（碰撞沿用 wall 语义） |
| `BuildMarkings` | `Marking` 列表 | 边线 / 宽边线 / pit 融合线 / 发车格 / DRS 线 / 距离牌底色 |
| `BuildProceduralProps` | `PropProto.builtin` | 树（现几何）、护栏条、标志牌 |
| `BuildMeshProps` | 内嵌网格原型 + 实例 | 合并网格（实例变换烘进顶点，同 v2 建筑管线） |
| `ApplyEnvironment` | `MapData.environment` | `IRenderer::SetEnvironment`（清屏渐变 / 雾 / 光照参数） |

查询面见 §3.1（`Track` 直接实现，`corridorId` 默认 0）。

### 4.5 线程切分（沿用 v2 的两段式）

`TrackModel` 构建后**只读** → 碰撞构建可在后台线程（私有 `IPhysicsWorld`），网格构建在主线程（`IRenderer` 非线程安全）。接口保持 `BuildOffline(world)` / `BuildMeshes(renderer)` 的语义，但内部走新构建器。

## 5. 合并分块（MeshChunker）

```cpp
class MeshChunker {          // rush.engine.track
    void Push(const Vec3& p, const Vec3& n, float u, float v, const uint8_t rgba[4]);
    void PushTriangle(uint32_t a, uint32_t b, uint32_t c);   // 相对当前块
    std::vector<MeshData> Flush();  // 每块 ≤ 60000 顶点（raylib u16 索引上限余量）
};
```

**所有**大网格（分层条带、props 合并、树）统一走它。这直接修掉 v2 的两处隐患：树只按尺寸分 2 个桶（>4.5k 棵静默截断）、建筑的分桶是手写的。分块是机制，不再是个别构建器的自觉。

## 6. 走廊：pit lane 与多层道路

- **pit lane = 走廊**（`corridors[1]`）：独立样条 + 独立剖面 + `Zone{PitSpeed}` 区。可驶入、可判限速；进出口与主赛道之间用 `Marking`（融合线）+ pit 建筑 props 表达。
- **多层道路**：`Corridor.terrainBlend=false` 的走廊段不参与地形混合（桥面/隧道）；桥体外观是 prop（桥体原型），物理块仍按走廊剖面生成，上下两层走廊互不干扰。
- **进度归属**：L3 按"车所在走廊"取进度与圈速；主赛道进度只在主走廊上推进（pit 内不丢进度）。判定用 `Track::SurfaceAt` 返回的走廊 id。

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
  track.csv        # x, z, y, profile[, corridor[, closed]]   corridor 缺省 = main
  sections.csv     # profile_name, lateral, dh, material(id)
  materials.csv    # id, friction, restitution, r,g,b,a[, alt_period, alt_r..alt_a, surface]
  markings.csv     # kind, start_frac, end_frac, param0, param1
  props.csv        # proto, x, z, y, yaw_deg, scale           proto=tree 或 props/<proto>.obj
  props/<name>.obj # 内嵌网格原型（+ .mtl / .png / .colliders.csv）
  zones.csv        # kind, start_frac, end_frac[, corridor]    kind: drs/pit_speed/sector
  environment.csv  # key, value[, value, value]
  terrain.csv      # x, z, y
```

约定：`sections.csv` 的 `material` 写 **id**（不是下标），由导入器解析成索引；
`materials.csv` **按 id 覆盖/追加**内置缺省表，所以作者可以只写要改的那几行，也可以
整表照抄。`track.csv` 里同一条走廊的行必须连续；`corridors[0]` 必须是主赛道。
剖面名**不要用纯数字**：v2/v3 行靠第 4 列是不是数字来区分（`--upgrade` 要读得懂老目录）。

### 9.2 mapconv（扩展现有）

| 子命令 | 作用 |
|---|---|
| `mapconv <dir> <out>` | 作者源 → v3。转换前跑结构校验，写完再读回**逐段逐字段**比对（材质/剖面/走廊/标线/props/环境/地形/v2 镜像） |
| `mapconv --verify <dir>` | 只校验作者源，不产出文件（改图后先跑它） |
| `mapconv --upgrade <dir>` | v2 作者源 → v3：`width/grass/gravel` 合成三段剖面；`decor` → tree props；`buildings` → 内嵌网格 props。**P2 实现**（要它先有 v3 运行时） |
| `mapconv --preview <dir> <out.svg>` | 俯视图：中线、剖面外沿、标线、实例位置、走廊重叠检查（无窗口目检）。**P4 实现** |

校验（错误级，`ValidateMap`）：材质 id 为空/重复、剖面折点未按 lateral 严格升序、
`profile` 引用不存在、标线/语义区比例越界或倒置、内嵌网格索引越界、地形柱数量不符。

### 9.3 mapimport（新工具）

GeoJSON / KML 折线 → 中线 CSV：Douglas-Peucker 简化（保曲率上界），保持最小点距；高程可选（缺省取 terrain.csv 的插值）。作者拿到的是可直接 `mapconv` 的目录，工具链其余部分不变。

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
| `mapconv --preview` | 确定性 SVG 输出，纳入目检清单 |
| `--drive-test: 断面连续性` | 沿主走廊每 10 m 采样，物理射线高度与 `ProfileAt` 期望差 ≤ 2 cm —— **路拱正确性的唯一硬门禁** |
| `--drive-test: 材质语义` | 采样点 `SurfaceAt` 与作者材质表一致（含砂石/沥青缓冲分界） |
| `--drive-test: pit 走廊` | 驶入 pit 不丢进度、不触发主赛道墙 |
| `bench: 5.5 km 规模` | 构建耗时预算 + 静态体数量上限断言（当前估算 ≈8k 静态体） |
| `--dump-scene` | 不变（视觉回归） |
| `--ui-selftest` / `--net-selftest` | 不受影响（L3 只换 import） |

## 12. 明确不做

- **通用场景图 / ECS**：地图数据是静态的，props 列表 + 原型够用。
- **运行时地形雕刻 / 道路动态变形**：赛道是烘焙资产。
- **真实颠簸与橡胶线测绘导入、脏线模拟**：需要轮胎-路面状态耦合，收益不抵复杂度。
- **pit 策略玩法**（加油/换胎/维修时长）：只做几何 + 限速/进站语义，规则留在 L3。
- **天空盒美术资源**：先渐变 + 雾 + 方向光，贴图天空盒是独立设计。
- **可视化参数编辑 GUI**：`--preview` 只读，不做编辑器。
- **v2 运行时兼容**：重烘焙。
- **props 运行时碰撞**：`colliders` 继续只持久化，等下一个碰撞专题（与 v2 约定一致）。

## 13. 分期

| 期 | 内容 | 交付判据 |
|---|---|---|
| P0a | MapData v3 数据层：材质/剖面/走廊/props/环境 + 落盘 + 作者源 + 校验 | `mapconv` 往返与 `--verify` 绿；上海雏形作者源（`assets/maps/shanghai_p0`，含 8° 倾角螺旋段）可烘焙 |
| P0b | L2 `rush.engine.track`：TrackModel/ProfileAt/分层构建器/双消费同源，L3 切 import，删 v2 字段与镜像 | 上海雏形可开、断面连续性门禁绿 |
| P1 | MeshChunker + 5.5 km 规模 bench | 树 >10k 棵不截断；静态体数量与构建耗时过预算 |
| P2 | props 统一（建筑管线挂入）+ v2 upgrade | 现有 test_circuit 重烘焙后行为不变 |
| P3 | 走廊：pit lane + 多层道路 | pit 可驶入、进度正确 |
| P4 | mapimport + preview | 从一份公开 GeoJSON 出可开的中线 |
| P5 | Environment（天空/雾/光照统一真源） | 车身光照与本机天空一致 |

每期结束都跑全量门禁（drive-test / net / ui / mapconv 往返 / dump-scene）。
