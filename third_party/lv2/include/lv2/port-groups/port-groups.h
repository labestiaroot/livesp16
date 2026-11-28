/*
 * Clean-room LV2 Port Groups C ABI header (ISC License).
 */
#ifndef LV2_PORT_GROUPS_H_INCLUDED
#define LV2_PORT_GROUPS_H_INCLUDED

#define LV2_PORT_GROUPS_URI    "http://lv2plug.in/ns/ext/port-groups"
#define LV2_PORT_GROUPS_PREFIX LV2_PORT_GROUPS_URI "#"

#define LV2_PORT_GROUPS__group       LV2_PORT_GROUPS_PREFIX "group"
#define LV2_PORT_GROUPS__sideChainOf LV2_PORT_GROUPS_PREFIX "sideChainOf"
#define LV2_PORT_GROUPS__mainInput   LV2_PORT_GROUPS_PREFIX "mainInput"
#define LV2_PORT_GROUPS__mainOutput  LV2_PORT_GROUPS_PREFIX "mainOutput"
#define LV2_PORT_GROUPS__StereoGroup LV2_PORT_GROUPS_PREFIX "StereoGroup"

#endif /* LV2_PORT_GROUPS_H_INCLUDED */
