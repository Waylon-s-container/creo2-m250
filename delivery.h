#ifndef CREO2_DELIVERY_H
#define CREO2_DELIVERY_H

#include "bridge.h"

PRO_BEGIN_C_DECLS

ProError BridgeDeliver(ProMdl model, const char *format, const wchar_t *directory);
int BridgeDeliveryRestoreWindow(void);

PRO_END_C_DECLS

#endif
