// Phase 5: the mode state machine (DESIGN.md §4.4) and command validation
// (§6.6/§6.7) as tables. One row = one sentence of the design, so a reviewer
// can check them line by line against DESIGN.md.
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "core/commands.h"
#include "core/mode_manager.h"
#include "requirement.h"

using namespace ov;

namespace {

// ---- Mode machine helpers ----------------------------------------------------

ModeInputs base() {
    ModeInputs in;
    in.sensors_valid = true;
    in.battery_pct = 80.0f;
    in.temp1_c = in.temp2_c = 20.0f;
    in.temps_ok = true;
    in.storage_free = true;
    return in;
}

// Drive a fresh ModeManager into `m` through legal transitions only.
ModeManager reach(Mode m) {
    ModeManager mm;
    if (m == Mode::Startup) return mm;
    mm.step(base());  // STARTUP -> NORMAL
    ModeInputs in = base();
    switch (m) {
        case Mode::Imaging: in.over_target = true; break;
        case Mode::Downlink: in.ground_in_view = in.images_stored = true; break;
        case Mode::Safe: in.req_safe_cmd = true; break;
        default: return mm;
    }
    mm.step(in);
    return mm;
}

enum Tweak : unsigned {
    NONE = 0, NO_SENSORS = 1, LOW_BATT = 2, OVER_TARGET = 4, IN_VIEW = 8, IMAGES = 16,
    FAULT = 32, SAFE_FDIR = 64, SAFE_CMD = 128, RESUME = 256, DOWNLINK_CMD = 512,
    TEMPS_BAD = 1024, STORAGE_FULL = 2048, BATT_50 = 4096,
};

ModeInputs with(unsigned t) {
    ModeInputs in = base();
    if (t & NO_SENSORS) in.sensors_valid = false;
    if (t & LOW_BATT) in.battery_pct = 20.0f;
    if (t & BATT_50) in.battery_pct = 50.0f;
    if (t & OVER_TARGET) in.over_target = true;
    if (t & IN_VIEW) in.ground_in_view = true;
    if (t & IMAGES) in.images_stored = true;
    if (t & FAULT) in.any_fault_active = true;
    if (t & SAFE_FDIR) in.req_safe_fdir = true;
    if (t & SAFE_CMD) in.req_safe_cmd = true;
    if (t & RESUME) in.req_resume = true;
    if (t & DOWNLINK_CMD) in.req_downlink = true;
    if (t & TEMPS_BAD) in.temps_ok = false;
    if (t & STORAGE_FULL) in.storage_free = false;
    return in;
}

struct ModeRow {
    const char* what;
    Mode from;
    unsigned tweaks;
    Mode to;
    const char* reason;  // "" when nothing changes
};

const char* name(Mode m) { return to_string(m); }

}  // namespace

TEST(ModeTable, EveryTransitionInDesign44) {
    OV_REQUIREMENT("REQ-MODE-002");
    using M = Mode;
    const std::vector<ModeRow> rows = {
        // STARTUP
        {"no SENSOR yet: wait", M::Startup, NO_SENSORS, M::Startup, ""},
        {"self-check pass", M::Startup, NONE, M::Normal, "SELF_CHECK_PASS"},
        {"self-check fail (battery)", M::Startup, LOW_BATT, M::Safe, "SELF_CHECK_FAIL"},
        {"ENTER_SAFE during startup", M::Startup, SAFE_CMD, M::Safe, "ENTER_SAFE_CMD"},
        // NORMAL
        {"nothing to do", M::Normal, NONE, M::Normal, ""},
        {"over target, all OK", M::Normal, OVER_TARGET, M::Imaging, "OVER_TARGET"},
        {"over target, battery exactly 50 %", M::Normal, OVER_TARGET | BATT_50, M::Normal, ""},
        {"over target, temps not OK", M::Normal, OVER_TARGET | TEMPS_BAD, M::Normal, ""},
        {"over target, storage full", M::Normal, OVER_TARGET | STORAGE_FULL, M::Normal, ""},
        {"over target, a fault active", M::Normal, OVER_TARGET | FAULT, M::Normal, ""},
        {"pass with data", M::Normal, IN_VIEW | IMAGES, M::Downlink, "PASS_WITH_DATA"},
        {"pass, no data", M::Normal, IN_VIEW, M::Normal, ""},
        {"REQUEST_DOWNLINK in a pass with data", M::Normal, IN_VIEW | IMAGES | DOWNLINK_CMD, M::Downlink, "REQUEST_DOWNLINK"},
        {"priority: DOWNLINK beats IMAGING", M::Normal, OVER_TARGET | IN_VIEW | IMAGES, M::Downlink, "PASS_WITH_DATA"},
        {"RESUME outside SAFE is ignored", M::Normal, RESUME, M::Normal, ""},
        {"FDIR safe request", M::Normal, SAFE_FDIR, M::Safe, "FDIR"},
        {"priority: SAFE beats DOWNLINK", M::Normal, SAFE_CMD | IN_VIEW | IMAGES, M::Safe, "ENTER_SAFE_CMD"},
        // IMAGING
        {"still over target, all OK", M::Imaging, OVER_TARGET, M::Imaging, ""},
        {"target passed", M::Imaging, NONE, M::Normal, "TARGET_PASSED"},
        {"fault during imaging", M::Imaging, OVER_TARGET | FAULT, M::Normal, "IMAGING_CONDITION_FAILED"},
        {"storage full during imaging", M::Imaging, OVER_TARGET | STORAGE_FULL, M::Normal, "IMAGING_CONDITION_FAILED"},
        {"no direct IMAGING -> DOWNLINK", M::Imaging, OVER_TARGET | IN_VIEW | IMAGES, M::Imaging, ""},
        {"FDIR safe while imaging", M::Imaging, OVER_TARGET | SAFE_FDIR, M::Safe, "FDIR"},
        // DOWNLINK
        {"pass continues with data", M::Downlink, IN_VIEW | IMAGES, M::Downlink, ""},
        {"pass ended", M::Downlink, IMAGES, M::Normal, "PASS_ENDED"},
        {"storage empty", M::Downlink, IN_VIEW, M::Normal, "STORAGE_EMPTY"},
        {"ENTER_SAFE while downlinking", M::Downlink, IN_VIEW | IMAGES | SAFE_CMD, M::Safe, "ENTER_SAFE_CMD"},
        // SAFE (REQ-MODE-002: only RESUME_NORMAL leaves)
        {"opportunities don't leave SAFE", M::Safe, OVER_TARGET | IN_VIEW | IMAGES | DOWNLINK_CMD, M::Safe, ""},
        {"repeated safe request: no change", M::Safe, SAFE_FDIR, M::Safe, ""},
        {"RESUME_NORMAL", M::Safe, RESUME, M::Normal, "RESUME_NORMAL"},
        {"RESUME + new FDIR request same cycle: SAFE wins", M::Safe, RESUME | SAFE_FDIR, M::Safe, ""},
    };
    for (const ModeRow& r : rows) {
        ModeManager mm = reach(r.from);
        ASSERT_EQ(mm.mode(), r.from) << "setup for: " << r.what;
        const ModeTransition t = mm.step(with(r.tweaks));
        EXPECT_EQ(mm.mode(), r.to) << r.what << ": " << name(r.from) << " -> " << name(mm.mode())
                                   << ", expected " << name(r.to);
        EXPECT_EQ(t.changed, r.from != r.to) << r.what;
        if (r.from != r.to) {
            EXPECT_STREQ(t.reason, r.reason) << r.what;
        }
    }
}

TEST(ModeTable, ImagingRequiresBatteryAbove50PercentExactly) {
    OV_REQUIREMENT("REQ-PAY-001");
    ModeInputs in = with(OVER_TARGET);
    in.battery_pct = 50.0f;
    EXPECT_FALSE(imaging_allowed(in));
    in.battery_pct = 50.01f;
    EXPECT_TRUE(imaging_allowed(in));
}

// ============================================================================
// Command validation: every command in every mode (REQ-CMD-001)
// ============================================================================

namespace {

struct CmdRow {
    const char* cmd;
    Mode mode;
    bool resume_blocked;
    bool pass_with_data;  // ground in view and images stored
    AckStatus status;
    AckReason reason;
    CmdAction action;
};

CommandFrame make_cmd(int32_t seq, const char* name) {
    CommandFrame c;
    c.cmd_seq = seq;
    std::strncpy(c.name, name, sizeof(c.name) - 1);
    return c;
}

}  // namespace

TEST(CommandTable, EveryCommandInEveryMode) {
    OV_REQUIREMENT("REQ-CMD-001");
    using M = Mode;
    using S = AckStatus;
    using R = AckReason;
    using A = CmdAction;
    std::vector<CmdRow> rows;
    const M all[] = {M::Startup, M::Normal, M::Imaging, M::Downlink, M::Safe};
    for (M m : all) {
        // Mode-independent commands.
        rows.push_back({"NOOP", m, false, false, S::Executed, R::None, A::None});
        rows.push_back({"RESET_FAULTS", m, false, false, S::Accepted, R::None, A::ResetFaults});
        rows.push_back({"SELF_DESTRUCT", m, false, false, S::Rejected, R::UnknownCommand, A::None});
        rows.push_back({"noop", m, false, false, S::Rejected, R::UnknownCommand, A::None});  // case matters
        // ENTER_SAFE: "not already SAFE".
        rows.push_back(m == M::Safe ? CmdRow{"ENTER_SAFE", m, false, false, S::Rejected, R::InvalidInMode, A::None}
                                    : CmdRow{"ENTER_SAFE", m, false, false, S::Accepted, R::None, A::EnterSafe});
        // RESUME_NORMAL: "mode == SAFE and no critical fault active".
        if (m == M::Safe) {
            rows.push_back({"RESUME_NORMAL", m, false, false, S::Accepted, R::None, A::ResumeNormal});
            rows.push_back({"RESUME_NORMAL", m, true, false, S::Rejected, R::CriticalFaultActive, A::None});
        } else {
            rows.push_back({"RESUME_NORMAL", m, false, false, S::Rejected, R::InvalidInMode, A::None});
        }
        // REQUEST_DOWNLINK: "mode NORMAL and ground_in_view and images stored".
        rows.push_back(m == M::Normal
                           ? CmdRow{"REQUEST_DOWNLINK", m, false, true, S::Accepted, R::None, A::EnterDownlink}
                           : CmdRow{"REQUEST_DOWNLINK", m, false, true, S::Rejected, R::InvalidInMode, A::None});
    }
    rows.push_back({"REQUEST_DOWNLINK", M::Normal, false, false, S::Rejected, R::InvalidInMode, A::None});

    for (const CmdRow& r : rows) {
        SystemState s;
        s.mode = r.mode;
        s.resume_blocked = r.resume_blocked;
        s.sensors.ground_in_view = r.pass_with_data;
        s.images_stored = r.pass_with_data ? 3 : 0;
        const CmdDecision d = decide_command(make_cmd(5, r.cmd), s);
        const std::string ctx = std::string(r.cmd) + " in " + to_string(r.mode) +
                                (r.resume_blocked ? " (critical fault)" : "") +
                                (r.pass_with_data ? " (pass, data)" : "");
        EXPECT_EQ(d.status, r.status) << ctx;
        EXPECT_EQ(d.reason, r.reason) << ctx;
        EXPECT_EQ(d.action, r.action) << ctx;
        // Every REJECTED carries a reason; nothing else does (§6.7).
        EXPECT_EQ(d.status == S::Rejected, d.reason != R::None) << ctx;
    }
}

TEST(CommandTable, SequenceRulesAcrossACommandSession) {
    OV_REQUIREMENT("REQ-CMD-001");
    // Replay the CmdHandler bookkeeping: apply consumes_seq like the task does.
    SystemState s;
    s.mode = Mode::Normal;
    struct Step { int32_t seq; const char* name; AckReason expect; bool contact; };
    const Step steps[] = {
        {100, "NOOP", AckReason::None, true},
        {100, "NOOP", AckReason::DuplicateSeq, false},          // exact replay
        {99, "NOOP", AckReason::DuplicateSeq, false},           // older
        {101, "BOGUS", AckReason::UnknownCommand, false},       // consumes 101...
        {101, "NOOP", AckReason::DuplicateSeq, false},          // ...so 101 is now used
        {102, "RESUME_NORMAL", AckReason::InvalidInMode, true}, // refused, but proves the uplink
        {0x7fffffff, "NOOP", AckReason::None, true},            // largest legal cmd_seq
    };
    for (const Step& st : steps) {
        const CmdDecision d = decide_command(make_cmd(st.seq, st.name), s);
        EXPECT_EQ(d.reason, st.expect) << st.seq << " " << st.name;
        EXPECT_EQ(d.counts_as_contact, st.contact) << st.seq << " " << st.name;
        if (d.consumes_seq) {
            s.has_last_cmd = true;
            s.last_cmd_seq = st.seq;
        }
    }
}
