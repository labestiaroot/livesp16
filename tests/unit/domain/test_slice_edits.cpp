// domain/SliceEdits: the slice points of a grid with moved and added points (v1's encoding), the engine's table,
// AREA clamping, the zero-crossing snap (SLC-006), and the SET SLICE edits as undoable SetValue<SliceSettings> steps.
#include "domain/SliceEdits.h"

#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <memory>

namespace sl = domain::slice;

namespace
{
model::SliceSettings& slices(edit::CommandBus& bus, int scene, int track)
{
    return const_cast<model::Project&>(bus.project()).scenes[static_cast<std::size_t>(scene)]
        .tracks[static_cast<std::size_t>(track)]
        .slices;
}
} // namespace

TEST_CASE("domain: slice points of a grid with moved and added points", "[domain][slice]")
{
    model::SliceSettings s;
    s.gridCount = 4;
    auto p = sl::slicePoints(s, 1000);
    REQUIRE(p.count == 4);
    CHECK(p.start(1) == 250);
    CHECK(p.end(3) == 1000);
    s.grids = {1, 300, sl::kAddedTag, 600, sl::kAddedTag, 2000 /* past the end: dropped */};
    p = sl::slicePoints(s, 1000);
    REQUIRE(p.count == 5);
    CHECK(p.start(1) == 300);
    CHECK(p.point[1].moved);
    CHECK(p.start(3) == 600);
    CHECK(p.point[3].grid == -1);
    CHECK(sl::slicePoints(s, 0).count == 0);
    CHECK(sl::editedPoints(s) == 3);

    const auto t = sl::buildTable(s, 1000);
    CHECK(t.slices == 5);
    CHECK(t.points[5] == 1000);
    CHECK(t.region(3) == model::slice::SliceRegion {600, 750});

    CHECK(sl::validCount(0) == 16);
    CHECK(sl::validCount(20) == 16);
    CHECK(sl::validCount(50) == 64);
    CHECK(sl::areaCount(16) == 1);
    CHECK(sl::areaCount(33) == 3);
    CHECK(sl::clampArea(5, 33) == 2);
    CHECK(sl::addFrame(s, 0, 100, 1000) == 100); // the playhead inside slice 1
    CHECK(sl::addFrame(s, 0, -1, 1000) == 150);  // else its mid-point
}

TEST_CASE("domain: SET SLICE edits are undoable and keep slices non-empty", "[domain][slice]")
{
    edit::CommandBus bus;
    constexpr std::int64_t kFrames = 16000;
    const auto before = slices(bus, 1, 3);

    CHECK(sl::addPoint(bus, 1, 3, 500, kFrames));
    CHECK_FALSE(sl::addPoint(bus, 1, 3, 500, kFrames)); // already a point
    auto pts = sl::slicePoints(slices(bus, 1, 3), kFrames);
    REQUIRE(pts.count == 17);
    CHECK(pts.start(1) == 500);
    CHECK(sl::canDelete(slices(bus, 1, 3), 1, kFrames));
    CHECK_FALSE(sl::canDelete(slices(bus, 1, 3), 2, kFrames)); // a grid point

    // Moving grid point 2 (at 1000) past its neighbour clamps it just before slice 3's start.
    CHECK(sl::movePoint(bus, 1, 3, 2, 99999, kFrames));
    pts = sl::slicePoints(slices(bus, 1, 3), kFrames);
    CHECK(pts.start(2) == 1999);
    // Back onto its grid frame: no longer stored as moved.
    CHECK(sl::movePoint(bus, 1, 3, 2, 1000, kFrames));
    CHECK(sl::editedPoints(slices(bus, 1, 3)) == 1);

    CHECK(sl::deletePoint(bus, 1, 3, 1, kFrames));
    CHECK(sl::editedPoints(slices(bus, 1, 3)) == 0);
    CHECK_FALSE(sl::setArea(bus, 1, 3, 9, kFrames)); // clamps to the one area it has: no change
    CHECK(slices(bus, 1, 3).windowOffset == 0); // 16 slices: one area
    CHECK(sl::setCount(bus, 1, 3, 64));
    CHECK(slices(bus, 1, 3).gridCount == 64);
    CHECK(sl::setArea(bus, 1, 3, 3, kFrames));
    CHECK(slices(bus, 1, 3).windowOffset == 3);
    CHECK_FALSE(sl::setCount(bus, 1, 3, 64)); // no change

    while (bus.undo())
    {
    }
    CHECK(slices(bus, 1, 3) == before);
}

TEST_CASE("domain: a coarse slice move lands on the nearest zero crossing within the window", "[domain][slice]")
{
    constexpr std::int64_t kFrames = 2000;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buf(dsp::allocateSampleBuffer(kFrames, 1, 48000.0));
    REQUIRE(buf);
    float* x = dsp::writableChannel(buf.get(), 0);
    for (std::int64_t i = 0; i < kFrames; ++i)
        x[i] = i < 1010 ? 0.5f : -0.5f; // one crossing, at frame 1010
    CHECK(sl::windowFrames(*buf) == 240);
    CHECK(sl::nearestZeroCrossing(*buf, 1000, 240) == 1010);
    CHECK(sl::nearestZeroCrossing(*buf, 1000, 5) == 1000); // none in the window

    edit::CommandBus bus;
    slices(bus, 0, 0).gridCount = 2; // points 0 and 1000
    CHECK(sl::movePoint(bus, 0, 0, 1, 990, kFrames, buf.get()));
    CHECK(sl::slicePoints(slices(bus, 0, 0), kFrames).start(1) == 1010);
}

TEST_CASE("domain: sliceCount, default sliceColour (slice & 15) and undoable/redoable setSliceColour",
          "[domain][slice]")
{
    model::SliceSettings s;
    CHECK(sl::sliceCount(s) == 16); // default gridCount 0 -> validCount(0) = 16
    s.gridCount = 8;
    CHECK(sl::sliceCount(s) == 8);
    s.grids = {sl::kAddedTag, 500, 1, 200, sl::kAddedTag, 900};
    CHECK(sl::sliceCount(s) == 10);

    // Default palette wraps modulo 16; negative slice clamps to 0.
    for (int i = 0; i < 32; ++i)
        CHECK(sl::sliceColour(s, i) == (i & 15));
    CHECK(sl::sliceColour(s, -1) == 0);

    edit::CommandBus bus;
    // Out-of-range slice indices are rejected.
    CHECK_FALSE(sl::setSliceColour(bus, 0, 0, -1, 4));
    CHECK_FALSE(sl::setSliceColour(bus, 0, 0, sl::kMaxSlices, 4));

    // Set colour override (including modulo wrap for negative/large colour indices).
    CHECK(sl::setSliceColour(bus, 1, 2, 3, 12));
    CHECK(sl::sliceColour(slices(bus, 1, 2), 3) == 12);
    CHECK_FALSE(sl::setSliceColour(bus, 1, 2, 3, 12)); // no-op when already explicitly set to 12
    CHECK(sl::setSliceColour(bus, 1, 2, 3, -1));       // wraps to 15
    CHECK(sl::sliceColour(slices(bus, 1, 2), 3) == 15);
    CHECK(sl::sliceColour(slices(bus, 1, 2), 4) == 4);  // other slices keep default (slice & 15)

    // Undo and redo restore slice colours cleanly.
    CHECK(bus.undo());
    CHECK(sl::sliceColour(slices(bus, 1, 2), 3) == 12);
    CHECK(bus.undo());
    CHECK(sl::sliceColour(slices(bus, 1, 2), 3) == 3);
    CHECK(bus.redo());
    CHECK(sl::sliceColour(slices(bus, 1, 2), 3) == 12);
    CHECK(bus.redo());
    CHECK(sl::sliceColour(slices(bus, 1, 2), 3) == 15);
}

TEST_CASE("domain: applyAutoSlice detects transients on Int16 and Float32 buffers with single-step undo/redo",
          "[domain][slice][autoslice]")
{
    for (const auto storage : {dsp::SampleStorage::Int16, dsp::SampleStorage::Float32})
    {
        INFO("storage=" << (storage == dsp::SampleStorage::Int16 ? "Int16" : "Float32"));
        constexpr std::int64_t kFrames = 44100;
        std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buf(
            dsp::allocateSampleBuffer(kFrames, 1, 44100.0, storage));
        REQUIRE(buf);
        const std::int64_t hits[3] = {8000, 20000, 32000};
        for (const std::int64_t h : hits)
        {
            for (int k = 0; k < 400; ++k)
            {
                const float v = 0.8f * (1.0f - static_cast<float>(k) / 400.0f) *
                                static_cast<float>(std::sin(0.2 * static_cast<double>(k)));
                if (storage == dsp::SampleStorage::Int16)
                    dsp::writableChannel16(buf.get(), 0)[h + k] = static_cast<std::int16_t>(v * 32767.0f);
                else
                    dsp::writableChannel(buf.get(), 0)[h + k] = v;
            }
        }

        edit::CommandBus bus;
        REQUIRE(sl::setCount(bus, 0, 2, 8));
        const auto before = slices(bus, 0, 2);

        REQUIRE(sl::applyAutoSlice(bus, 0, 2, *buf, 0.6f, sl::kMaxSlices));
        const auto after = sl::slicePoints(slices(bus, 0, 2), kFrames);
        CHECK(after.count >= 3);
        CHECK(after.count <= sl::kMaxSlices);
        CHECK(after.start(0) == 0);
        // Repeat with identical buffer/parameters: no-op returns false.
        CHECK_FALSE(sl::applyAutoSlice(bus, 0, 2, *buf, 0.6f, sl::kMaxSlices));

        // Undo restores previous SliceSettings in one step; redo restores AUTO SLICE points.
        REQUIRE(bus.undo());
        CHECK(slices(bus, 0, 2) == before);
        REQUIRE(bus.redo());
        const auto redone = sl::slicePoints(slices(bus, 0, 2), kFrames);
        CHECK(redone.count == after.count);
        for (int i = 0; i < after.count; ++i)
            CHECK(redone.start(i) == after.start(i));
    }

    // Empty buffer rejected cleanly.
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> empty(
        dsp::allocateSampleBuffer(0, 1, 44100.0, dsp::SampleStorage::Float32));
    edit::CommandBus bus;
    CHECK_FALSE(sl::applyAutoSlice(bus, 0, 0, *empty));
}
