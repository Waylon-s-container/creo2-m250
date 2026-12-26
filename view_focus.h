#ifndef CREO2_VIEW_FOCUS_H
#define CREO2_VIEW_FOCUS_H

#include <ProToolkit.h>
#include <ProMdl.h>
#include "bridge.h"

PRO_BEGIN_C_DECLS

typedef struct BridgeFocusResult {
    const char *applied;
    double zoom;
    int window_id;
    ProError fallback_code;
    ProError activation_code;
    int activation_requested;
    int highlighted;
    int captured;
} BridgeFocusResult;

ProError BridgeFocusView(ProMdl model, const char *mode, int feature_id);
ProError BridgeFocusPair(ProAssembly assembly, const BridgeComponentPath *first, const BridgeComponentPath *second,
                         const Pro3dPnt *points, const wchar_t *jpeg_path);
void BridgeClearPairFocus(void);
const BridgeFocusResult *BridgeLastFocus(void);

PRO_END_C_DECLS

#endif
