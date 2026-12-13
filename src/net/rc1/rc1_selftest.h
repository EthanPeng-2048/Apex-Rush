#pragma once

namespace apex {

// `--rc1-selftest`: RC1-patch2 protocol checks (codec, step axis, sizes).
// Isolated from v4 `--net-selftest`. Returns 0 when every check passed.
int RunRc1SelfTest();

}  // namespace apex
