# 上赛场地与材质

以游戏已有中心线、弯道表和横断面为基准，参照 [Esri World Imagery](https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer)
以及两组仅供观察的用户参考。两组模型仅在仓库外浏览，未将其几何、坐标、图像或音频写入资产。
卫星影像可以区分浅色、深色及植被区，无法确认铺装配方、施工年代与准确边界。

## 地表

在 tools/make_shanghai_intl.py 的 OUTER_RUNOFF 中按沿线距离指定十段外侧材质，
其中 T1、T6、T7、T11–13 周边取浅色砂砾，T4、T8–10、T14、T16 周边取硬质铺装。
弯外与直道保留不同宽度草地。路肩红白分块与绿色边带按原三角形裁切，避免新表面悬空。
六段护墙使用轮胎束带外观。几何轮胎堆为独立道具。围网为带透明覆盖率的视觉层。

zones.csv 可选行形如 `runoff_right,0.10,0.15,main,gravel`。第 2、3 列是走廊弧长比例，
第 5 列指向 materials.csv。左右按游戏横断面定义。Rush Engine 在查询与生成网格时使用同一材质。
原有车辆参数和解算保持不变，驶离赛道后会使用对应地表的抓地系数。地图未更改中心线或墙体偏移。

## 图形

地面使用现有四套漫反射、OpenGL 切线法线与 ARM 图。沥青追加高频采样，
草地按大尺度噪声混合旋转采样并同步转回法线。围网、轮胎墙使用程序生成材质。
OBJ 道具支持在漫反射旁放置同尺寸的 `<stem>_normal.png`、`<stem>_arm.png`。
mapconv 将可选图像写入道具记录。缺少附图时保留平面法线和默认粗糙度。
看台等十五个原型共享一套 2K 图集，上传时对三张图逐字节去重。
窗框、玻璃、金属和混凝土的材质由 tools/sic_facades.py 生成。树叶、观众仍使用透明裁切。

## 复查

在仓库根运行，需已配置构建环境。周边生成会覆盖相应道具及实例表。

```sh
OPENBLAS_NUM_THREADS=1 python -B tools/sic_surroundings.py
OPENBLAS_NUM_THREADS=1 python -B tools/make_car_visuals.py --check
build-linux/tools/mapconv/mapconv --verify assets/maps/shanghai_intl
build-linux/tools/mapconv/mapconv assets/maps/shanghai_intl assets/maps/shanghai_intl.rushmap
build-linux/apex-rush --map shanghai_intl --cockpit --shot cockpit.png --shot-frames 2
build-linux/apex-rush --map shanghai_intl --tcam --shot tcam.png --shot-frames 2
```
