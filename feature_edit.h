#ifndef CREO2_FEATURE_EDIT_H
#define CREO2_FEATURE_EDIT_H

#include "bridge.h"

ProError BridgeFeatureState(ProSolid solid, int id, int resume, int preview);
ProError BridgeSketchConstraints(ProSolid solid, int id);
ProError BridgeSheetInfo(ProSolid solid);
ProError BridgeRegenVerified(ProSolid solid);
ProError BridgeFlipExtrusion(ProSolid solid, int id, int preview);
ProError BridgeThicken(ProSolid solid, int quilt_id, double thickness, int side, int *id);

#endif
