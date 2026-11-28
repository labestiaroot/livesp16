/*
 * Clean-room LV2 Buf-Size C ABI header (ISC License).
 */
#ifndef LV2_BUF_SIZE_H_INCLUDED
#define LV2_BUF_SIZE_H_INCLUDED

#define LV2_BUF_SIZE_URI    "http://lv2plug.in/ns/ext/buf-size"
#define LV2_BUF_SIZE_PREFIX LV2_BUF_SIZE_URI "#"

#define LV2_BUF_SIZE__boundedBlockLength   LV2_BUF_SIZE_PREFIX "boundedBlockLength"
#define LV2_BUF_SIZE__fixedBlockLength     LV2_BUF_SIZE_PREFIX "fixedBlockLength"
#define LV2_BUF_SIZE__powerOf2BlockLength  LV2_BUF_SIZE_PREFIX "powerOf2BlockLength"
#define LV2_BUF_SIZE__coarseBlockLength    LV2_BUF_SIZE_PREFIX "coarseBlockLength"
#define LV2_BUF_SIZE__minBlockLength       LV2_BUF_SIZE_PREFIX "minBlockLength"
#define LV2_BUF_SIZE__maxBlockLength       LV2_BUF_SIZE_PREFIX "maxBlockLength"
#define LV2_BUF_SIZE__nominalBlockLength   LV2_BUF_SIZE_PREFIX "nominalBlockLength"
#define LV2_BUF_SIZE__sequenceSize         LV2_BUF_SIZE_PREFIX "sequenceSize"

#endif /* LV2_BUF_SIZE_H_INCLUDED */
