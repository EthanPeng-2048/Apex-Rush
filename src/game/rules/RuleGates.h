#pragma once

// 判罚规则的 `--drive-test` 门禁（docs/rules-v3.md §6 的 15 条 `rules:`）。
//
// 每条都按 AP-09 自带判别力自证：同一个函数里**两个方向都断言**——
//   · 造出违章条件 → 必须判；
//   · 造出干净条件 → 必须不判；
//   · 把门槛参数改掉 → 结论必须跟着翻（证明判据真的在读数据，不是硬编码）。
// 只有第三个方向能证明"这条门禁有判别力"，前两个方向只能证明"它跑起来了"。

#include "game/rules/RuleSystem.h"

import rush.engine.core;
import rush.engine.physics;

namespace apex::rules {

int RunRulesOffTrackTest(IPhysicsWorld& world, const Config& config);
int RunRulesCutTest(IPhysicsWorld& world, const Config& config);
int RunRulesJumpStartTest(IPhysicsWorld& world, const Config& config);
int RunRulesPitSpeedTest(IPhysicsWorld& world, const Config& config);
int RunRulesUnsafeReleaseTest(IPhysicsWorld& world, const Config& config);
int RunRulesContactFaultTest(IPhysicsWorld& world, const Config& config);
int RunRulesYellowSectorTest(IPhysicsWorld& world, const Config& config);
int RunRulesBlueFlagTest(IPhysicsWorld& world, const Config& config);
int RunRulesDrsTest(IPhysicsWorld& world, const Config& config);
int RunRulesInvalidLapTest(IPhysicsWorld& world, const Config& config);
int RunRulesBestLapDeletedTest(IPhysicsWorld& world, const Config& config);
int RunRulesPenaltyOnceTest(IPhysicsWorld& world, const Config& config);
int RunRulesDriveThroughTest(IPhysicsWorld& world, const Config& config);
int RunRulesDisqualifyTest(IPhysicsWorld& world, const Config& config);
int RunRulesLateralAgreementTest(IPhysicsWorld& world, const Config& config);
// limits.csv：解析器的边界检查 + 版本兼容（v5 无 blob / v6 有 blob）。
int RunRulesLimitsDataTest(IPhysicsWorld& world, const Config& config);

}  // namespace apex::rules
