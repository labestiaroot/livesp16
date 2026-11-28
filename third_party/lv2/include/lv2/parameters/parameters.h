/*
 * Clean-room LV2 Parameters C ABI header (ISC License).
 */
#ifndef LV2_PARAMETERS_H_INCLUDED
#define LV2_PARAMETERS_H_INCLUDED

#define LV2_PARAMETERS_URI    "http://lv2plug.in/ns/ext/parameters"
#define LV2_PARAMETERS_PREFIX LV2_PARAMETERS_URI "#"

#define LV2_PARAMETERS__gain       LV2_PARAMETERS_PREFIX "gain"
#define LV2_PARAMETERS__sampleRate LV2_PARAMETERS_PREFIX "sampleRate"
#define LV2_PARAMETERS__dryWetRatio LV2_PARAMETERS_PREFIX "dryWetRatio"
#define LV2_PARAMETERS__bypass     LV2_PARAMETERS_PREFIX "bypass"

#endif /* LV2_PARAMETERS_H_INCLUDED */
