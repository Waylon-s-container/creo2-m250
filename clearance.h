#ifndef CREO2_CLEARANCE_H
#define CREO2_CLEARANCE_H

#include "bridge.h"

PRO_BEGIN_C_DECLS

typedef struct BridgeClearance {
    double distance_mm;
    Pro3dPnt points[2];
    int points_valid;
    int interference;
    int volume_valid;
    double volume_mm3;
} BridgeClearance;

#define BRIDGE_MAX_EXCLUSIONS 16

typedef struct BridgePathPair {
    BridgeComponentPath first;
    BridgeComponentPath second;
} BridgePathPair;

typedef struct BridgeClearanceQuery {
    BridgePathPair scope;
    BridgePathPair excluded[BRIDGE_MAX_EXCLUSIONS];
    int excluded_count;
    int single;
    int keepout;
    double threshold;
} BridgeClearanceQuery;

typedef struct BridgeClearanceTarget {
    BridgePathPair paths;
    BridgeClearance measurement;
} BridgeClearanceTarget;

ProError BridgeClearanceBegin(ProAssembly assembly, BridgeAssemblyBom *bom);
ProError BridgeClearanceMeasure(ProAssembly assembly, const BridgeAssemblyBom *bom,
                                const BridgeComponentPath *first, const BridgeComponentPath *second,
                                BridgeClearance *result);
ProError BridgeClearanceScan(ProAssembly assembly, const BridgeClearanceQuery *query, BridgeClearanceTarget *target);
ProError BridgeComponentFrame(ProAssembly root, const BridgeComponentPath *path, ProMdl *model, ProMatrix frame);
void ReplyInterferenceComponent(const BridgeComponentPath *path, const wchar_t *name);
const char *BridgeCurrentStage(void);

PRO_END_C_DECLS

#endif
