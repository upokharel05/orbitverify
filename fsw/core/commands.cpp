// commands.cpp: see commands.h.
#include "core/commands.h"

#include <cstring>

namespace ov {
namespace {

CmdDecision reject(AckReason r, bool contact = true) {
    CmdDecision d;
    d.status = AckStatus::Rejected;
    d.reason = r;
    d.consumes_seq = true;
    d.counts_as_contact = contact;
    return d;
}

CmdDecision accept(CmdAction a, AckStatus status = AckStatus::Accepted) {
    CmdDecision d;
    d.status = status;
    d.reason = AckReason::None;
    d.action = a;
    d.consumes_seq = true;
    d.counts_as_contact = true;
    return d;
}

bool is(const CommandFrame& c, const char* name) { return std::strcmp(c.name, name) == 0; }

}  // namespace

CmdDecision decide_command(const CommandFrame& c, const SystemState& s) {
    // 1. Replay / out of order: cmd_seq must strictly increase (§6.7).
    if (s.has_last_cmd && c.cmd_seq <= s.last_cmd_seq) {
        CmdDecision d = reject(AckReason::DuplicateSeq, /*contact=*/false);
        d.consumes_seq = false;  // keep the newest seq we have
        return d;
    }

    // 2. Known commands.
    if (is(c, "NOOP")) {
        // Nothing to do but acknowledge: executed on the spot.
        return accept(CmdAction::None, AckStatus::Executed);
    }
    if (is(c, "ENTER_SAFE")) {
        if (s.mode == Mode::Safe) return reject(AckReason::InvalidInMode);
        return accept(CmdAction::EnterSafe);
    }
    if (is(c, "RESUME_NORMAL")) {
        if (s.mode != Mode::Safe) return reject(AckReason::InvalidInMode);
        if (s.resume_blocked) return reject(AckReason::CriticalFaultActive);
        return accept(CmdAction::ResumeNormal);
    }
    if (is(c, "RESET_FAULTS")) {
        return accept(CmdAction::ResetFaults);
    }
    if (is(c, "REQUEST_DOWNLINK")) {
        const bool ok = s.mode == Mode::Normal && s.sensors.ground_in_view && s.images_stored > 0;
        return ok ? accept(CmdAction::EnterDownlink) : reject(AckReason::InvalidInMode);
    }

    // 3. Unknown name: not a valid command, so not contact either.
    return reject(AckReason::UnknownCommand, /*contact=*/false);
}

}  // namespace ov
