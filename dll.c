#include "bridge.h"

__declspec(dllexport) int user_initialize(int argc, char **argv, char *version,
                                          char *build, wchar_t error[80])
{
    return BridgeInitialize(argc, argv, version, build, error);
}

__declspec(dllexport) void user_terminate(void)
{
    BridgeTerminate();
}
