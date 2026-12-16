// params.h: every flight software threshold and timing constant, in one place.
//
// Rules (DESIGN.md §4.6):
//   * Named constants only; the unit is part of the name (kLowBattWarnPct, kPersistBattS).
//   * Times are SATELLITE seconds (from sat_time), never wall-clock seconds.
//   * Values come from DESIGN.md §5.2 / requirements.yaml. Changing one of
//     them changes verified behaviour, so it needs the owner's approval.
//
// Phase 0: empty. Phase 3 adds TCS/EPS constants; Phase 4 adds the FDIR table.
#pragma once

namespace ov::params {

}  // namespace ov::params
