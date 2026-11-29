// Every effect kernel header compiles on its own (the effects include them one by one).
#include "dsp/kernels/afs_ladder.h"
#include "dsp/kernels/chorus_params.h"
#include "dsp/kernels/compressor_kernels.h"
#include "dsp/kernels/delay_kernels.h"
#include "dsp/kernels/ducker_tables.h"
#include "dsp/kernels/eq2_shelf.h"
#include "dsp/kernels/filter_blocks.h"
#include "dsp/kernels/filter_fdlibm.h"
#include "dsp/kernels/lofi_biquad.h"
#include "dsp/kernels/phaser_tanf.h"
#include "dsp/kernels/reverb_kernels.h"
#include "dsp/kernels/vpitch_kernels.h"

#include <catch_amalgamated.hpp>

TEST_CASE("dsp.kernels: the effect kernel headers compile", "[dsp]")
{
    SUCCEED();
}
