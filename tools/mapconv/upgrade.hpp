// mapconv --upgrade：v3 作者源（track.csv + sections.csv）→ v4 作者源
// （centerline.csv + profile.csv + bands.csv + walls.csv）。
//
// 转换规则（docs/track-v4.md §5）：每条具名断面折线**投影**成一组参数场关键帧。
// 折线里的 13 个折点被压成 14 个语义参数（半宽/路拱/倾角/路缘/缓冲…），所以
// 转换不是无损的——能表达的部分原样保留，表达不了的部分（多出来的缓冲层、
// 墙基座斜坡）在这里算成"拟合残差"打出来，超过阈值就是错误。
//
// 关键帧的 u 用引擎的 KnotFractions 计算：工具与运行时必须对"第 12 个折点在
// 哪个弧长比例上"有同一个答案，否则关键帧会落在错的位置。

#ifndef APEX_TOOL_UPGRADE_HPP
#define APEX_TOOL_UPGRADE_HPP

#include <string>

// 读 v3 目录，写 v4 目录。成功返回 0，失败（含拟合残差超限）返回 1。
int UpgradeV3ToV4(const std::string& inDir, const std::string& outDir);

#endif  // APEX_TOOL_UPGRADE_HPP
