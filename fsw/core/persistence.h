// persistence.h: "a condition must hold continuously for N satellite seconds
// before it counts" (DESIGN.md §5.1).
//
// Time-based, never cycle-counted: if the fsw skips a cycle under load
// (Phase 3 measured this at 600x), a 10 s window is still 10 sat-seconds.
#pragma once

namespace ov {

class Persistence {
public:
    // Feed the condition at time `now`; true once it has held for >= `duration_s`.
    bool update(bool condition, double now, double duration_s) {
        if (!condition) {
            since_ = -1.0;
            return false;
        }
        // Start the window, or restart it if time jumped backwards (scenario reset).
        if (since_ < 0.0 || now < since_) since_ = now;
        return (now - since_) >= duration_s;
    }
    void reset() { since_ = -1.0; }
    bool started() const { return since_ >= 0.0; }

private:
    double since_ = -1.0;
};

}  // namespace ov
