// Unit tests for fsw/core/packets: enum <-> text tables.
#include <gtest/gtest.h>

#include <cstring>
#include <set>
#include <string>

#include "core/packets.h"

using namespace ov;

TEST(Packets, EveryFaultAndTaskHasAUniqueName) {
    std::set<std::string> names;
    for (size_t i = 0; i < kFaultCount; ++i) {
        const char* n = to_string(static_cast<FaultId>(i));
        ASSERT_NE(n, nullptr) << "fault " << i;
        names.insert(n);
    }
    EXPECT_EQ(names.size(), kFaultCount);

    names.clear();
    for (size_t i = 0; i < kTaskCount; ++i) {
        const char* n = to_string(static_cast<TaskId>(i));
        ASSERT_NE(n, nullptr) << "task " << i;
        names.insert(n);
    }
    EXPECT_EQ(names.size(), kTaskCount);
}

TEST(Packets, OutOfRangeEnumsGiveNullptr) {
    EXPECT_EQ(to_string(FaultId::Count), nullptr);
    EXPECT_EQ(to_string(TaskId::Count), nullptr);
    EXPECT_EQ(to_string(static_cast<Mode>(5)), nullptr);
    EXPECT_EQ(to_string(static_cast<Pointing>(2)), nullptr);
    EXPECT_EQ(to_string(AckReason::None), nullptr);  // "no reason" has no wire text
}

TEST(Packets, PacketTypeNamesRoundTrip) {
    for (int i = 0; i <= static_cast<int>(PacketType::CommandAck); ++i) {
        const auto t = static_cast<PacketType>(i);
        const char* name = to_string(t);
        ASSERT_NE(name, nullptr);
        PacketType back;
        ASSERT_TRUE(packet_type_from_string(name, std::strlen(name), back));
        EXPECT_EQ(back, t);
    }
    PacketType t;
    EXPECT_FALSE(packet_type_from_string("SENSORX", 7, t));
    EXPECT_FALSE(packet_type_from_string("SENSO", 5, t));  // prefix is not a match
    EXPECT_FALSE(packet_type_from_string(nullptr, 0, t));
}
