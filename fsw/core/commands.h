// commands.h: validate a ground command against the current state
// (DESIGN.md §6.6/§6.7, REQ-CMD-001), as a pure function.
//
// CmdHandlerTask calls decide_command(), applies the decision (counters, mode
// request) and sends exactly one COMMAND_ACK.
#pragma once

#include "core/packets.h"
#include "core/system_state.h"

namespace ov {

enum class CmdAction : uint8_t { None, EnterSafe, ResumeNormal, ResetFaults, EnterDownlink };

struct CmdDecision {
    AckStatus status = AckStatus::Rejected;
    AckReason reason = AckReason::UnknownCommand;
    CmdAction action = CmdAction::None;
    // cmd_seq is new: remember it so a replay is rejected as DUPLICATE_SEQ.
    bool consumes_seq = false;
    // Counts as "contact" for F_COMMS_LOST: a known command with a new cmd_seq,
    // even if it is refused for the current mode (it proves the uplink works).
    bool counts_as_contact = false;
};

CmdDecision decide_command(const CommandFrame& cmd, const SystemState& s);

}  // namespace ov
