#include <float.h>
#include <limits.h>
#include <ProParameter.h>
#include "bridge.h"
#include "model_parameters.h"

struct ParameterPage {
    int offset;
    int limit;
    int total;
    int returned;
};

static void ReplyParameterValue(ProParameter *parameter)
{
    ProParamvalue value = {0};
    ProError status = ProParameterScaledvalueGet(parameter, &value);
    if (status != PRO_TK_NO_ERROR) {
        ReplyAdd(",\"type\":\"unavailable\",\"value\":null,\"value_error\":%d", (int)status);
        return;
    }
    switch (value.type) {
    case PRO_PARAM_DOUBLE:
        ReplyAdd(",\"type\":\"double\",\"value\":");
        if (_finite(value.value.d_val)) ReplyAdd("%.17g", value.value.d_val);
        else ReplyAdd("null,\"error\":\"non_finite\"");
        break;
    case PRO_PARAM_STRING:
        ReplyAdd(",\"type\":\"string\",\"value\":");
        ReplyWideString(value.value.s_val);
        break;
    case PRO_PARAM_INTEGER:
        ReplyAdd(",\"type\":\"integer\",\"value\":%d", value.value.i_val);
        break;
    case PRO_PARAM_BOOLEAN:
        ReplyAdd(",\"type\":\"boolean\",\"value\":%s", value.value.l_val ? "true" : "false");
        break;
    case PRO_PARAM_NOTE_ID:
        ReplyAdd(",\"type\":\"note_id\",\"value\":%d", value.value.i_val);
        break;
    case PRO_PARAM_VOID:
        ReplyAdd(",\"type\":\"void\",\"value\":null");
        break;
    case PRO_PARAM_NOT_SET:
        ReplyAdd(",\"type\":\"not_set\",\"value\":null");
        break;
    default:
        ReplyAdd(",\"type\":\"unknown\",\"type_code\":%d,\"value\":null", (int)value.type);
        break;
    }
}

static ProError VisitParameter(ProParameter *parameter, ProError status, ProAppData data)
{
    struct ParameterPage *page = (struct ParameterPage *)data;
    ProUnititem units = {0};

    if (status != PRO_TK_NO_ERROR) return status;
    if (page->total == INT_MAX) return PRO_TK_MAX_LIMIT_REACHED;
    ++page->total;
    if (page->total <= page->offset || page->returned >= page->limit) return PRO_TK_NO_ERROR;

    ReplyAdd("%s{\"name\":", page->returned ? "," : "");
    ReplyWideString(parameter->id);
    ReplyParameterValue(parameter);
    status = ProParameterUnitsGet(parameter, &units);
    ReplyAdd(",\"unit\":");
    if (status == PRO_TK_NO_ERROR && units.name[0]) ReplyWideString(units.name);
    else ReplyAdd("null");
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND)
        ReplyAdd(",\"unit_error\":%d", (int)status);
    ReplyAdd("}");
    ++page->returned;
    return PRO_TK_NO_ERROR;
}

ProError BridgeReadParameters(ProMdl model, int offset, int limit)
{
    struct ParameterPage page = {0};
    ProModelitem owner;
    ProError status;

    BridgeSetStage("validate_parameter_page");
    if (!model || offset < 0 || limit < 1 || limit > 100) return PRO_TK_BAD_INPUTS;
    page.offset = offset;
    page.limit = limit;
    BridgeSetStage("resolve_model_parameter_owner");
    status = ProMdlToModelitem(model, &owner);
    if (status != PRO_TK_NO_ERROR) return status;

    BridgeSetStage("visit_model_parameters");
    ReplyAdd(",\"parameters\":[");
    status = ProParameterVisit(&owner, NULL, VisitParameter, &page);
    if (status != PRO_TK_NO_ERROR && !(status == PRO_TK_E_NOT_FOUND && !page.total)) return status;
    ReplyAdd("],\"total\":%d,\"next_offset\":", page.total);
    if (page.total - offset > page.returned) ReplyAdd("%d", offset + page.returned);
    else ReplyAdd("null");
    return PRO_TK_NO_ERROR;
}
