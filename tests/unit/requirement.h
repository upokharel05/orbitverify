// requirement.h: tag a GoogleTest case with the requirement it verifies.
//
//   TEST(Tcs, HeaterHysteresis) {
//       OV_REQUIREMENT("REQ-THM-001");
//       ...
//
// The ID is stored as a test property, so it appears in the JUnit XML that
// `ctest`/`--gtest_output=xml` produce. The CI traceability matrix (Phase 7)
// reads it from there. Use only IDs from requirements/requirements.yaml.
#pragma once

#include <gtest/gtest.h>

#define OV_REQUIREMENT(id) ::testing::Test::RecordProperty("requirement", id)
