#ifndef CREO2_PATTERN_EDIT_H
#define CREO2_PATTERN_EDIT_H

#include "bridge.h"

PRO_BEGIN_C_DECLS

ProError BridgeHolePatternGetCount(ProSolid solid, int seed_feature_id, int *count, int *pattern_id);
ProError BridgeLinearPatternCreate(ProSolid solid, int seed_feature_id, int datum_plane_id,
                                   double spacing_mm, int count, int second_datum_plane_id,
                                   double second_spacing_mm, int second_count, int *pattern_id);
ProError BridgeMirrorQuiltCreate(ProSolid solid, int quilt_id, int datum_plane_id, int *feature_id);

PRO_END_C_DECLS

#endif
