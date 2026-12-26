#ifndef CREO2_SPATIAL_PROPERTIES_H
#define CREO2_SPATIAL_PROPERTIES_H

#include <ProSolid.h>

PRO_BEGIN_C_DECLS

ProError BridgeReadMass(ProSolid solid, const ProMatrix to_root);
ProError BridgeComputeBounds(ProSolid solid, const ProMatrix to_root, Pro3dPnt local[2], Pro3dPnt root[2]);
ProError BridgeReadBounds(ProSolid solid, const ProMatrix to_root);

PRO_END_C_DECLS

#endif
