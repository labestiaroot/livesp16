// SPEC-PNL-06 & SPEC-TCH-03: RX[5] bit 6 USB STOP edge and LCD touch calibration/debounce.
#include "PanelTestFrames.h"
#include "platform/imx6/panel/PanelCodec.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>

using namespace platform::imx6::panel;

TEST_CASE("panel: RX[5] bit 6 emits UsbStop edge outside EventBatch without false triggers", "[panel][pnl06]")
{
    PanelDecoder dec;
    EventBatch batch;

    paneltest::RxFrame f;
    dec.decode(f.finish(), 0.0, batch);
    CHECK(dec.takeUsbStopEdge() == 0);

    // Press USB STOP (RX[5] bit 6)
    f.button(5, 6, true);
    batch.count = 0;
    dec.decode(f.finish(), 3.0, batch);
    CHECK(dec.takeUsbStopEdge() == 1);
    CHECK(dec.takeUsbStopEdge() == 0); // consumed
    // System key stays out of logical EventBatch
    for (int i = 0; i < batch.count; ++i)
        CHECK(batch.events[static_cast<std::size_t>(i)].control != io::Control::UsbStop);

    // Held across another frame -> no repeated edge
    batch.count = 0;
    dec.decode(f.finish(), 6.0, batch);
    CHECK(dec.takeUsbStopEdge() == 0);

    // Release -> -1 edge
    f.button(5, 6, false);
    batch.count = 0;
    dec.decode(f.finish(), 9.0, batch);
    CHECK(dec.takeUsbStopEdge() == -1);
    CHECK(dec.takeUsbStopEdge() == 0);
}

TEST_CASE("panel: touch calibration parser rejects malformed/NaN input and debounce honours 3 vs 4 frames",
          "[panel][fuzz][tch03]")
{
    TouchCalibration cal;
    REQUIRE(parseTouchCalibration("940 72 87 866", cal));
    CHECK(cal.rawLeft == 940);
    CHECK(cal.rawRight == 72);
    CHECK(cal.rawTop == 87);
    CHECK(cal.rawBottom == 866);
    CHECK(isValidTouchCalibration(cal));

    // Malformed / NaN / degenerate / injection fuzz vectors leave cal untouched
    const TouchCalibration snapshot = cal;
    for (const char* bad : {"", "NaN 72 87 866", "100 100 87 866", "940 72 200 200", "940 72 87", "abc def ghi jkl",
                            "-5 72 87 866", "940 72 87 5000"})
    {
        TouchCalibration probe = snapshot;
        CHECK_FALSE(parseTouchCalibration(bad, probe));
        CHECK(probe.rawLeft == snapshot.rawLeft);
        CHECK(probe.rawRight == snapshot.rawRight);
        CHECK(probe.rawTop == snapshot.rawTop);
        CHECK(probe.rawBottom == snapshot.rawBottom);
    }

    int sx = 0, sy = 0;
    PanelDecoder::touchToScreen(cal, cal.rawLeft, cal.rawTop, sx, sy);
    CHECK(sx == cal.offsetX);
    CHECK(sy == cal.offsetY);
    PanelDecoder::touchToScreen(cal, cal.rawRight, cal.rawBottom, sx, sy);
    CHECK(sx == cal.offsetX + cal.spanX);
    CHECK(sy == cal.offsetY + cal.spanY);

    // Debounce 3 vs 4 frames
    for (int wantFrames : {3, 4})
    {
        PanelDecoder dec;
        dec.setTouchDebounceFrames(wantFrames);
        CHECK(dec.config().touchStableFrames == wantFrames);

        paneltest::RxFrame f;
        f.touch(500, 450);
        EventBatch batch;
        int downAtFrame = -1;
        for (int frameIdx = 1; frameIdx <= 5; ++frameIdx)
        {
            batch.count = 0;
            dec.decode(f.finish(), static_cast<double>(frameIdx) * 3.0, batch);
            for (int i = 0; i < batch.count; ++i)
            {
                const auto& ev = batch.events[static_cast<std::size_t>(i)];
                if (ev.control == io::Control::Screen && ev.kind == io::ControlEvent::Kind::Touch && ev.value == 1)
                    downAtFrame = frameIdx;
            }
        }
        CHECK(downAtFrame == wantFrames);
    }
}
