// SAMPLING/EDIT against v1's frame (tests/snapshot/v1/sampling_edit.dl): no sampler (no "sampling" view), no sample
// on track 1 (the empty editor's prompt), the INPUT meter at rest, SCENE | PATTERN greyed and the strip with v1's
// session defaults (LINE IN, OFF, OFF, OFF · AT ONCE, 0, —).
// [!mayfail]: v2 adds the SOURCE chip at the editor's top right (`LINE IN · L/R STEREO`, it opens SAMPLING SOURCE) and
// the SOURCE column's device (`INTERNAL`) under its value; v1 had neither. The chip is checked in test_source_popup.cpp.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.sampling_edit: SAMPLING/EDIT is v1's frame pixel for pixel", "[snapshot][!mayfail]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "sampling.edit", "sampling_edit");
}
