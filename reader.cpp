#include <stdio.h>
#include <string.h>
#include <ProCore.h>
#include <ProUtil.h>
#include "bridge.h"

static int ReportFailure(const char *stage, ProError result)
{
    printf("\nCREO_MCP_RESULT {\"ok\":false,\"code\":%d,\"stage\":\"%s\"}\n", (int)result, stage);
    return 0;
}

static ProError VerifyRelease(void)
{
    int release = 0;
    char *datecode = NULL;
    ProError result = ProEngineerReleaseNumericversionGet(&release);
    if (result == PRO_TK_NO_ERROR) result = ProEngineerDisplaydatecodeGet(&datecode);
    if (result == PRO_TK_NO_ERROR && (release != 31 || !datecode || strcmp(datecode, "M250")))
        result = PRO_TK_APP_VERSION_MISMATCH;
    if (datecode) ProStringFree(datecode);
    return result;
}

int main(int argc, char **argv)
{
    if (argc != 2 && argc != 3) return ReportFailure("validate_desktop_read_request", PRO_TK_BAD_INPUTS);
    char local[] = "";
    ProProcessHandle connection;
    ProBoolean random = PRO_B_FALSE;
    ProError result = ProEngineerConnect(local, local, local, NULL, PRO_B_FALSE, 4, &random, &connection);
    if (result != PRO_TK_NO_ERROR) return ReportFailure("connect_desktop_creo", result);

    result = VerifyRelease();
    const char *reply = NULL;
    if (result == PRO_TK_NO_ERROR) reply = BridgeDesktopRead(argv[1], argc == 3 ? argv[2] : NULL);
    ProError closed = ProEngineerDisconnect(&connection, 3);
    if (result != PRO_TK_NO_ERROR) return ReportFailure("verify_creo_2_m250", result);
    if (closed != PRO_TK_NO_ERROR) return ReportFailure("disconnect_desktop_creo", closed);
    printf("\nCREO_MCP_RESULT %s", reply);
    return 0;
}
