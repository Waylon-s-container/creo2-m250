#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <ProArray.h>
#include <ProAxis.h>
#include <ProAsmcomp.h>
#include <ProAsmcomppath.h>
#include <ProContour.h>
#include <ProCurve.h>
#include <ProCsys.h>
#include <ProDimension.h>
#include <ProEdge.h>
#include <ProExpldstate.h>
#include <ProElement.h>
#include <ProElemId.h>
#include <ProFeatForm.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProGeomitemdata.h>
#include <ProMdl.h>
#include <ProMdlUnits.h>
#include <ProModelitem.h>
#include <ProNotify.h>
#include <ProParameter.h>
#include <ProPattern.h>
#include <ProQuilt.h>
#include <ProRegularUnbend.h>
#include <ProRelSet.h>
#include <ProSection.h>
#include <ProSheetmetal.h>
#include <ProSurface.h>
#include <ProUtil.h>
#include <ProVerstamp.h>
#include <ProWindows.h>
#include "bridge.h"
#include "model_parameters.h"
#include "spatial_properties.h"
#include "view_focus.h"
#include "clearance.h"
#include "feature_edit.h"
#include "pattern_edit.h"
#include "delivery.h"

#define REQUEST_SIZE 16384
#define RESPONSE_SIZE (2 * 1024 * 1024)
#define BRIDGE_PROTOCOL 9
#define BRIDGE_VERSION "2.2.0"
#define CONSTRAINT_FIELDS 9
#define EXPLODE_MOVE_FIELDS 4
#define REQUEST_FIELDS (3 + BRIDGE_MAX_CONSTRAINTS * CONSTRAINT_FIELDS)
#define ERR_OUTSIDE_SESSION -10001
#define ERR_WRONG_UNITS -10002
#define ERR_OUTPUT_LIMIT -10003
#define ERR_DIRTY_RELOAD -10004
#define DEFER_RELOAD -10005
#define ERR_DIMENSION_RECOVERY -10006
#define ERR_DIMENSION_UNIT -10007
#define ERR_STALE_REQUEST -10008
#define ERR_AMBIGUOUS_DIMENSION -10009
#define RELOAD_WAIT_MS 6000

static ProPath session_path, model_path, queue_path, template_path, sheet_template_path, assembly_template_path, ready_path;
static char session_epoch[33];
static ProName tracked_name, reload_name;
static ProMdl tracked_model;
static ProMdlType tracked_type = PRO_MDL_UNUSED;
typedef struct ManagedPart {
    ProName name;
    ProMdl model;
    ProMdlType type;
    struct ManagedPart *next;
} ManagedPart;
static ManagedPart *managed_parts;
static wchar_t reload_reply[PRO_PATH_SIZE];
static ProMdl reload_model;
static ProMdlType reload_type = PRO_MDL_UNUSED;
static DWORD reload_started;
static unsigned __int64 reload_deadline;
static int reload_erase_requested;
static UINT_PTR timer_id;
static int busy;
static char current_stage[PRO_PATH_SIZE * 4] = "initialize";
static _locale_t wire_locale;
static char response[RESPONSE_SIZE];
static size_t response_length;
static int response_full;
static const char *follow_mode = "auto";
static int repaint_window = PRO_VALUE_UNUSED;
static ProMdl repaint_model;
static const ProMatrix identity_frame = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
static void ReplyVersionStamp(ProMdl model);

void BridgeSetStage(const char *stage)
{
    strncpy_s(current_stage, sizeof(current_stage), stage, _TRUNCATE);
}

const char *BridgeCurrentStage(void)
{
    return current_stage;
}

static void ReplyReset(void)
{
    response[0] = '\0';
    response_length = 0;
    response_full = 0;
}

void ReplyAdd(const char *format, ...)
{
    int count;
    va_list arguments;
    if (response_full) return;
    va_start(arguments, format);
    count = _vsnprintf_s_l(response + response_length, RESPONSE_SIZE - response_length,
                           _TRUNCATE, format, wire_locale, arguments);
    va_end(arguments);
    if (count < 0 || (size_t)count >= RESPONSE_SIZE - response_length) {
        response_full = 1;
        return;
    }
    response_length += count;
}

void ReplyWideString(const wchar_t *value)
{
    ReplyAdd("\"");
    for (; *value && !response_full; ++value) {
        if (*value == L'"' || *value == L'\\') ReplyAdd("\\%c", (char)*value);
        else if (*value >= 32 && *value <= 126) ReplyAdd("%c", (char)*value);
        else ReplyAdd("\\u%04x", (unsigned)*value);
    }
    ReplyAdd("\"");
}

void ReplyVector(const double *vector)
{
    if (_finite(vector[0]) && _finite(vector[1]) && _finite(vector[2]))
        ReplyAdd("[%.17g,%.17g,%.17g]", vector[0], vector[1], vector[2]);
    else ReplyAdd("null");
}

static void ReplyPlaneFrame(const double *origin, const double *u_axis,
                            const double *v_axis, const double *normal)
{
    ReplyAdd("\"origin_mm\":");
    ReplyVector(origin);
    ReplyAdd(",\"u_axis\":");
    ReplyVector(u_axis);
    ReplyAdd(",\"v_axis\":");
    ReplyVector(v_axis);
    ReplyAdd(",\"normal\":");
    ReplyVector(normal);
}

static void ReplySketchFrame(ProFeature *feature)
{
    ProSection section = NULL;
    ProMatrix location;

    if (ProFeatureSectionCopy(feature, 0, &section) != PRO_TK_NO_ERROR) return;
    if (ProSectionLocationGet(section, location) == PRO_TK_NO_ERROR) {
        ReplyAdd(",\"section_frame\":{");
        ReplyPlaneFrame(location[3], location[0], location[1], location[2]);
        ReplyAdd("}");
    }
    ProSectionFree(&section);
}

static int JoinPath(ProPath result, const wchar_t *directory, const wchar_t *name)
{
    return _snwprintf_s(result, PRO_PATH_SIZE, _TRUNCATE, L"%ls\\%ls", directory, name) >= 0;
}

static int WriteAtomic(const wchar_t *destination)
{
    ProPath temporary;
    FILE *stream;
    int written;
    if (_snwprintf_s(temporary, PRO_PATH_SIZE, _TRUNCATE, L"%ls.tmp", destination) < 0) return 0;
    if (_wfopen_s(&stream, temporary, L"wb") != 0) return 0;
    written = fwrite(response, 1, response_length, stream) == response_length;
    written = (fclose(stream) == 0) && written;
    if (written) written = MoveFileExW(temporary, destination, MOVEFILE_REPLACE_EXISTING) != 0;
    if (!written) DeleteFileW(temporary);
    return written;
}

static int ParseIdentifier(const char *text, ProName name, int allow_hyphen)
{
    size_t index;
    size_t count = strlen(text);
    if (!count || count > 30 || text[0] < 'a' || text[0] > 'z') return 0;
    for (index = 0; index < count; ++index) {
        if (!(text[index] >= 'a' && text[index] <= 'z') &&
            !(text[index] >= '0' && text[index] <= '9') && text[index] != '_' &&
            !(allow_hyphen && text[index] == '-')) return 0;
        name[index] = (wchar_t)text[index];
    }
    name[count] = L'\0';
    return 1;
}

static int ParseName(const char *text, ProName name)
{
    if (!ParseIdentifier(text, name, 1)) return 0;
    if (!strcmp(text, "con") || !strcmp(text, "prn") || !strcmp(text, "aux") ||
        !strcmp(text, "nul") || !strcmp(text, "mmns_part_solid") || !strcmp(text, "mmns_part_sheetmetal")) return 0;
    return strlen(text) != 4 || (strncmp(text, "com", 3) && strncmp(text, "lpt", 3)) ||
           text[3] < '0' || text[3] > '9';
}

static int HexDigit(char digit)
{
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
    return -1;
}

static int ParseReadText(const char *text, wchar_t *value, int capacity)
{
    char utf8[PRO_LINE_SIZE * 3];
    size_t index, length;
    if (*text == '~') {
        ++text;
        length = strlen(text);
        if (length % 2 || length / 2 >= sizeof(utf8)) return 0;
        for (index = 0; index < length; index += 2) {
            int high = HexDigit(text[index]), low = HexDigit(text[index + 1]);
            if (high < 0 || low < 0 || (!high && !low)) return 0;
            utf8[index / 2] = (char)(high * 16 + low);
        }
        utf8[length / 2] = '\0';
        text = utf8;
    }
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, value, capacity) > 0;
}

static int ParseReadName(const char *text, ProName name, int query)
{
    size_t index, length;
    if (!ParseReadText(text, name, PRO_NAME_SIZE)) return 0;
    length = wcslen(name);
    if (!length || length > 31) return 0;
    for (index = 0; index < length; ++index) {
        wchar_t ch = name[index];
        if (ch >= L'A' && ch <= L'Z') name[index] = (wchar_t)(ch + L'a' - L'A');
        else if (!(ch >= L'a' && ch <= L'z') && !(ch >= L'0' && ch <= L'9') &&
                 !(ch >= 0x3400 && ch <= 0x4dbf) && !(ch >= 0x4e00 && ch <= 0x9fff) &&
                 !((query || index) && (ch == L'-' || ch == L'_'))) return 0;
    }
    if (query) return 1;
    if (!wcscmp(name, L"con") || !wcscmp(name, L"prn") || !wcscmp(name, L"aux") ||
        !wcscmp(name, L"nul") || !wcscmp(name, L"mmns_part_solid") || !wcscmp(name, L"mmns_part_sheetmetal")) return 0;
    return length != 4 || (wcsncmp(name, L"com", 3) && wcsncmp(name, L"lpt", 3)) ||
           name[3] < L'0' || name[3] > L'9';
}

static int ParseInteger(const char *text, int minimum, int *output)
{
    unsigned long parsed;
    char *end;
    if (*text < '0' || *text > '9') return 0;
    parsed = strtoul(text, &end, 10);
    if (*end || parsed > INT_MAX || parsed < (unsigned long)minimum) return 0;
    *output = (int)parsed;
    return 1;
}

static int ParseDimensionSymbol(const char *text, ProName symbol)
{
    size_t index, length = strlen(text);
    if (!length || length >= PRO_NAME_SIZE) return 0;
    for (index = 0; index < length; ++index) {
        char character = text[index];
        if (character != '_' && !(character >= 'A' && character <= 'Z') &&
            !(character >= 'a' && character <= 'z') &&
            !(index > 0 && character >= '0' && character <= '9')) return 0;
        symbol[index] = (wchar_t)character;
    }
    symbol[length] = L'\0';
    return 1;
}

static int ParseLength(const char *text, int signed_coordinate, double *output)
{
    char *end;
    double value = _strtod_l(text, &end, wire_locale);
    if (end == text || *end || !_finite(value) || fabs(value) > 100000 ||
        (!signed_coordinate && value <= 0)) return 0;
    *output = value;
    return 1;
}

static int FindSavedModel(const wchar_t *name, const wchar_t *extension, ProPath selected);

static int FindSavedPart(const wchar_t *name, ProPath selected)
{
    return FindSavedModel(name, L"prt", selected);
}

static int FindSavedAssembly(const wchar_t *name, ProPath selected)
{
    return FindSavedModel(name, L"asm", selected);
}

static const wchar_t *ModelExtension(ProMdlType type)
{
    return type == PRO_MDL_ASSEMBLY ? L"asm" : L"prt";
}

static int FindSavedTarget(const wchar_t *name, ProMdlType type, ProPath selected)
{
    return FindSavedModel(name, ModelExtension(type), selected);
}

static int FindSavedModel(const wchar_t *name, const wchar_t *extension, ProPath selected)
{
    ProPath pattern, name_stem;
    WIN32_FIND_DATAW entry;
    HANDLE search;
    size_t stem_length;
    unsigned long latest = 0;
    int found = 0;
    if (_snwprintf_s(name_stem, PRO_PATH_SIZE, _TRUNCATE, L"%ls.%ls", name, extension) < 0) return 0;
    stem_length = wcslen(name_stem);
    if (_snwprintf_s(pattern, PRO_PATH_SIZE, _TRUNCATE, L"%ls\\%ls*", model_path, name_stem) < 0) return 0;
    search = FindFirstFileW(pattern, &entry);
    if (search == INVALID_HANDLE_VALUE) return 0;
    do {
        const wchar_t *suffix = entry.cFileName + stem_length;
        unsigned long revision = 0;
        wchar_t *end;
        if ((entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            _wcsnicmp(entry.cFileName, name_stem, stem_length)) continue;
        if (*suffix) {
            if (suffix[0] != L'.' || suffix[1] < L'0' || suffix[1] > L'9') continue;
            revision = wcstoul(suffix + 1, &end, 10);
            if (*end) continue;
        }
        if (!found || revision > latest) {
            found = JoinPath(selected, model_path, entry.cFileName);
            latest = revision;
        }
    } while (FindNextFileW(search, &entry));
    FindClose(search);
    return found;
}

static ProError ConfirmMetric(ProMdl model)
{
    ProUnitsystem system;
    ProUnititem length, millimeters;
    ProUnitConversion conversion = {0};
    ProError result;
    ProName millimeter_name = L"mm";
    BridgeSetStage("check_millimeter_units");
    result = ProMdlPrincipalunitsystemGet(model, &system);
    if (result == PRO_TK_NO_ERROR) result = ProUnitsystemUnitGet(&system, PRO_UNITTYPE_LENGTH, &length);
    if (result == PRO_TK_NO_ERROR && !_wcsicmp(length.name, L"mm")) return PRO_TK_NO_ERROR;
    if (result == PRO_TK_NO_ERROR) result = ProUnitInit(model, millimeter_name, &millimeters);
    if (result == PRO_TK_NO_ERROR) result = ProUnitConversionCalculate(&length, &millimeters, &conversion);
    if (result != PRO_TK_NO_ERROR) return result;
    return fabs(conversion.scale - 1.0) < 1e-9 && fabs(conversion.offset) < 1e-9
        ? PRO_TK_NO_ERROR : ERR_WRONG_UNITS;
}

static void ReplyFocus(ProMdl model, ProError status, const BridgeFocusResult *focus)
{
    ReplyAdd(",\"view\":{\"applied\":\"%s\",\"zoom\":%.17g,\"follow\":\"%s\",\"window_id\":%d,"
             "\"fallback_code\":%d,\"activation_code\":%d,\"code\":%d,\"highlighted\":%s,\"captured\":%s}",
             focus->applied, focus->zoom, follow_mode, focus->window_id,
             (int)focus->fallback_code, (int)focus->activation_code, (int)status,
             focus->highlighted ? "true" : "false", focus->captured ? "true" : "false");
    if (status == PRO_TK_NO_ERROR && focus->activation_requested && !focus->highlighted) {
        repaint_window = focus->window_id;
        repaint_model = model;
    }
}

static void FollowEdit(ProMdl model, int feature_id)
{
    ProError status;
    if (!strcmp(follow_mode, "off")) {
        BridgeFocusResult focus = {"none", 0.0, PRO_VALUE_UNUSED, PRO_TK_NO_ERROR, PRO_TK_NO_ERROR, 0, 0, 0};
        int current;
        ProMatrix zoom;
        BridgeClearPairFocus();
        status = ProMdlWindowGet(model, &focus.window_id);
        if (status == PRO_TK_NO_ERROR && ProWindowCurrentGet(&current) == PRO_TK_NO_ERROR &&
            current == focus.window_id) {
            status = ProWindowRefresh(current);
            if (status == PRO_TK_NO_ERROR) status = ProWindowDeviceFlush(NULL);
            if (status == PRO_TK_NO_ERROR) focus.applied = "refresh";
            if (ProWindowCurrentMatrixGet(zoom) == PRO_TK_NO_ERROR && _finite(zoom[0][0]) && zoom[0][0] > 0.0)
                focus.zoom = zoom[0][0];
        } else if (status == PRO_TK_E_NOT_FOUND) status = PRO_TK_NO_ERROR;
        ReplyFocus(model, status, &focus);
        return;
    }
    status = BridgeFocusView(model, follow_mode, !strcmp(follow_mode, "auto") ? feature_id : 0);
    ReplyFocus(model, status, BridgeLastFocus());
}

void BridgeRefitCurrentView(ProMdl model)
{
    FollowEdit(model, 0);
}

static ProError DisplayPart(ProMdl model, int refit)
{
    ProError result;
    int window;
    result = ProMdlDisplay(model);
    if (result != PRO_TK_NO_ERROR) return result;
    if (refit) {
        BridgeRefitCurrentView(model);
        return PRO_TK_NO_ERROR;
    }
    if (ProMdlWindowGet(model, &window) == PRO_TK_NO_ERROR) {
        ProWindowCurrentSet(window);
        ProWindowActivate(window);
    }
    return PRO_TK_NO_ERROR;
}

static ProError DisplayTracked(ProMdl model, const wchar_t *name)
{
    ProError result = ConfirmMetric(model);
    if (result != PRO_TK_NO_ERROR) return result;
    BridgeSetStage("display_part");
    result = DisplayPart(model, 1);
    if (result != PRO_TK_NO_ERROR) return result;
    tracked_model = model;
    wcscpy_s(tracked_name, PRO_NAME_SIZE, name);
    ProMdlTypeGet(model, &tracked_type);
    return PRO_TK_NO_ERROR;
}

static ProError TrackedModel(ProName name, ProMdlType type, ProMdl *model)
{
    ProError result;
    ManagedPart *managed;
    BridgeSetStage(type == PRO_MDL_ASSEMBLY ? "target_assembly_in_bridge_session" : "target_part_in_bridge_session");
    for (managed = managed_parts; managed != NULL; managed = managed->next) {
        if (managed->type != type || _wcsicmp(name, managed->name)) continue;
        *model = managed->model;
        return ConfirmMetric(*model);
    }
    if (!tracked_model || tracked_type != type || _wcsicmp(name, tracked_name)) return ERR_OUTSIDE_SESSION;
    result = ProMdlInit(name, type, model);
    if (result != PRO_TK_NO_ERROR) return result;
    if (*model != tracked_model) return ERR_OUTSIDE_SESSION;
    return ConfirmMetric(*model);
}

static ProError TrackedPart(ProName name, ProMdl *model)
{
    return TrackedModel(name, PRO_MDL_PART, model);
}

static ProError TrackedAssembly(ProName name, ProMdl *model)
{
    return TrackedModel(name, PRO_MDL_ASSEMBLY, model);
}

static int IsManagedPart(ProMdl model, const wchar_t *name)
{
    ManagedPart *item;
    for (item = managed_parts; item != NULL; item = item->next) {
        if (item->model == model && !_wcsicmp(item->name, name)) return 1;
    }
    return 0;
}

static void ForgetManagedPart(const wchar_t *name, ProMdlType type)
{
    ManagedPart **entry;
    for (entry = &managed_parts; *entry != NULL; entry = &(*entry)->next) {
        if ((*entry)->type == type && !_wcsicmp((*entry)->name, name)) {
            ManagedPart *item = *entry;
            *entry = item->next;
            free(item);
            break;
        }
    }
    if (tracked_model != NULL && tracked_type == type && !_wcsicmp(tracked_name, name)) {
        tracked_model = NULL;
        tracked_type = PRO_MDL_UNUSED;
        tracked_name[0] = L'\0';
    }
}

static ProError ManageLoadedModel(ManagedPart *entry, ProError result, ProMdl model,
                                 const wchar_t *name, ProMdlType type)
{
    if (result != PRO_TK_NO_ERROR) {
        free(entry);
        return result;
    }
    ForgetManagedPart(name, type);
    wcscpy_s(entry->name, PRO_NAME_SIZE, name);
    entry->model = model;
    entry->type = type;
    entry->next = managed_parts;
    managed_parts = entry;
    return PRO_TK_NO_ERROR;
}

static ProError ManagePart(ManagedPart *entry, ProError result, ProMdl model,
                           const wchar_t *name, ProMdlType type)
{
    result = ManageLoadedModel(entry, result, model, name, type);
    return result == PRO_TK_NO_ERROR ? DisplayTracked(model, name) : result;
}

static ProError CheckModelOrigin(ProMdl model, int allow_subdirectories)
{
    ProMdldata source = {0};
    const wchar_t *expected = model_path;
    size_t length, expected_length;
    wchar_t *separator;
    ProError result = ProMdlDataGet(model, &source);
    if (result != PRO_TK_NO_ERROR) return result;
    if (source.host[0] || !source.path[0]) return ERR_OUTSIDE_SESSION;
    for (separator = source.path; *separator; ++separator)
        if (*separator == L'/') *separator = L'\\';
    if (source.device[0]) {
        if (model_path[1] != L':' || _wcsnicmp(source.device, model_path, 1) ||
            (source.device[1] && (source.device[1] != L':' || source.device[2])))
            return ERR_OUTSIDE_SESSION;
        if (source.path[0] == L'\\') expected += 2;
    }
    length = wcslen(source.path);
    while (length && source.path[length - 1] == L'\\') source.path[--length] = L'\0';
    if (!_wcsicmp(source.path, expected)) return PRO_TK_NO_ERROR;
    expected_length = wcslen(expected);
    if (allow_subdirectories && length > expected_length && source.path[expected_length] == L'\\' &&
        !_wcsnicmp(source.path, expected, expected_length) && !wcsstr(source.path, L"\\.."))
        return PRO_TK_NO_ERROR;
    return ERR_OUTSIDE_SESSION;
}

static ProError LoadComponentModel(ProName name, ProMdl *model)
{
    ProPath path;
    ProMdlType type;
    ProError result;
    ManagedPart *entry = NULL;
    if (model == NULL) return PRO_TK_BAD_INPUTS;
    if (tracked_model != NULL && !_wcsicmp(name, tracked_name) &&
        (tracked_type == PRO_MDL_PART || tracked_type == PRO_MDL_ASSEMBLY)) {
        *model = tracked_model;
        return ConfirmMetric(*model);
    }
    result = ProMdlInit(name, PRO_MDL_PART, model);
    if (result == PRO_TK_NO_ERROR) {
        result = CheckModelOrigin(*model, 1);
        if (result != PRO_TK_NO_ERROR) return result;
        return ConfirmMetric(*model);
    }
    result = ProMdlInit(name, PRO_MDL_ASSEMBLY, model);
    if (result == PRO_TK_NO_ERROR) {
        result = CheckModelOrigin(*model, 1);
        if (result != PRO_TK_NO_ERROR) return result;
        return ConfirmMetric(*model);
    }
    if (FindSavedModel(name, L"prt", path)) type = PRO_MDL_PART;
    else if (FindSavedModel(name, L"asm", path)) type = PRO_MDL_ASSEMBLY;
    else return PRO_TK_E_NOT_FOUND;
    entry = (ManagedPart *)malloc(sizeof(*entry));
    if (entry == NULL) return PRO_TK_OUT_OF_MEMORY;
    BridgeSetStage(type == PRO_MDL_ASSEMBLY ? "load_saved_component_assembly" : "load_saved_component_part");
    result = ProMdlLoad(path, type, PRO_B_FALSE, model);
    if (result != PRO_TK_NO_ERROR) {
        free(entry);
        return result;
    }
    result = ConfirmMetric(*model);
    if (result != PRO_TK_NO_ERROR) {
        free(entry);
        return result;
    }
    return ManageLoadedModel(entry, PRO_TK_NO_ERROR, *model, name, type);
}

static void ForgetEditedModel(const wchar_t *name, const wchar_t *extension)
{
    if (!_wcsicmp(extension, L"prt")) ForgetManagedPart(name, PRO_MDL_PART);
    else if (!_wcsicmp(extension, L"asm")) ForgetManagedPart(name, PRO_MDL_ASSEMBLY);
}

static ProError PartErased(ProMdldata *erased)
{
    if (erased != NULL) ForgetEditedModel(erased->name, erased->type);
    return PRO_TK_NO_ERROR;
}

static ProError PartRenamed(ProModel *before, ProModel *after)
{
    (void)after;
    if (before != NULL) ForgetEditedModel(before->name, before->type);
    return PRO_TK_NO_ERROR;
}

static ProError NewPart(ProName name, int sheet_metal)
{
    ProMdl template_part, new_part = NULL, existing;
    ProMdlsubtype subtype;
    ProPath existing_path, previous_directory;
    ProError result;
    ManagedPart *entry;
    int changed;
    BridgeSetStage("new_part_name_available");
    if (FindSavedPart(name, existing_path) || ProMdlInit(name, PRO_MDL_PART, &existing) == PRO_TK_NO_ERROR)
        return PRO_TK_E_FOUND;
    BridgeSetStage(sheet_metal ? "load_m250_metric_sheet_metal_template" : "load_m250_metric_template");
    if (sheet_metal && !sheet_template_path[0]) return PRO_TK_E_NOT_FOUND;
    result = ProMdlLoad(sheet_metal ? sheet_template_path : template_path, PRO_MDL_PART, PRO_B_FALSE, &template_part);
    if (result != PRO_TK_NO_ERROR) return result;
    if (sheet_metal) {
        result = ProMdlSubtypeGet(template_part, &subtype);
        if (result != PRO_TK_NO_ERROR) return result;
        if (subtype != PROMDLSTYPE_PART_SHEETMETAL) return PRO_TK_BAD_CONTEXT;
    }
    BridgeSetStage("select_part_creation_directory");
    result = ProDirectoryCurrentGet(previous_directory);
    if (result != PRO_TK_NO_ERROR) return result;
    changed = _wcsicmp(previous_directory, model_path) != 0;
    entry = (ManagedPart *)malloc(sizeof(*entry));
    if (entry == NULL) return PRO_TK_OUT_OF_MEMORY;
    if (changed) {
        result = ProDirectoryChange(model_path);
        if (result != PRO_TK_NO_ERROR) {
            free(entry);
            return result;
        }
    }
    BridgeSetStage("copy_metric_template");
    result = ProMdlCopy(template_part, name, &new_part);
    if (changed) ProDirectoryChange(previous_directory);
    return ManagePart(entry, result, new_part, name, PRO_MDL_PART);
}

static ProError NewAssembly(ProName name)
{
    ProMdl template_assembly, new_assembly = NULL, existing;
    ProPath existing_path, previous_directory;
    ProError result;
    ManagedPart *entry;
    int changed;
    BridgeSetStage("new_assembly_name_available");
    if (!assembly_template_path[0] || FindSavedAssembly(name, existing_path) ||
        ProMdlInit(name, PRO_MDL_ASSEMBLY, &existing) == PRO_TK_NO_ERROR)
        return !assembly_template_path[0] ? PRO_TK_E_NOT_FOUND : PRO_TK_E_FOUND;
    BridgeSetStage("load_m250_metric_assembly_template");
    result = ProMdlLoad(assembly_template_path, PRO_MDL_ASSEMBLY, PRO_B_FALSE, &template_assembly);
    if (result != PRO_TK_NO_ERROR) return result;
    result = ProDirectoryCurrentGet(previous_directory);
    if (result != PRO_TK_NO_ERROR) return result;
    changed = _wcsicmp(previous_directory, model_path) != 0;
    entry = (ManagedPart *)malloc(sizeof(*entry));
    if (entry == NULL) return PRO_TK_OUT_OF_MEMORY;
    if (changed) {
        result = ProDirectoryChange(model_path);
        if (result != PRO_TK_NO_ERROR) {
            free(entry);
            return result;
        }
    }
    BridgeSetStage("copy_metric_assembly_template");
    result = ProMdlCopy(template_assembly, name, &new_assembly);
    if (changed) ProDirectoryChange(previous_directory);
    return ManagePart(entry, result, new_assembly, name, PRO_MDL_ASSEMBLY);
}

static ProError CopyPart(ProMdl model, ProName destination)
{
    ProMdl copy = NULL, existing;
    ProPath prior, path;
    ProError status;
    ManagedPart *entry;
    BridgeSetStage("check_independent_copy_name");
    if (FindSavedPart(destination, path) || ProMdlInit(destination, PRO_MDL_PART, &existing) == PRO_TK_NO_ERROR)
        return PRO_TK_E_FOUND;
    status = ProDirectoryCurrentGet(prior);
    if (status != PRO_TK_NO_ERROR) return status;
    entry = (ManagedPart *)malloc(sizeof(*entry));
    if (!entry) return PRO_TK_OUT_OF_MEMORY;
    BridgeSetStage("copy_current_part_with_native_features");
    status = ProDirectoryChange(model_path);
    if (status == PRO_TK_NO_ERROR) {
        status = ProMdlCopy(model, destination, &copy);
        if (ProDirectoryChange(prior) != PRO_TK_NO_ERROR) {
            BridgeSetStage("restore_directory_after_part_copy");
            status = PRO_TK_BAD_CONTEXT;
        }
    }
    if (status == PRO_TK_NO_ERROR) {
        ReplyAdd(",\"copy\":");
        ReplyWideString(destination);
    }
    return ManagePart(entry, status, copy, destination, PRO_MDL_PART);
}

static ProError CheckCleanPart(ProMdl model)
{
    ProBoolean modified;
    ProError result = ProMdlModificationVerify(model, &modified);
    if (result != PRO_TK_NO_ERROR) return result;
    return modified ? ERR_DIRTY_RELOAD : PRO_TK_NO_ERROR;
}

static ProError IsCurrentPart(ProMdl model, int *is_current)
{
    ProMdl current;
    ProError result;
    int model_window, current_window;

    *is_current = 0;
    result = ProMdlCurrentGet(&current);
    if (result == PRO_TK_NO_ERROR && current == model) {
        *is_current = 1;
        return PRO_TK_NO_ERROR;
    }
    if (result != PRO_TK_NO_ERROR && result != PRO_TK_BAD_CONTEXT) return result;

    result = ProMdlWindowGet(model, &model_window);
    if (result == PRO_TK_E_NOT_FOUND) return PRO_TK_NO_ERROR;
    if (result != PRO_TK_NO_ERROR) return result;
    result = ProWindowCurrentGet(&current_window);
    if (result == PRO_TK_NO_ERROR) *is_current = model_window == current_window;
    return result;
}

static ProError SwitchForReload(ProMdl target, ProMdlType type)
{
    ProMdl reference;
    ProError result;

    BridgeSetStage(type == PRO_MDL_ASSEMBLY ?
        "load_metric_assembly_template_to_switch_away_from_saved_model" :
        "load_metric_template_to_switch_away_from_saved_part");
    result = ProMdlLoad(type == PRO_MDL_ASSEMBLY ? assembly_template_path : template_path,
                        type, PRO_B_FALSE, &reference);
    if (result != PRO_TK_NO_ERROR) return result;
    BridgeSetStage("switch_away_from_saved_part_before_reload");
    if (reference == target) return PRO_TK_BAD_CONTEXT;
    return DisplayPart(reference, 0);
}

static ProError BeginReload(ProName name, ProMdlType type, ProMdl model)
{
    ProError result;
    int is_current;

    BridgeSetStage("ensure_saved_before_reload");
    result = CheckCleanPart(model);
    if (result != PRO_TK_NO_ERROR) return result;

    BridgeSetStage("identify_the_current_part_before_reload");
    result = IsCurrentPart(model, &is_current);
    if (result != PRO_TK_NO_ERROR) return result;
    if (is_current) {
        result = SwitchForReload(model, type);
        if (result != PRO_TK_NO_ERROR) return result;
    }

    reload_erase_requested = 0;
    reload_started = GetTickCount();
    reload_model = model;
    reload_type = type;
    wcscpy_s(reload_name, PRO_NAME_SIZE, name);
    return DEFER_RELOAD;
}

static ProError OpenModel(ProName name, ProMdlType type, int reload)
{
    ProPath path;
    ProMdl model = NULL;
    ProError result;
    ManagedPart *entry;
    BridgeSetStage(type == PRO_MDL_ASSEMBLY ? "find_saved_assembly_in_session_models" :
        "find_saved_part_in_session_models");
    if (!FindSavedTarget(name, type, path)) return PRO_TK_E_NOT_FOUND;
    if (ProMdlInit(name, type, &model) == PRO_TK_NO_ERROR) {
        int managed = IsManagedPart(model, name);
        if ((model != tracked_model || _wcsicmp(name, tracked_name)) && !managed) {
            BridgeSetStage("check_loaded_part_origin");
            result = CheckModelOrigin(model, 0);
            if (result != PRO_TK_NO_ERROR) return result;
        }
        if (reload) return BeginReload(name, type, model);
        if (managed) return DisplayTracked(model, name);
        entry = (ManagedPart *)malloc(sizeof(*entry));
        if (entry == NULL) return PRO_TK_OUT_OF_MEMORY;
        return ManagePart(entry, PRO_TK_NO_ERROR, model, name, type);
    }
    BridgeSetStage(type == PRO_MDL_ASSEMBLY ? "load_saved_native_assembly" : "load_saved_native_part");
    entry = (ManagedPart *)malloc(sizeof(*entry));
    if (entry == NULL) return PRO_TK_OUT_OF_MEMORY;
    result = ProMdlLoad(path, type, PRO_B_FALSE, &model);
    return ManagePart(entry, result, model, name, type);
}

static ProError OpenPart(ProName name, int reload)
{
    return OpenModel(name, PRO_MDL_PART, reload);
}

static ProError OpenAssembly(ProName name, int reload)
{
    return OpenModel(name, PRO_MDL_ASSEMBLY, reload);
}

static ProError SavePart(ProMdl model)
{
    ProPath original;
    ProError result;
    int changed;
    BridgeSetStage("locate_model_save_directory");
    result = ProDirectoryCurrentGet(original);
    if (result != PRO_TK_NO_ERROR) return result;
    changed = _wcsicmp(original, model_path) != 0;
    if (changed) {
        result = ProDirectoryChange(model_path);
        if (result != PRO_TK_NO_ERROR) return result;
    }
    BridgeSetStage("save_native_part");
    result = ProMdlSave(model);
    if (changed) ProDirectoryChange(original);
    return result;
}

static ProError SaveModel(ProMdl model, ProMdlType type)
{
    ProPath original;
    ProError result;
    int changed;
    result = ProDirectoryCurrentGet(original);
    if (result != PRO_TK_NO_ERROR) return result;
    changed = _wcsicmp(original, model_path) != 0;
    if (changed) {
        result = ProDirectoryChange(model_path);
        if (result != PRO_TK_NO_ERROR) return result;
    }
    BridgeSetStage(type == PRO_MDL_ASSEMBLY ? "save_native_assembly" : "save_native_part");
    result = ProMdlSave(model);
    if (changed) ProDirectoryChange(original);
    return result;
}

static int FeatureInteger(ProFeature *feature, ProElemId id)
{
    ProElement tree = NULL, element;
    ProElempath path = NULL;
    ProElempathItem item;
    int value = -1;
    item.type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    item.path_item.elem_id = id;
    if (ProFeatureElemtreeExtract(feature, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &tree) == PRO_TK_NO_ERROR &&
        ProElempathAlloc(&path) == PRO_TK_NO_ERROR &&
        ProElempathDataSet(path, &item, 1) == PRO_TK_NO_ERROR &&
        ProElemtreeElementGet(tree, path, &element) == PRO_TK_NO_ERROR &&
        ProElementIntegerGet(element, NULL, &value) != PRO_TK_NO_ERROR) value = -1;
    if (path != NULL) ProElempathFree(&path);
    if (tree != NULL) ProFeatureElemtreeFree(feature, tree);
    return value;
}

static const char *FeatureType(ProFeature *feature, int type)
{
    if (type == PRO_FEAT_COMPONENT) return "component";
    if (type == PRO_FEAT_CURVE) return "sketch";
    if (type == PRO_FEAT_SRF_MDL && FeatureInteger(feature, PRO_E_SRF_TRANS_TYPE) == PRO_SURF_TRANS_TYPE_MIRROR)
        return "mirror";
    if (type == PRO_FEAT_THICKEN) return "thicken";
    if (type == PRO_FEAT_PROTRUSION || type == PRO_FEAT_FIRST_FEAT || type == PRO_FEAT_DATUM_SURF) {
        int form;
        if (type == PRO_FEAT_DATUM_SURF &&
            FeatureInteger(feature, PRO_E_IS_UNATTACHED_WALL) == PRO_B_TRUE) return "sheet_metal_wall";
        form = FeatureInteger(feature, PRO_E_FEATURE_FORM);
        if (form == PRO_USE_SURFS && FeatureInteger(feature, PRO_E_FEAT_FORM_ALWAYS_THIN) == PRO_THIN) return "thicken";
        if (form == PRO_REVOLVE) return type == PRO_FEAT_DATUM_SURF ? "revolved_surface" : "revolve";
        if (form == PRO_SWEEP) return type == PRO_FEAT_DATUM_SURF ? "swept_surface" : "sweep";
        if (type != PRO_FEAT_DATUM_SURF) return "extrusion";
        if (form == PRO_FLAT) return "fill_surface";
        if (form == PRO_EXTRUDE) return "extruded_surface";
    }
    if (type == PRO_FEAT_HOLE) return "hole";
    if (type == PRO_FEAT_CUT) return "cut";
    if (type == PRO_FEAT_DATUM) return "datum_plane";
    if (type == PRO_FEAT_DATUM_AXIS) return "datum_axis";
    if (type == PRO_FEAT_CHAMFER) return "chamfer";
    if (type == PRO_FEAT_ROUND) return "round";
    if (type == PRO_FEAT_PATTERN_HEAD) return "pattern";
    if (type == PRO_FEAT_WALL) return "sheet_metal_wall";
    if (type == PRO_FEAT_FLAT_PAT || (type == PRO_FEAT_UNBEND &&
        FeatureInteger(feature, PRO_E_SMT_UNBEND_TYPE) == PRO_SMT_FLAT_PATTERN)) return "sheet_metal_flat_pattern";
    return "other";
}

enum DimensionUnit { DIM_UNIT_UNKNOWN, DIM_UNIT_MM, DIM_UNIT_DEG };

static enum DimensionUnit NativeDimensionUnit(ProDimension *dimension)
{
    ProDimensiontype type;
    if (ProDimensionTypeGet(dimension, &type) != PRO_TK_NO_ERROR) return DIM_UNIT_UNKNOWN;
    if (type == PRODIMTYPE_LINEAR || type == PRODIMTYPE_RADIUS || type == PRODIMTYPE_DIAMETER) return DIM_UNIT_MM;
    if (type == PRODIMTYPE_ANGLE) return DIM_UNIT_DEG;
    return DIM_UNIT_UNKNOWN;
}

static ProError ListDimension(ProDimension *dimension, ProError status, ProAppData data)
{
    int *count = (int *)data;
    ProName symbol = L"";
    ProBoolean driving = PRO_B_FALSE;
    enum DimensionUnit unit;
    double value;
    if (status != PRO_TK_NO_ERROR) return status;
    if (ProDimensionValueGet(dimension, &value) != PRO_TK_NO_ERROR || !_finite(value)) return PRO_TK_NO_ERROR;
    ProDimensionSymbolGet(dimension, symbol);
    ProDimensionIsDriving(dimension, &driving);
    unit = NativeDimensionUnit(dimension);
    ReplyAdd("%s{\"id\":%d,\"symbol\":", (*count)++ ? "," : "", dimension->id);
    ReplyWideString(symbol);
    ReplyAdd(",\"value\":%.17g,\"unit\":%s,\"length_mm\":%s,\"driving\":%s}", value,
             unit == DIM_UNIT_MM ? "\"mm\"" : unit == DIM_UNIT_DEG ? "\"deg\"" : "null",
             unit == DIM_UNIT_MM ? "true" : "false", driving ? "true" : "false");
    return response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

static void ReplyFeaturePattern(ProFeature *feature)
{
    ProPatternStatus role;
    ProPattern pattern;
    ProFeature header, seed;
    int count, pattern_id;

    if (ProFeaturePatternStatusGet(feature, &role) != PRO_TK_NO_ERROR ||
        (role != PRO_PATTERN_HEADER && role != PRO_PATTERN_LEADER && role != PRO_PATTERN_MEMBER) ||
        ProFeaturePatternGet(feature, PRO_FEAT_PATTERN, &pattern) != PRO_TK_NO_ERROR ||
        ProPatternHeaderGet(&pattern, &header) != PRO_TK_NO_ERROR ||
        ProPatternLeaderGet(&pattern, &seed) != PRO_TK_NO_ERROR) return;
    ReplyAdd(",\"pattern_role\":\"%s\",\"pattern_id\":%d,\"seed_feature_id\":%d",
             role == PRO_PATTERN_HEADER ? "header" : role == PRO_PATTERN_LEADER ? "seed" : "member",
             header.id, seed.id);
    if (role == PRO_PATTERN_HEADER &&
        BridgeHolePatternGetCount((ProSolid)feature->owner, seed.id, &count, &pattern_id) == PRO_TK_NO_ERROR &&
        pattern_id == header.id) ReplyAdd(",\"pattern_count\":%d", count);
}

static ProError ListFeature(ProFeature *feature, ProError status, ProAppData data)
{
    int *count = (int *)data;
    int dimensions = 0, parent_count = 0, index;
    int *parents = NULL;
    ProFeattype type;
    ProFeatStatus feature_status;
    ProName name = L"";
    if (status != PRO_TK_NO_ERROR) return status;
    if (ProFeatureTypeGet(feature, &type) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    if (ProFeatureStatusGet(feature, &feature_status) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    ProModelitemNameGet(feature, name);
    ReplyAdd("%s{\"id\":%d,\"type\":\"%s\",\"type_code\":%d,\"status\":%d,\"name\":",
             (*count)++ ? "," : "", feature->id, FeatureType(feature, type), (int)type, (int)feature_status);
    ReplyWideString(name);
    ReplyFeaturePattern(feature);
    if (type == PRO_FEAT_CURVE && feature_status == PRO_FEAT_ACTIVE) ReplySketchFrame(feature);
    ReplyAdd(",\"parent_ids\":");
    if (ProFeatureParentsGet(feature, &parents, &parent_count) == PRO_TK_NO_ERROR) {
        ReplyAdd("[");
        for (index = 0; index < parent_count; ++index) ReplyAdd("%s%d", index ? "," : "", parents[index]);
        ReplyAdd("]");
    } else ReplyAdd("null");
    if (parents) ProArrayFree((ProArray *)&parents);
    ReplyAdd(",\"dimensions\":[");
    status = ProFeatureDimensionVisit(feature, ListDimension, NULL, &dimensions);
    ReplyAdd("]}");
    return status == ERR_OUTPUT_LIMIT || response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

static ProError InspectPart(ProMdl model, int include_mass)
{
    int count = 0;
    ProError result;
    ProMassProperty mass;
    Pro3dPnt bounds[2];
    ProBoolean modified;
    ProMdlsubtype subtype;
    BridgeSetStage("inspect_native_feature_tree");
    if (ProMdlSubtypeGet(model, &subtype) == PRO_TK_NO_ERROR && subtype == PROMDLSTYPE_PART_SHEETMETAL) {
        ProDimension thickness;
        double value;
        ReplyAdd(",\"part_type\":\"sheet_metal\",\"thickness_mm\":");
        if (ProSmtPartThicknessGet((ProPart)model, &thickness) == PRO_TK_NO_ERROR &&
            ProDimensionValueGet(&thickness, &value) == PRO_TK_NO_ERROR && _finite(value)) ReplyAdd("%.17g", value);
        else ReplyAdd("null");
    } else ReplyAdd(",\"part_type\":\"solid\"");
    ReplyAdd(",\"features\":[");
    result = ProSolidFeatVisit((ProSolid)model, ListFeature, NULL, &count);
    if (result != PRO_TK_NO_ERROR && result != PRO_TK_E_NOT_FOUND) return result;
    ReplyAdd("]");
    if (include_mass < 0) {
        result = ProSolidMassPropertyGet((ProSolid)model, NULL, &mass);
        if (result == PRO_TK_NO_ERROR && _finite(mass.volume)) {
            ReplyAdd(",\"volume_mm3\":%.17g,\"centroid_mm\":", mass.volume);
            ReplyVector(mass.center_of_gravity);
        } else ReplyAdd(",\"volume_mm3\":null,\"centroid_mm\":null");
    } else if (include_mass) {
        result = BridgeReadMass((ProSolid)model, identity_frame);
        if (result != PRO_TK_NO_ERROR) ReplyAdd(",\"mass_error\":%d", (int)result);
    }
    if (ProMdlModificationVerify(model, &modified) == PRO_TK_NO_ERROR)
        ReplyAdd(",\"modified\":%s", modified ? "true" : "false");
    ReplyAdd(",\"bounds_mm\":");
    if (ProSolidOutlineGet((ProSolid)model, bounds) == PRO_TK_NO_ERROR) {
        ReplyAdd("{\"min\":");
        ReplyVector(bounds[0]);
        ReplyAdd(",\"max\":");
        ReplyVector(bounds[1]);
        ReplyAdd("}");
    } else ReplyAdd("null");
    return PRO_TK_NO_ERROR;
}

struct ContourListing {
    ProSurface surface;
    int count;
};

static void ReplyCircularCurve(ProGeomitemdata *geometry)
{
    ProCurvedata *curve;
    ProEnttype type;
    const double *center;
    double radius;

    if (geometry == NULL || geometry->data.p_curve_data == NULL) return;
    curve = geometry->data.p_curve_data;
    if (ProCurvedataTypeGet(curve, &type) != PRO_TK_NO_ERROR) return;
    if (type == PRO_ENT_ARC) {
        center = curve->arc.origin;
        radius = curve->arc.radius;
    } else if (type == PRO_ENT_CIRCLE) {
        center = curve->circle.center;
        radius = curve->circle.radius;
    } else return;
    if (!_finite(radius) || radius <= 0.0) return;
    ReplyAdd(",\"radius_mm\":%.17g,\"center_mm\":", radius);
    ReplyVector(center);
}

static ProError ListEdge(ProEdge edge, ProError status, ProAppData data)
{
    int *count = (int *)data;
    int id;
    ProEnttype type = (ProEnttype)0;
    ProGeomitemdata *geometry = NULL;
    ProPoint3d start, end;
    double length;
    const char *label = "other";
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProEdgeIdGet(edge, &id);
    if (status != PRO_TK_NO_ERROR) return status;
    if (ProEdgeTypeGet(edge, &type) == PRO_TK_NO_ERROR) {
        if (type == PRO_ENT_LINE) label = "line";
        if (type == PRO_ENT_ARC) label = "arc";
        if (type == PRO_ENT_CIRCLE) label = "circle";
    }
    ReplyAdd("%s{\"id\":%d,\"type\":\"%s\",\"length_mm\":", (*count)++ ? "," : "", id, label);
    if (ProEdgeLengthEval(edge, &length) == PRO_TK_NO_ERROR && _finite(length)) ReplyAdd("%.17g", length);
    else ReplyAdd("null");
    ReplyAdd(",\"start_mm\":");
    if (ProEdgeXyzdataEval(edge, 0.0, start, NULL, NULL, NULL) == PRO_TK_NO_ERROR) ReplyVector(start);
    else ReplyAdd("null");
    ReplyAdd(",\"end_mm\":");
    if (ProEdgeXyzdataEval(edge, 1.0, end, NULL, NULL, NULL) == PRO_TK_NO_ERROR) ReplyVector(end);
    else ReplyAdd("null");
    if ((type == PRO_ENT_ARC || type == PRO_ENT_CIRCLE) && ProEdgeDataGet(edge, &geometry) == PRO_TK_NO_ERROR)
        ReplyCircularCurve(geometry);
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    ReplyAdd("}");
    return response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

static ProError ListContour(ProContour contour, ProError status, ProAppData data)
{
    struct ContourListing *listing = (struct ContourListing *)data;
    ProContourTraversal traversal;
    int edge_count = 0;
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProContourTraversalGet(contour, &traversal);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd("%s{\"outer\":%s,\"edges\":[", listing->count++ ? "," : "",
             traversal == PRO_CONTOUR_TRAV_EXTERNAL ? "true" : "false");
    status = ProContourEdgeVisit(listing->surface, contour, ListEdge, NULL, &edge_count);
    ReplyAdd("]}");
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

struct SurfaceListing {
    ProSolid solid;
    int target_id;
    int include_edges;
    int count;
    int sheet_metal;
    int solid_faces;
};

static void ReplyGeometryOwner(ProGeomitem *item)
{
    ProFeature feature;
    if (item != NULL && ProGeomitemFeatureGet(item, &feature) == PRO_TK_NO_ERROR) ReplyAdd("%d", feature.id);
    else ReplyAdd("null");
}

static ProError ListSurface(ProSurface surface, ProError status, ProAppData data)
{
    struct SurfaceListing *listing = (struct SurfaceListing *)data;
    ProGeomitem item;
    ProGeomitemdata *geometry = NULL;
    ProSurfacedata *surface_data;
    double area;
    int id;
    const char *label = "other";
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSurfaceIdGet(surface, &id);
    if (status != PRO_TK_NO_ERROR) return status;
    if (listing->target_id && id != listing->target_id) return PRO_TK_NO_ERROR;
    status = ProSurfaceDataGet(surface, &geometry);
    if (status != PRO_TK_NO_ERROR) return status;
    if (geometry == NULL || geometry->data.p_surface_data == NULL) {
        if (geometry != NULL) ProGeomitemdataFree(&geometry);
        return PRO_TK_GENERAL_ERROR;
    }
    surface_data = geometry->data.p_surface_data;
    if (surface_data->type == PRO_SRF_PLANE) label = "plane";
    if (surface_data->type == PRO_SRF_CYL) label = "cylinder";
    ReplyAdd("%s{\"id\":%d,\"type\":\"%s\",\"type_code\":%d,\"feature_id\":", listing->count++ ? "," : "",
             id, label, (int)surface_data->type);
    ReplyGeometryOwner(ProSurfaceToGeomitem(listing->solid, surface, &item) == PRO_TK_NO_ERROR ? &item : NULL);
    if (listing->sheet_metal) {
        ProSmtSurfType sheet_type;
        if (ProSmtSurfaceTypeGet((ProPart)listing->solid, surface, &sheet_type) == PRO_TK_NO_ERROR) {
            if (sheet_type == PRO_SMT_SURF_FACE) ReplyAdd(",\"sheet_role\":\"driving\"");
            if (sheet_type == PRO_SMT_SURF_OFFSET) ReplyAdd(",\"sheet_role\":\"offset\"");
            if (sheet_type == PRO_SMT_SURF_SIDE) ReplyAdd(",\"sheet_role\":\"thickness_edge\"");
        }
    }
    ReplyAdd(",\"area_mm2\":");
    if (ProSurfaceAreaEval(surface, &area) == PRO_TK_NO_ERROR && _finite(area)) ReplyAdd("%.17g", area);
    else ReplyAdd("null");
    if (surface_data->type == PRO_SRF_PLANE) {
        ProPlanedata *plane = &surface_data->srf_shape.plane;
        ProUvParam uv = {0.0, 0.0};
        ProVector outward;
        ReplyAdd(",");
        ReplyPlaneFrame(plane->origin, plane->e1, plane->e2, plane->e3);
        if (listing->solid_faces && ProSurfaceXyzdataEval(surface, uv, NULL, NULL, NULL, outward) == PRO_TK_NO_ERROR) {
            ReplyAdd(",\"outward_normal\":");
            ReplyVector(outward);
        }
    } else if (surface_data->type == PRO_SRF_CYL) {
        ProCylinderdata *cylinder = &surface_data->srf_shape.cylinder;
        ReplyAdd(",\"axis_origin_mm\":");
        ReplyVector(cylinder->origin);
        ReplyAdd(",\"axis\":");
        ReplyVector(cylinder->e3);
        ReplyAdd(",\"radius_mm\":");
        if (_finite(cylinder->radius)) ReplyAdd("%.17g", cylinder->radius);
        else ReplyAdd("null");
    }
    ProGeomitemdataFree(&geometry);
    if (listing->include_edges && !response_full) {
        struct ContourListing contours;
        contours.surface = surface;
        contours.count = 0;
        ReplyAdd(",\"contours\":[");
        status = ProSurfaceContourVisit(surface, ListContour, NULL, &contours);
        ReplyAdd("]");
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
    }
    ReplyAdd("}");
    return response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

struct ReferenceListing {
    ProSolid solid;
    int count;
};

static ProError ListDatumPlane(ProGeomitem *item, ProError status, ProAppData data)
{
    int *count = (int *)data;
    ProGeomitemdata *geometry = NULL;
    ProFeature datum;
    ProName name = L"";

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProGeomitemFeatureGet(item, &datum) != PRO_TK_NO_ERROR ||
        ProGeomitemdataGet(item, &geometry) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    if (geometry != NULL && geometry->data.p_surface_data != NULL &&
        geometry->data.p_surface_data->type == PRO_SRF_PLANE) {
        ProPlanedata *plane = &geometry->data.p_surface_data->srf_shape.plane;
        ProModelitemNameGet(&datum, name);
        ReplyAdd("%s{\"id\":%d,\"feature_id\":%d,\"name\":", (*count)++ ? "," : "", item->id, datum.id);
        ReplyWideString(name);
        ReplyAdd(",");
        ReplyPlaneFrame(plane->origin, plane->e1, plane->e2, plane->e3);
        ReplyAdd("}");
    }
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

static ProError ListDatumPlanes(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeattype type;
    ProFeatStatus state;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProFeatureTypeGet(feature, &type) != PRO_TK_NO_ERROR || type != PRO_FEAT_DATUM ||
        ProFeatureStatusGet(feature, &state) != PRO_TK_NO_ERROR || state != PRO_FEAT_ACTIVE) return PRO_TK_NO_ERROR;
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, ListDatumPlane, NULL, data);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static ProError ListAxis(ProAxis axis, ProError status, ProAppData data)
{
    struct ReferenceListing *listing = (struct ReferenceListing *)data;
    ProGeomitem item;
    ProFeature owner;
    ProFeattype type;
    ProGeomitemdata *geometry = NULL;
    Pro3dPnt origin, end, direction;
    double length;
    int index;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProAxisToGeomitem(listing->solid, axis, &item) != PRO_TK_NO_ERROR ||
        ProGeomitemFeatureGet(&item, &owner) != PRO_TK_NO_ERROR ||
        ProFeatureTypeGet(&owner, &type) != PRO_TK_NO_ERROR || type != PRO_FEAT_DATUM_AXIS ||
        ProAxisDataGet(axis, &geometry) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    status = geometry != NULL && geometry->data.p_curve_data != NULL ?
        ProLinedataGet(geometry->data.p_curve_data, origin, end) : PRO_TK_INVALID_TYPE;
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    if (status != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    for (index = 0; index < 3; ++index) direction[index] = end[index] - origin[index];
    length = sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
    if (!_finite(length) || length <= 0.0) return PRO_TK_NO_ERROR;
    for (index = 0; index < 3; ++index) direction[index] /= length;
    ReplyAdd("%s{\"id\":%d,\"feature_id\":%d", listing->count++ ? "," : "", item.id, owner.id);
    ReplyAdd(",\"origin_mm\":");
    ReplyVector(origin);
    ReplyAdd(",\"direction\":");
    ReplyVector(direction);
    ReplyAdd("}");
    return response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

static ProError ListCoordinateSystem(ProCsys csys, ProError status, ProAppData data)
{
    struct ReferenceListing *listing = (struct ReferenceListing *)data;
    ProGeomitem item;
    ProFeature feature;
    ProName name = L"";

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProCsysToGeomitem(listing->solid, csys, &item);
    if (status != PRO_TK_NO_ERROR) return status;
    if (ProModelitemNameGet(&item, name) != PRO_TK_NO_ERROR &&
        ProGeomitemFeatureGet(&item, &feature) == PRO_TK_NO_ERROR)
        ProModelitemNameGet(&feature, name);
    ReplyAdd("%s{\"id\":%d,\"name\":", listing->count++ ? "," : "", item.id);
    ReplyWideString(name);
    ReplyAdd("}");
    return response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

static ProError ListSketchCurve(ProGeomitem *item, ProError status, ProAppData data)
{
    int *count = (int *)data;
    ProCurve curve;
    ProEnttype type;
    ProGeomitemdata *geometry = NULL;
    Pro3dPnt start, end;
    double length;
    const char *label;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProGeomitemToCurve(item, &curve) != PRO_TK_NO_ERROR ||
        ProCurveTypeGet(curve, &type) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    if (type == PRO_ENT_LINE) label = "line";
    else if (type == PRO_ENT_ARC) label = "arc";
    else if (type == PRO_ENT_CIRCLE) label = "circle";
    else return PRO_TK_NO_ERROR;
    ReplyAdd("%s{\"id\":%d,\"type\":\"%s\",\"feature_id\":", (*count)++ ? "," : "", item->id, label);
    ReplyGeometryOwner(item);
    ReplyAdd(",\"length_mm\":");
    if (ProCurveLengthEval(curve, &length) == PRO_TK_NO_ERROR && _finite(length)) ReplyAdd("%.17g", length);
    else ReplyAdd("null");
    ReplyAdd(",\"start_mm\":");
    if (ProCurveXyzdataEval(curve, 0.0, start, NULL, NULL) == PRO_TK_NO_ERROR) ReplyVector(start);
    else ReplyAdd("null");
    ReplyAdd(",\"end_mm\":");
    if (ProCurveXyzdataEval(curve, 1.0, end, NULL, NULL) == PRO_TK_NO_ERROR) ReplyVector(end);
    else ReplyAdd("null");
    if ((type == PRO_ENT_ARC || type == PRO_ENT_CIRCLE) && ProCurveDataGet(curve, &geometry) == PRO_TK_NO_ERROR)
        ReplyCircularCurve(geometry);
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    ReplyAdd("}");
    return response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

static ProError ListSketchCurves(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeattype type;
    ProFeatStatus state;
    if (status != PRO_TK_NO_ERROR) return status;
    if (ProFeatureTypeGet(feature, &type) != PRO_TK_NO_ERROR || type != PRO_FEAT_CURVE ||
        ProFeatureStatusGet(feature, &state) != PRO_TK_NO_ERROR || state != PRO_FEAT_ACTIVE) return PRO_TK_NO_ERROR;
    status = ProFeatureGeomitemVisit(feature, PRO_CURVE, ListSketchCurve, NULL, data);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

struct QuiltListing {
    struct SurfaceListing surfaces;
    int target_id;
    int count;
    int matched;
};

static ProError ListQuilt(ProQuilt quilt, ProError status, ProAppData data)
{
    struct QuiltListing *listing = (struct QuiltListing *)data;
    int id;
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProQuiltIdGet(quilt, &id);
    if (status != PRO_TK_NO_ERROR) return status;
    if (listing->surfaces.target_id && id != listing->target_id) return PRO_TK_NO_ERROR;
    ReplyAdd("%s{\"id\":%d,\"surfaces\":[", listing->count++ ? "," : "", id);
    listing->surfaces.count = 0;
    status = ProQuiltSurfaceVisit(quilt, ListSurface, NULL, &listing->surfaces);
    listing->matched += listing->surfaces.count;
    ReplyAdd("]}");
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static ProError InspectGeometry(ProSolid solid, int surface_id, int include_edges,
                                int include_references, int include_quilts)
{
    struct SurfaceListing listing;
    ProMdlsubtype subtype;
    ProError status;
    listing.solid = solid;
    listing.target_id = surface_id;
    listing.include_edges = include_edges;
    listing.count = 0;
    listing.solid_faces = 1;
    listing.sheet_metal = ProMdlSubtypeGet((ProMdl)solid, &subtype) == PRO_TK_NO_ERROR &&
                          subtype == PROMDLSTYPE_PART_SHEETMETAL;
    BridgeSetStage("inspect_solid_faces");
    ReplyAdd(",\"surfaces\":[");
    status = ProSolidSurfaceVisit(solid, ListSurface, NULL, &listing);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
    ReplyAdd("]");
    if (include_quilts) {
        struct QuiltListing quilts = { 0 };
        ProSurface target;
        ProQuilt target_quilt;
        quilts.surfaces = listing;
        quilts.surfaces.sheet_metal = 0;
        quilts.surfaces.solid_faces = 0;
        if (surface_id && ProSurfaceInit((ProMdl)solid, surface_id, &target) == PRO_TK_NO_ERROR &&
            ProSurfaceQuiltGet(solid, target, &target_quilt) == PRO_TK_NO_ERROR)
            ProQuiltIdGet(target_quilt, &quilts.target_id);
        BridgeSetStage("inspect_quilt_faces");
        ReplyAdd(",\"quilts\":[");
        status = ProSolidQuiltVisit(solid, ListQuilt, NULL, &quilts);
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
        ReplyAdd("]");
        listing.count += quilts.matched;
    }
    if (surface_id && !listing.count) return PRO_TK_E_NOT_FOUND;
    if (include_references) {
        struct ReferenceListing references;
        int planes = 0, curves = 0;
        references.solid = solid;
        references.count = 0;
        BridgeSetStage("inspect_datum_references_and_sketch_curves");
        ReplyAdd(",\"datum_planes\":[");
        status = ProSolidFeatVisit(solid, ListDatumPlanes, NULL, &planes);
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
        ReplyAdd("],\"axes\":[");
        status = ProSolidAxisVisit(solid, ListAxis, NULL, &references);
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
        ReplyAdd("],\"coordinate_systems\":[");
        references.count = 0;
        status = ProSolidCsysVisit(solid, ListCoordinateSystem, NULL, &references);
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
        ReplyAdd("],\"curves\":[");
        status = ProSolidFeatVisit(solid, ListSketchCurves, NULL, &curves);
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
        ReplyAdd("]");
    }
    return PRO_TK_NO_ERROR;
}

struct DimensionLookup {
    int id;
    const wchar_t *symbol;
    int matches;
    ProDimension dimension;
};

static ProError FindDimension(ProDimension *dimension, ProError status, ProAppData data)
{
    struct DimensionLookup *lookup = (struct DimensionLookup *)data;
    ProName symbol;
    if (status != PRO_TK_NO_ERROR) return status;
    if (lookup->symbol ? ProDimensionSymbolGet(dimension, symbol) == PRO_TK_NO_ERROR &&
                         !_wcsicmp(symbol, lookup->symbol) : dimension->id == lookup->id) {
        ++lookup->matches;
        lookup->dimension = *dimension;
    }
    return PRO_TK_NO_ERROR;
}

typedef struct DimensionChange {
    int feature_id;
    ProDimension dimension;
    enum DimensionUnit unit;
    double previous, desired, actual;
} DimensionChange;

static ProError ResolveChange(ProSolid solid, DimensionChange *change, const char *selector)
{
    ProFeature feature;
    struct DimensionLookup lookup = {0};
    ProName symbol;
    ProBoolean driving;
    ProError result;
    ProFeatStatus state;
    ProBoolean readonly;
    if (!ParseInteger(selector, 0, &lookup.id)) {
        if (!ParseDimensionSymbol(selector, symbol)) return PRO_TK_BAD_INPUTS;
        lookup.symbol = symbol;
    }
    BridgeSetStage("find_driving_dimension_on_feature");
    result = ProFeatureInit(solid, change->feature_id, &feature);
    if (result != PRO_TK_NO_ERROR) return result;
    result = ProFeatureStatusGet(&feature, &state);
    if (result != PRO_TK_NO_ERROR) return result;
    result = ProFeatureIsReadonly(&feature, &readonly);
    if (result != PRO_TK_NO_ERROR) return result;
    if (readonly || state != PRO_FEAT_ACTIVE) return PRO_TK_BAD_CONTEXT;
    result = ProFeatureDimensionVisit(&feature, FindDimension, NULL, &lookup);
    if (result != PRO_TK_NO_ERROR) return result;
    if (!lookup.matches) return PRO_TK_E_NOT_FOUND;
    if (lookup.matches > 1) {
        BridgeSetStage("dimension_symbol_matches_more_than_one_dimension_use_id");
        return ERR_AMBIGUOUS_DIMENSION;
    }
    if (NativeDimensionUnit(&lookup.dimension) != change->unit) {
        BridgeSetStage("match_dimension_unit_mm_or_deg");
        return ERR_DIMENSION_UNIT;
    }
    result = ProDimensionIsDriving(&lookup.dimension, &driving);
    if (result != PRO_TK_NO_ERROR) return result;
    if (!driving) return PRO_TK_BAD_INPUTS;
    change->dimension = lookup.dimension;
    result = ProDimensionValueGet(&change->dimension, &change->previous);
    if (result != PRO_TK_NO_ERROR) return result;
    return _finite(change->previous) ? PRO_TK_NO_ERROR : PRO_TK_NOT_VALID;
}

static int SameValue(double actual, double expected)
{
    return _finite(actual) && fabs(actual - expected) <= 1e-8 * (1.0 + fabs(expected));
}

static ProError RectangleRatio(ProSolid solid, int id, double ratio, int preview)
{
    ProFeature sketch;
    ProRelset relations;
    ProWstring *lines = NULL, *next = NULL;
    ProLine horizontal, vertical, prefix, rule;
    ProName width_name, height_name;
    DimensionChange width = {0}, height = {0};
    char width_key[PRO_NAME_SIZE], height_key[PRO_NAME_SIZE];
    wchar_t *end;
    ProError status;
    double expected, actual = 0.0, previous_ratio = 0.0;
    int count;
    width.feature_id = height.feature_id = id;
    width.unit = height.unit = DIM_UNIT_MM;
    sprintf_s(width_key, sizeof(width_key), "RECT_WIDTH_%d", id);
    sprintf_s(height_key, sizeof(height_key), "RECT_HEIGHT_%d", id);
    status = ResolveChange(solid, &width, width_key);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ResolveChange(solid, &height, height_key);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("require_original_centered_rectangle_relations");
    if (ProDimensionSymbolGet(&width.dimension, width_name) != PRO_TK_NO_ERROR ||
        ProDimensionSymbolGet(&height.dimension, height_name) != PRO_TK_NO_ERROR ||
        ProFeatureInit(solid, id, &sketch) != PRO_TK_NO_ERROR ||
        ProModelitemToRelset(&sketch, &relations) != PRO_TK_NO_ERROR) return PRO_TK_BAD_CONTEXT;
    swprintf_s(horizontal, _countof(horizontal), L"RECT_X_OFFSET_%d = %ls / 2.0", id, width_name);
    swprintf_s(vertical, _countof(vertical), L"RECT_Y_OFFSET_%d = %ls / 2.0", id, height_name);
    swprintf_s(prefix, _countof(prefix), L"%ls = %ls * ", height_name, width_name);
    status = ProArrayAlloc(0, sizeof(*lines), 1, (ProArray *)&lines);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProRelsetRelationsGet(&relations, &lines);
    if (status != PRO_TK_NO_ERROR) goto done;
    status = PRO_TK_BAD_CONTEXT;
    if (ProArraySizeGet((ProArray)lines, &count) != PRO_TK_NO_ERROR || (count != 2 && count != 3) ||
        _wcsicmp(lines[count - 2], horizontal) || _wcsicmp(lines[count - 1], vertical)) goto done;
    if (count == 3) {
        if (_wcsnicmp(lines[0], prefix, wcslen(prefix))) goto done;
        previous_ratio = _wcstod_l(lines[0] + wcslen(prefix), &end, wire_locale);
        if (*end || !_finite(previous_ratio) || previous_ratio <= 0.0) goto done;
    }
    expected = ratio > 0 ? width.previous * ratio : height.previous;
    BridgeSetStage("validate_rectangle_height_from_ratio");
    if (!_finite(expected) || expected <= 0.0 || expected > 100000.0) goto done;
    ReplyAdd(",\"feature_id\":%d,\"previous_ratio\":%.17g,\"height_per_width\":%.17g,\"height_mm\":%.17g,\"preview\":%s",
             id, previous_ratio, ratio, expected, preview ? "true" : "false");
    status = PRO_TK_NO_ERROR;
    if (preview || ratio == previous_ratio) goto done;
    status = ProArrayAlloc(ratio ? 3 : 2, sizeof(*next), 1, (ProArray *)&next);
    if (status != PRO_TK_NO_ERROR) goto done;
    _swprintf_s_l(rule, _countof(rule), L"%ls%.15g", wire_locale, prefix, ratio);
    if (ratio) next[0] = rule;
    next[ratio ? 1 : 0] = horizontal;
    next[ratio ? 2 : 1] = vertical;
    BridgeSetStage("regenerate_rectangle_aspect_relation");
    status = ProRelsetRelationsSet(&relations, next, ratio ? 3 : 2);
    if (status == PRO_TK_NO_ERROR) status = ProRelsetRegenerate(&relations);
    if (status == PRO_TK_NO_ERROR) status = BridgeRegenVerified(solid);
    if (status == PRO_TK_NO_ERROR) status = ProDimensionValueGet(&height.dimension, &actual);
    if (status == PRO_TK_NO_ERROR && !SameValue(expected, actual)) status = PRO_TK_NO_CHANGE;
    if (status != PRO_TK_NO_ERROR) {
        if (ProRelsetRelationsSet(&relations, lines, count) != PRO_TK_NO_ERROR ||
            ProRelsetRegenerate(&relations) != PRO_TK_NO_ERROR ||
            (!previous_ratio && ProDimensionValueSet(&height.dimension, height.previous) != PRO_TK_NO_ERROR) ||
            BridgeRegenVerified(solid) != PRO_TK_NO_ERROR ||
            ProDimensionValueGet(&height.dimension, &actual) != PRO_TK_NO_ERROR || !SameValue(actual, height.previous)) {
            BridgeSetStage("rectangle_ratio_rollback_failed");
            status = ERR_DIMENSION_RECOVERY;
        }
    } else FollowEdit((ProMdl)solid, id);
done:
    if (lines) ProWstringproarrayFree(lines);
    if (next) ProArrayFree((ProArray *)&next);
    return status;
}

static ProError VerifyChanges(DimensionChange *changes, int number, int restore)
{
    int index;
    for (index = 0; index < number; ++index) {
        DimensionChange *change = &changes[index];
        ProError status = ProDimensionValueGet(&change->dimension, &change->actual);
        if (status != PRO_TK_NO_ERROR) return status;
        if (!SameValue(change->actual, restore ? change->previous : change->desired)) return PRO_TK_NO_CHANGE;
    }
    return PRO_TK_NO_ERROR;
}

static ProError ApplyChanges(ProSolid solid, DimensionChange *changes, int number)
{
    int index;
    ProError status = PRO_TK_NO_ERROR;
    BridgeSetStage("set_native_dimension");
    for (index = 0; index < number; ++index) {
        status = ProDimensionValueSet(&changes[index].dimension, changes[index].desired);
        if (status != PRO_TK_NO_ERROR) break;
    }
    if (status == PRO_TK_NO_ERROR) {
        BridgeSetStage("regenerate_after_dimension_edit");
        status = BridgeRegenVerified(solid);
    }
    if (status == PRO_TK_NO_ERROR) {
        BridgeSetStage("verify_regenerated_dimension_value");
        status = VerifyChanges(changes, number, 0);
    }
    if (status != PRO_TK_NO_ERROR && index > 0) {
        while (index > 0) {
            DimensionChange *change = &changes[--index];
            ProDimensionValueSet(&change->dimension, change->previous);
        }
        if (BridgeRegenVerified(solid) != PRO_TK_NO_ERROR || VerifyChanges(changes, number, 1) != PRO_TK_NO_ERROR) {
            BridgeSetStage("dimension_edit_rollback_failed");
            return ERR_DIMENSION_RECOVERY;
        }
    }
    return status;
}

static ProError CheckRingDiameters(ProSolid solid, DimensionChange *changes, int number)
{
    int index, other;
    for (index = 0; index < number; ++index) {
        DimensionChange *current = &changes[index], paired = {0};
        ProName symbol, inner, outer;
        char key[PRO_NAME_SIZE];
        ProError status;
        int is_inner;
        double value;
        if (ProDimensionSymbolGet(&current->dimension, symbol) != PRO_TK_NO_ERROR) continue;
        swprintf_s(inner, _countof(inner), L"INNER_DIAMETER_%d", current->feature_id);
        swprintf_s(outer, _countof(outer), L"OUTER_DIAMETER_%d", current->feature_id);
        is_inner = !_wcsicmp(symbol, inner);
        if (!is_inner && _wcsicmp(symbol, outer)) continue;
        paired.feature_id = current->feature_id;
        paired.unit = DIM_UNIT_MM;
        sprintf_s(key, sizeof(key), "%s_DIAMETER_%d", is_inner ? "OUTER" : "INNER", current->feature_id);
        status = ResolveChange(solid, &paired, key);
        if (status != PRO_TK_NO_ERROR) return status;
        value = paired.previous;
        for (other = 0; other < number; ++other)
            if (changes[other].dimension.id == paired.dimension.id) value = changes[other].desired;
        if (is_inner ? current->desired >= value : current->desired <= value) {
            BridgeSetStage("ring_inner_diameter_must_be_less_than_outer");
            return PRO_TK_BAD_INPUTS;
        }
    }
    return PRO_TK_NO_ERROR;
}

static ProError ChangeDimensions(ProSolid solid, char **fields, size_t count, int batch)
{
    DimensionChange changes[24] = {0};
    int index, previous, preview = 0, number;
    ProError status;
    if (batch) {
        if (!count || !ParseInteger(*fields, 0, &preview) || preview > 1) return PRO_TK_BAD_INPUTS;
        ++fields;
        --count;
        if (count % 5) return PRO_TK_BAD_INPUTS;
    } else if (count != 4) return PRO_TK_BAD_INPUTS;
    number = batch ? (int)(count / 5) : 1;
    if (!number || number > 24) return PRO_TK_BAD_INPUTS;
    for (index = 0; index < number; ++index, fields += batch ? 5 : 4) {
        DimensionChange *change = &changes[index];
        if (!ParseInteger(fields[0], 1, &change->feature_id) || !ParseLength(fields[3], 0, &change->desired))
            return PRO_TK_BAD_INPUTS;
        if (!strcmp(fields[2], "mm")) change->unit = DIM_UNIT_MM;
        else if (!strcmp(fields[2], "deg") && change->desired <= 360.0) change->unit = DIM_UNIT_DEG;
        else return PRO_TK_BAD_INPUTS;
        status = ResolveChange(solid, change, fields[1]);
        if (status != PRO_TK_NO_ERROR) return status;
        BridgeSetStage("duplicate_dimension_in_batch");
        for (previous = 0; previous < index; ++previous)
            if (changes[previous].dimension.id == change->dimension.id) return PRO_TK_BAD_INPUTS;
        if (batch && strcmp(fields[4], "-")) {
            double expected;
            BridgeSetStage("expected_dimension_value_has_changed");
            if (!ParseLength(fields[4], 1, &expected) || !SameValue(change->previous, expected)) return PRO_TK_BAD_CONTEXT;
        }
    }
    status = CheckRingDiameters(solid, changes, number);
    if (status != PRO_TK_NO_ERROR) return status;
    if (!preview) {
        status = ApplyChanges(solid, changes, number);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    if (batch) ReplyAdd(",\"preview\":%s,\"changes\":[", preview ? "true" : "false");
    for (index = 0; index < number; ++index) {
        DimensionChange *change = &changes[index];
        ReplyAdd("%s\"feature_id\":%d,\"dimension_id\":%d,\"previous_value\":%.17g,\"value\":%.17g,\"unit\":\"%s\"",
                 batch ? (index ? ",{":"{") : ",", change->feature_id, change->dimension.id, change->previous,
                 preview ? change->desired : change->actual, change->unit == DIM_UNIT_MM ? "mm" : "deg");
        if (batch) ReplyAdd("}");
    }
    if (batch) ReplyAdd("]");
    if (!preview) FollowEdit((ProMdl)solid, changes[number - 1].feature_id);
    return PRO_TK_NO_ERROR;
}

static void PartReply(ProName name)
{
    ReplyAdd(",\"model\":");
    ReplyWideString(name);
}

static const char *ModelTypeName(ProMdlType type)
{
    if (type == PRO_MDL_ASSEMBLY) return "assembly";
    if (type == PRO_MDL_PART) return "part";
    return "other";
}

static void ReplyMatrix(const ProMatrix matrix)
{
    int row;
    ReplyAdd("[");
    for (row = 0; row < 4; ++row) {
        if (row) ReplyAdd(",");
        ReplyAdd("[");
        ReplyAdd("%.17g,%.17g,%.17g,%.17g", matrix[row][0], matrix[row][1],
                 matrix[row][2], matrix[row][3]);
        ReplyAdd("]");
    }
    ReplyAdd("]");
}

static ProError InspectAssembly(ProMdl model)
{
    BridgeAssemblyComponentInfo *components = NULL;
    int count = 0, index;
    ProError result;
    BridgeSetStage("inspect_native_assembly_components");
    result = BridgeAssemblyInspect((ProAssembly)model, &components, &count);
    if (result != PRO_TK_NO_ERROR) return result;
    ReplyAdd(",\"model_type\":\"assembly\",\"features\":[");
    for (index = 0; index < count; ++index) {
        BridgeAssemblyComponentInfo *item = &components[index];
        if (index) ReplyAdd(",");
        ReplyAdd("{\"id\":%d,\"type\":\"component\",\"type_code\":%d,\"model\":",
                 item->id, item->type_code);
        ReplyWideString(item->model_name);
        ReplyAdd(",\"model_type\":\"%s\",\"placed\":%s,\"underconstrained\":%s,\"frozen\":%s,\"fixed\":%s,\"constraint_count\":%d",
                 ModelTypeName(item->model_type), item->placed ? "true" : "false",
                 item->underconstrained ? "true" : "false",
                 item->frozen ? "true" : "false", item->fixed ? "true" : "false", item->constraint_count);
        ReplyAdd(",\"position\":");
        if (item->position_valid) ReplyMatrix(item->position);
        else ReplyAdd("null");
        ReplyAdd("}");
    }
    ReplyAdd("]");
    BridgeAssemblyInspectFree(&components);
    return response_full ? ERR_OUTPUT_LIMIT : PRO_TK_NO_ERROR;
}

static void ReplyComponentPath(const BridgeComponentPath *path)
{
    int index;
    ReplyAdd("[");
    for (index = 0; index < path->length; ++index) ReplyAdd("%s%d", index ? "," : "", path->ids[index]);
    ReplyAdd("]");
}

static const struct {
    ProAsmcompConstrType type;
    const char *name;
} constraint_types[] = {
    {PRO_ASM_MATE, "mate"}, {PRO_ASM_MATE_OFF, "mate_offset"},
    {PRO_ASM_ALIGN, "align"}, {PRO_ASM_ALIGN_OFF, "align_offset"},
    {PRO_ASM_INSERT, "insert"}, {PRO_ASM_ORIENT, "orient"}, {PRO_ASM_CSYS, "csys"}
};

static const char *ConstraintTypeName(ProAsmcompConstrType type)
{
    size_t index;
    for (index = 0; index < _countof(constraint_types); ++index) {
        if (type == constraint_types[index].type) return constraint_types[index].name;
    }
    if (type == PRO_ASM_FIX) return "fix";
    if (type == PRO_ASM_DEF_PLACEMENT) return "default";
    if (type == PRO_ASM_TANGENT) return "tangent";
    return "other";
}

static const char *ReferenceKind(const BridgeAssemblyReference *reference)
{
    if (reference->type == PRO_SURFACE) return reference->datum_plane ? "datum_plane" : "surface";
    if (reference->type == PRO_AXIS) return "axis";
    if (reference->type == PRO_CSYS) return "coordinate_system";
    if (reference->type == PRO_EDGE) return "edge";
    if (reference->type == PRO_POINT) return "point";
    return "other";
}

static void ReplyAssemblyReference(const BridgeAssemblyReference *reference, int assembly_side)
{
    const char *side;
    if (!reference->valid) {
        ReplyAdd("null");
        return;
    }
    side = reference->side == PRO_DATUM_SIDE_YELLOW ? "yellow" :
           reference->side == PRO_DATUM_SIDE_RED ? "red" : "none";
    ReplyAdd("{\"kind\":\"%s\",\"native_type\":%d,\"id\":%d,\"side\":\"%s\"",
             ReferenceKind(reference), (int)reference->type, reference->id, side);
    if (assembly_side || reference->path.length) {
        ReplyAdd(",\"path\":");
        ReplyComponentPath(&reference->path);
    }
    ReplyAdd("}");
}

static ProError InspectAssemblyConstraints(ProAssembly assembly, int component_id)
{
    BridgeAssemblyConstraint *constraints = NULL;
    ProAsmcomp component;
    ProBoolean state;
    ProError status;
    int count, index;

    status = BridgeAssemblyGetConstraints(assembly, component_id, &constraints, &count);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd(",\"component_id\":%d,\"constraint_count\":%d", component_id, count);
    if (ProFeatureInit((ProSolid)assembly, component_id, &component) == PRO_TK_NO_ERROR) {
        if (ProAsmcompIsPlaced(&component, &state) == PRO_TK_NO_ERROR)
            ReplyAdd(",\"placed\":%s", state ? "true" : "false");
        if (ProAsmcompIsUnderconstrained(&component, &state) == PRO_TK_NO_ERROR)
            ReplyAdd(",\"underconstrained\":%s", state ? "true" : "false");
        if (ProAsmcompIsFrozen(&component, &state) == PRO_TK_NO_ERROR)
            ReplyAdd(",\"frozen\":%s", state ? "true" : "false");
    }
    ReplyAdd(",\"constraints\":[");
    for (index = 0; index < count && !response_full; ++index) {
        const BridgeAssemblyConstraint *constraint = &constraints[index];
        ReplyAdd("%s{\"type\":\"%s\",\"native_type\":%d,\"attributes\":%d,\"assembly_reference\":",
                 index ? "," : "", ConstraintTypeName(constraint->type), (int)constraint->type, constraint->attributes);
        ReplyAssemblyReference(&constraint->assembly_reference, 1);
        ReplyAdd(",\"component_reference\":");
        ReplyAssemblyReference(&constraint->component_reference, 0);
        ReplyAdd(",\"offset_mm\":");
        if (constraint->offset_valid) ReplyAdd("%.17g", constraint->offset);
        else ReplyAdd("null");
        ReplyAdd("}");
    }
    ReplyAdd("]");
    BridgeAssemblyConstraintsFree(&constraints);
    return PRO_TK_NO_ERROR;
}

static void ReplyBomModel(const wchar_t *name, ProMdlType type)
{
    ReplyAdd("\"model\":");
    if (name[0]) ReplyWideString(name);
    else ReplyAdd("null");
    ReplyAdd(",\"model_type\":\"%s\"", ModelTypeName(type));
}

static ProError InspectAssemblyBom(ProAssembly assembly)
{
    BridgeAssemblyBom bom;
    ProError status;
    int index;

    status = BridgeAssemblyBomGet(assembly, &bom);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd(",\"complete\":%s,\"items\":[", bom.complete ? "true" : "false");
    for (index = 0; index < bom.item_count && !response_full; ++index) {
        const BridgeBomItem *item = &bom.items[index];
        ReplyAdd("%s{", index ? "," : "");
        ReplyBomModel(item->model_name, item->model_type);
        ReplyAdd(",\"quantity\":%d,\"available_quantity\":%d}", item->quantity, item->available_quantity);
    }
    ReplyAdd("],\"occurrences\":[");
    for (index = 0; index < bom.occurrence_count && !response_full; ++index) {
        const BridgeBomOccurrence *item = &bom.occurrences[index];
        ReplyAdd("%s{\"path\":", index ? "," : "");
        ReplyComponentPath(&item->path);
        ReplyAdd(",");
        ReplyBomModel(item->model_name, item->model_type);
        ReplyAdd(",\"status\":%d,\"available\":%s}", (int)item->feature_status, item->available ? "true" : "false");
    }
    ReplyAdd("]");
    BridgeAssemblyBomFree(&bom);
    return PRO_TK_NO_ERROR;
}

void ReplyInterferenceComponent(const BridgeComponentPath *path, const wchar_t *name)
{
    ReplyAdd("{\"path\":");
    ReplyComponentPath(path);
    ReplyAdd(",\"model\":");
    ReplyWideString(name);
    ReplyAdd("}");
}

static ProError InspectAssemblyInterference(ProAssembly assembly)
{
    BridgeInterferencePair *pairs = NULL;
    ProError status;
    int count, index;

    status = BridgeAssemblyInterference(assembly, &pairs, &count);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd(",\"pair_count\":%d,\"pairs\":[", count);
    for (index = 0; index < count && !response_full; ++index) {
        const BridgeInterferencePair *pair = &pairs[index];
        ReplyAdd("%s{\"first\":", index ? "," : "");
        ReplyInterferenceComponent(&pair->first_path, pair->first_name);
        ReplyAdd(",\"second\":");
        ReplyInterferenceComponent(&pair->second_path, pair->second_name);
        ReplyAdd(",\"volume_mm3\":");
        if (pair->volume_valid) ReplyAdd("%.17g", pair->volume_mm3);
        else ReplyAdd("null");
        ReplyAdd("}");
    }
    ReplyAdd("]");
    BridgeAssemblyInterferenceFree(&pairs);
    return PRO_TK_NO_ERROR;
}

static void ReplyExplodeMove(const BridgeExplodeMoveInfo *move)
{
    int index;
    const char *type = move->type == PRO_EXPLDANIM_MOVE_TRANSLATE ? "translate" :
                       move->type == PRO_EXPLDANIM_MOVE_ROTATE ? "rotate" : "other";
    ReplyAdd("{\"type\":\"%s\",\"native_type\":%d,\"origin\":", type, move->type);
    ReplyVector(move->origin);
    ReplyAdd(",\"direction\":");
    ReplyVector(move->direction);
    ReplyAdd(",\"value\":");
    if (_finite(move->value)) ReplyAdd("%.17g", move->value);
    else ReplyAdd("null");
    ReplyAdd(",\"paths\":[");
    for (index = 0; index < move->path_count && !response_full; ++index) {
        if (index) ReplyAdd(",");
        ReplyComponentPath(&move->paths[index]);
    }
    ReplyAdd("]}");
}

static ProError InspectAssemblyExplodedViews(ProAssembly assembly)
{
    BridgeExplodeViews views;
    ProError status;
    int index, move_index;

    status = BridgeAssemblyExplodeViewsGet(assembly, &views);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd(",\"exploded\":%s,\"active_name\":", views.exploded ? "true" : "false");
    if (views.active_name[0]) ReplyWideString(views.active_name);
    else ReplyAdd("null");
    ReplyAdd(",\"views\":[");
    for (index = 0; index < views.view_count && !response_full; ++index) {
        const BridgeExplodeView *view = &views.views[index];
        ReplyAdd("%s{\"id\":%d,\"name\":", index ? "," : "", view->id);
        ReplyWideString(view->name);
        ReplyAdd(",\"moves\":[");
        for (move_index = 0; move_index < view->move_count && !response_full; ++move_index) {
            if (move_index) ReplyAdd(",");
            ReplyExplodeMove(&view->moves[move_index]);
        }
        ReplyAdd("]}");
    }
    ReplyAdd("]");
    BridgeAssemblyExplodeViewsFree(&views);
    return PRO_TK_NO_ERROR;
}

static ProError ResolveComponent(ProName name, ProMdl *model)
{
    ProPath path;
    ProMdl candidate = NULL;
    ProMdlType type;
    ProError result;
    ManagedPart *managed;

    for (managed = managed_parts; managed != NULL; managed = managed->next) {
        if (!_wcsicmp(managed->name, name)) {
            *model = managed->model;
            return ConfirmMetric(*model);
        }
    }

    if (ProMdlInit(name, PRO_MDL_PART, &candidate) == PRO_TK_NO_ERROR ||
        ProMdlInit(name, PRO_MDL_ASSEMBLY, &candidate) == PRO_TK_NO_ERROR) {
        result = ProMdlTypeGet(candidate, &type);
        if (result != PRO_TK_NO_ERROR) return result;
        if (type != PRO_MDL_PART && type != PRO_MDL_ASSEMBLY) return PRO_TK_BAD_CONTEXT;
        result = CheckModelOrigin(candidate, 1);
        if (result != PRO_TK_NO_ERROR) return result;
        *model = candidate;
        return ConfirmMetric(candidate);
    }
    if (FindSavedPart(name, path)) type = PRO_MDL_PART;
    else if (FindSavedAssembly(name, path)) type = PRO_MDL_ASSEMBLY;
    else return PRO_TK_E_NOT_FOUND;
    BridgeSetStage(type == PRO_MDL_ASSEMBLY ? "load_assembly_component" : "load_part_component");
    result = ProMdlLoad(path, type, PRO_B_FALSE, &candidate);
    if (result != PRO_TK_NO_ERROR) return result;
    *model = candidate;
    return ConfirmMetric(candidate);
}

static int ParseBoolean(const char *text, int *value)
{
    return ParseInteger(text, 0, value) && *value <= 1;
}

static int ParseComponentPath(const char *text, BridgeComponentPath *path)
{
    path->length = 0;
    if (!strcmp(text, "-")) return 1;
    for (;;) {
        char *end;
        unsigned long id;
        if (path->length >= PRO_MAX_ASSEM_LEVEL || *text < '0' || *text > '9') return 0;
        id = strtoul(text, &end, 10);
        if (id == 0 || id > INT_MAX) return 0;
        path->ids[path->length++] = (int)id;
        if (!*end) return 1;
        if (*end != '/') return 0;
        text = end + 1;
    }
}

static int ParseConstraintReference(char **fields, BridgeAssemblyReference *reference)
{
    if (!strcmp(fields[0], "surface") || !strcmp(fields[0], "datum_plane")) {
        reference->type = PRO_SURFACE;
        reference->datum_plane = strcmp(fields[0], "datum_plane") == 0 ? PRO_B_TRUE : PRO_B_FALSE;
    } else if (!strcmp(fields[0], "axis")) reference->type = PRO_AXIS;
    else if (!strcmp(fields[0], "coordinate_system")) reference->type = PRO_CSYS;
    else return 0;
    if (!ParseInteger(fields[1], 1, &reference->id)) return 0;
    if (!strcmp(fields[2], "none")) reference->side = PRO_DATUM_SIDE_NONE;
    else if (!strcmp(fields[2], "yellow")) reference->side = PRO_DATUM_SIDE_YELLOW;
    else if (!strcmp(fields[2], "red")) reference->side = PRO_DATUM_SIDE_RED;
    else return 0;
    reference->valid = PRO_B_TRUE;
    return 1;
}

static int ParseConstraint(char **fields, BridgeAssemblyConstraint *constraint)
{
    size_t index;
    for (index = 0; index < _countof(constraint_types); ++index) {
        if (!strcmp(fields[0], constraint_types[index].name)) break;
    }
    if (index == _countof(constraint_types)) return 0;
    constraint->type = constraint_types[index].type;
    constraint->offset_valid = (constraint->type == PRO_ASM_MATE_OFF || constraint->type == PRO_ASM_ALIGN_OFF) ?
        PRO_B_TRUE : PRO_B_FALSE;
    return ParseComponentPath(fields[1], &constraint->assembly_reference.path) &&
        ParseConstraintReference(fields + 2, &constraint->assembly_reference) &&
        ParseConstraintReference(fields + 5, &constraint->component_reference) &&
        ParseLength(fields[8], 1, &constraint->offset) && (constraint->offset_valid || constraint->offset == 0.0);
}

static ProError SetAssemblyConstraints(ProAssembly assembly, int component_id, char **fields, size_t field_count)
{
    BridgeAssemblyConstraint constraints[BRIDGE_MAX_CONSTRAINTS] = {0};
    ProError status;
    size_t index, count = field_count / CONSTRAINT_FIELDS;

    if (field_count % CONSTRAINT_FIELDS || count < 1 || count > _countof(constraints)) return PRO_TK_BAD_INPUTS;
    for (index = 0; index < count; ++index) {
        if (!ParseConstraint(fields + index * CONSTRAINT_FIELDS, &constraints[index])) return PRO_TK_BAD_INPUTS;
    }
    status = BridgeAssemblySetConstraints(assembly, component_id, constraints, (int)count);
    if (status == PRO_TK_NO_ERROR) {
        FollowEdit((ProMdl)assembly, component_id);
        ReplyAdd(",\"component_id\":%d,\"constraint_count\":%d", component_id, (int)count);
    }
    return status;
}

static ProError CreateAssemblyExplodedView(ProAssembly assembly, ProName view_name, char **fields, size_t field_count,
                                            int replace, int activate)
{
    BridgeExplodeTranslation moves[BRIDGE_MAX_EXPLODE_MOVES] = {0};
    ProError status;
    size_t index, count = field_count / EXPLODE_MOVE_FIELDS;

    if (field_count % EXPLODE_MOVE_FIELDS || count < 1 || count > _countof(moves)) return PRO_TK_BAD_INPUTS;
    for (index = 0; index < count; ++index, fields += EXPLODE_MOVE_FIELDS) {
        if (!ParseComponentPath(fields[0], &moves[index].path) || !moves[index].path.length ||
            !ParseLength(fields[1], 1, &moves[index].translation[0]) ||
            !ParseLength(fields[2], 1, &moves[index].translation[1]) ||
            !ParseLength(fields[3], 1, &moves[index].translation[2])) return PRO_TK_BAD_INPUTS;
    }
    status = BridgeAssemblyExplodeCreate(assembly, view_name, moves, (int)count, replace, activate);
    if (status == PRO_TK_NO_ERROR) {
        ReplyAdd(",\"view_name\":");
        ReplyWideString(view_name);
        ReplyAdd(",\"move_count\":%d", (int)count);
    }
    return status;
}

static ProError InspectAssemblyGeometry(ProAssembly assembly, char **fields, size_t count)
{
    BridgeComponentPath path;
    ProAsmcomppath native_path;
    ProMdl model;
    ProName name;
    ProError status;
    int include_edges, include_references, include_quilts, surface_id = 0;

    if ((count != 4 && count != 5) || !ParseComponentPath(fields[0], &path) ||
        !ParseBoolean(fields[1], &include_edges) || !ParseBoolean(fields[2], &include_references) ||
        !ParseBoolean(fields[3], &include_quilts) || (count == 5 && !ParseInteger(fields[4], 1, &surface_id)))
        return PRO_TK_BAD_INPUTS;
    status = BridgeAssemblyResolvePath(assembly, &path, &native_path, &model);
    if (status == PRO_TK_NO_ERROR) status = ConfirmMetric(model);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd(",\"component_path\":");
    ReplyComponentPath(&path);
    if (ProMdlNameGet(model, name) == PRO_TK_NO_ERROR) {
        ReplyAdd(",\"component_model\":");
        ReplyWideString(name);
    }
    return InspectGeometry((ProSolid)model, surface_id, include_edges, include_references, include_quilts);
}

static int RigidTransform(const ProMatrix matrix)
{
    int row, column, axis;
    double determinant;
    for (row = 0; row < 4; ++row) {
        for (column = 0; column < 4; ++column) if (!_finite(matrix[row][column])) return 0;
        if (fabs(matrix[row][3] - identity_frame[row][3]) > 1e-7) return 0;
    }
    for (row = 0; row < 3; ++row) {
        for (column = 0; column <= row; ++column) {
            double dot = 0;
            for (axis = 0; axis < 3; ++axis) dot += matrix[row][axis] * matrix[column][axis];
            if (fabs(dot - identity_frame[row][column]) > 1e-7) return 0;
        }
    }
    determinant = matrix[0][0] * (matrix[1][1] * matrix[2][2] - matrix[1][2] * matrix[2][1]) -
                  matrix[0][1] * (matrix[1][0] * matrix[2][2] - matrix[1][2] * matrix[2][0]) +
                  matrix[0][2] * (matrix[1][0] * matrix[2][1] - matrix[1][1] * matrix[2][0]);
    return fabs(determinant - 1.0) <= 1e-6;
}

ProError BridgeComponentFrame(ProAssembly root, const BridgeComponentPath *path, ProMdl *model, ProMatrix frame)
{
    ProAsmcomppath native_path;
    ProError status;
    if (!path->length) {
        *model = (ProMdl)root;
        memcpy(frame, identity_frame, sizeof(ProMatrix));
        return PRO_TK_NO_ERROR;
    }
    status = BridgeAssemblyResolvePath(root, path, &native_path, model);
    if (status == PRO_TK_NO_ERROR) status = ConfirmMetric(*model);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("read_component_to_root_transform");
    status = ProAsmcomppathTrfGet(&native_path, PRO_B_TRUE, frame);
    if (status == PRO_TK_NO_ERROR && !RigidTransform(frame)) return PRO_TK_INVALID_MATRIX;
    return status;
}

static void ReplyInstance(const BridgeComponentPath *path, ProMdl model)
{
    ProName name;
    ProMdlType type;
    ReplyAdd(",\"component_path\":");
    ReplyComponentPath(path);
    if (ProMdlNameGet(model, name) == PRO_TK_NO_ERROR) {
        ReplyAdd(",\"component_model\":");
        ReplyWideString(name);
    }
    if (ProMdlTypeGet(model, &type) == PRO_TK_NO_ERROR)
        ReplyAdd(",\"component_type\":\"%s\"", ModelTypeName(type));
}

static ProError InspectInstance(ProAssembly root, const char *command, const char *path_text)
{
    ProMatrix frame;
    BridgeComponentPath path;
    ProMdl model;
    ProError result;
    int bounds = !strcmp(command, "component_bounds");
    if (!ParseComponentPath(path_text, &path) || (!path.length && !bounds)) return PRO_TK_BAD_INPUTS;
    result = BridgeComponentFrame(root, &path, &model, frame);
    if (result != PRO_TK_NO_ERROR) return result;
    ReplyInstance(&path, model);
    ReplyAdd(",\"position\":");
    ReplyMatrix(frame);
    ReplyAdd(",\"origin_mm\":");
    ReplyVector(frame[3]);
    ReplyAdd(",\"x_axis\":");
    ReplyVector(frame[0]);
    ReplyAdd(",\"y_axis\":");
    ReplyVector(frame[1]);
    ReplyAdd(",\"z_axis\":");
    ReplyVector(frame[2]);
    if (bounds) return BridgeReadBounds((ProSolid)model, frame);
    if (!strcmp(command, "component_mass_properties")) return BridgeReadMass((ProSolid)model, frame);
    return PRO_TK_NO_ERROR;
}

typedef struct OccurrenceQuery {
    int offset, limit, bounds, mass;
    ProName query;
    const char *type, *state;
    BridgeComponentPath parent;
    ProName parameter;
    int check_value;
    ProLine value;
} OccurrenceQuery;

static const char *OccurrenceState(const BridgeBomOccurrence *item)
{
    if (item->feature_status >= PRO_FEAT_FAMTAB_SUPPRESSED && item->feature_status <= PRO_FEAT_SUPPRESSED)
        return "suppressed";
    if (item->feature_status == PRO_FEAT_ACTIVE && item->available) return "active";
    return "unavailable";
}

static int MatchParameterValue(const ProParamvalue *value, const wchar_t *expected)
{
    wchar_t *end;
    double number;
    if (value->type == PRO_PARAM_STRING) return !_wcsicmp(value->value.s_val, expected);
    if (value->type == PRO_PARAM_BOOLEAN) return !_wcsicmp(value->value.l_val ? L"true" : L"false", expected);
    if (!*expected || wcsspn(expected, L"0123456789.eE+-") != wcslen(expected)) return 0;
    number = _wcstod_l(expected, &end, wire_locale);
    if (*end || !_finite(number)) return 0;
    if (value->type == PRO_PARAM_INTEGER || value->type == PRO_PARAM_NOTE_ID) return number == value->value.i_val;
    return value->type == PRO_PARAM_DOUBLE && _finite(value->value.d_val) &&
           fabs(number - value->value.d_val) <= 1e-12 * fabs(number);
}

static ProError MatchParameter(ProAssembly root, const BridgeBomOccurrence *item, OccurrenceQuery *query, int *match)
{
    ProAsmcomppath path;
    ProMdl model;
    ProModelitem owner;
    ProParameter parameter;
    ProParamvalue value = {0};
    ProError status;
    *match = 0;
    if (!item->available) return PRO_TK_NO_ERROR;
    status = BridgeAssemblyResolvePath(root, &item->path, &path, &model);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("check_component_model_parameter");
    status = ProMdlToModelitem(model, &owner);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProParameterInit(&owner, query->parameter, &parameter);
    if (status == PRO_TK_E_NOT_FOUND) return PRO_TK_NO_ERROR;
    if (status != PRO_TK_NO_ERROR) return status;
    if (!query->check_value) *match = 1;
    else {
        status = ProParameterScaledvalueGet(&parameter, &value);
        if (status == PRO_TK_NO_ERROR) *match = MatchParameterValue(&value, query->value);
    }
    return status;
}

static int MatchOccurrence(const BridgeBomOccurrence *item, const OccurrenceQuery *query)
{
    const wchar_t *cursor;
    size_t length;
    if (query->parent.length >= item->path.length || memcmp(item->path.ids, query->parent.ids,
        (size_t)query->parent.length * sizeof(item->path.ids[0]))) return 0;
    if (strcmp(query->type, "all") && strcmp(query->type, ModelTypeName(item->model_type))) return 0;
    if (strcmp(query->state, "all") && strcmp(query->state, OccurrenceState(item))) return 0;
    if (!query->query[0]) return 1;
    length = wcslen(query->query);
    for (cursor = item->model_name; *cursor; ++cursor) if (!_wcsnicmp(cursor, query->query, length)) return 1;
    return 0;
}

static void ReplyOccurrence(ProAssembly root, const BridgeBomOccurrence *item, const OccurrenceQuery *query)
{
    ProMatrix frame;
    ProMdl model;
    ProError status;
    ReplyAdd("{\"path\":");
    ReplyComponentPath(&item->path);
    ReplyAdd(",");
    ReplyBomModel(item->model_name, item->model_type);
    ReplyAdd(",\"status\":\"%s\",\"feature_status\":%d,\"available\":%s,\"position\":",
             OccurrenceState(item), (int)item->feature_status, item->available ? "true" : "false");
    if (!item->available) {
        ReplyAdd("null}");
        return;
    }
    status = BridgeComponentFrame(root, &item->path, &model, frame);
    if (status != PRO_TK_NO_ERROR) {
        ReplyAdd("null,\"spatial_error\":%d}", (int)status);
        return;
    }
    ReplyMatrix(frame);
    if (query->bounds) {
        status = BridgeReadBounds((ProSolid)model, frame);
        if (status != PRO_TK_NO_ERROR) ReplyAdd(",\"bounds_error\":%d", (int)status);
    }
    if (query->mass) {
        status = BridgeReadMass((ProSolid)model, frame);
        if (status != PRO_TK_NO_ERROR) ReplyAdd(",\"mass_error\":%d", (int)status);
    }
    ReplyVersionStamp(model);
    ReplyAdd("}");
}

static int ParsePage(char **fields, int *offset, int *limit)
{
    return ParseInteger(fields[0], 0, offset) && ParseInteger(fields[1], 1, limit) && *limit <= 100;
}

static ProError InspectOccurrencePage(ProAssembly root, char **fields, size_t count)
{
    OccurrenceQuery query = {0};
    BridgeAssemblyBom bom;
    ProError status;
    int index, total = 0, returned = 0;
    query.type = query.state = "all";
    if (!ParsePage(fields, &query.offset, &query.limit) || !ParseBoolean(fields[2], &query.bounds) ||
        !ParseBoolean(fields[3], &query.mass)) return PRO_TK_BAD_INPUTS;
    if (count >= 8) {
        query.type = fields[5];
        query.state = fields[6];
        if ((strcmp(fields[4], "*") && !ParseReadName(fields[4], query.query, 1)) ||
            (strcmp(query.type, "all") && strcmp(query.type, "part") && strcmp(query.type, "assembly")) ||
            (strcmp(query.state, "all") && strcmp(query.state, "active") && strcmp(query.state, "suppressed") &&
             strcmp(query.state, "unavailable")) || !ParseComponentPath(fields[7], &query.parent)) return PRO_TK_BAD_INPUTS;
        if (count >= 9) {
            wchar_t *cursor;
            if (!ParseReadName(fields[8], query.parameter, 1) || wcschr(query.parameter, L'-')) return PRO_TK_BAD_INPUTS;
            for (cursor = query.parameter; *cursor; ++cursor)
                if (*cursor >= L'a' && *cursor <= L'z') *cursor = (wchar_t)(*cursor - L'a' + L'A');
            if (count == 10) {
                if (fields[9][0] != '~' || !ParseReadText(fields[9], query.value, PRO_LINE_SIZE)) return PRO_TK_BAD_INPUTS;
                for (cursor = query.value; *cursor; ++cursor) if (*cursor < 32 || *cursor == 127) return PRO_TK_BAD_INPUTS;
                query.check_value = 1;
            }
        }
    }
    status = BridgeAssemblyBomGet(root, &bom);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd(",\"complete\":%s,\"occurrences\":[", bom.complete ? "true" : "false");
    for (index = 0; index < bom.occurrence_count && !response_full; ++index) {
        const BridgeBomOccurrence *item = &bom.occurrences[index];
        if (!MatchOccurrence(item, &query)) continue;
        if (query.parameter[0]) {
            int match;
            status = MatchParameter(root, item, &query, &match);
            if (status != PRO_TK_NO_ERROR) break;
            if (!match) continue;
        }
        if (total++ < query.offset || returned == query.limit) continue;
        if (returned++) ReplyAdd(",");
        ReplyOccurrence(root, item, &query);
    }
    ReplyAdd("],\"total\":%d,\"next_offset\":", total);
    if (total > query.offset + returned) ReplyAdd("%d", query.offset + returned);
    else ReplyAdd("null");
    BridgeAssemblyBomFree(&bom);
    return status;
}

static ProError ExecuteAssembly(ProName name, char **fields, size_t count)
{
    const char *command = fields[0];
    ProMdl model, component;
    ProName sub_name;
    ProError status;
    int component_id, fixed, replace, activate;
    double translation[3], rotation[3];

    status = TrackedAssembly(name, &model);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("validate_assembly_arguments");
    if (!strcmp(command, "assembly_add_component") && count == 10 && ParseName(fields[2], sub_name) &&
        ParseLength(fields[3], 1, &translation[0]) && ParseLength(fields[4], 1, &translation[1]) &&
        ParseLength(fields[5], 1, &translation[2]) && ParseLength(fields[6], 1, &rotation[0]) &&
        ParseLength(fields[7], 1, &rotation[1]) && ParseLength(fields[8], 1, &rotation[2]) &&
        ParseBoolean(fields[9], &fixed)) {
        ProFeature component_feature = {0};
        status = ResolveComponent(sub_name, &component);
        if (status != PRO_TK_NO_ERROR) return status;
        status = BridgeAssemblyAddComponent((ProAssembly)model, (ProSolid)component,
                                            translation, rotation, fixed, &component_feature);
        if (status == PRO_TK_NO_ERROR) {
            FollowEdit(model, component_feature.id);
            ReplyAdd(",\"feature_id\":%d,\"type\":\"component\",\"component\":", component_feature.id);
            ReplyWideString(sub_name);
        }
        return status;
    }
    if (!strcmp(command, "assembly_set_constraints") && count > 3 && ParseInteger(fields[2], 1, &component_id))
        return SetAssemblyConstraints((ProAssembly)model, component_id, fields + 3, count - 3);
    if (!strcmp(command, "assembly_explode_create") && count > 5 && ParseIdentifier(fields[2], sub_name, 0) &&
        ParseBoolean(fields[3], &replace) && ParseBoolean(fields[4], &activate))
        return CreateAssemblyExplodedView((ProAssembly)model, sub_name, fields + 5, count - 5, replace, activate);
    if (!strcmp(command, "assembly_explode_show") && count == 3 && ParseIdentifier(fields[2], sub_name, 0))
        return BridgeAssemblyExplodeShow((ProAssembly)model, sub_name);
    if (!strcmp(command, "assembly_unexplode") && count == 2) return BridgeAssemblyUnexplode((ProAssembly)model);
    if (!strcmp(command, "assembly_explode_views") && count == 2) return InspectAssemblyExplodedViews((ProAssembly)model);
    return PRO_TK_BAD_INPUTS;
}

static int ParseSketchPlacement(char **fields, size_t count, size_t base, BridgeSketchPlacement *placement)
{
    if (count == base) return 1;
    if (count != base + 2) return 0;
    if (!strcmp(fields[base], "surface")) return ParseInteger(fields[base + 1], 1, &placement->surface_id);
    if (!strcmp(fields[base], "datum")) return ParseInteger(fields[base + 1], 1, &placement->datum_plane_id);
    return 0;
}

static int ParseExtrudeDirection(const char *field, BridgeExtrudeDirection *direction)
{
    if (!strcmp(field, "auto")) *direction = BRIDGE_EXTRUDE_DEFAULT;
    else if (!strcmp(field, "+z")) *direction = BRIDGE_EXTRUDE_POSITIVE_Z;
    else if (!strcmp(field, "-z")) *direction = BRIDGE_EXTRUDE_NEGATIVE_Z;
    else if (!strcmp(field, "+normal")) *direction = BRIDGE_EXTRUDE_POSITIVE_NORMAL;
    else if (!strcmp(field, "-normal")) *direction = BRIDGE_EXTRUDE_NEGATIVE_NORMAL;
    else return 0;
    return 1;
}

static void ReplyActiveModel(int desktop)
{
    ProMdl model;
    ProName name;
    ProMdlType type;
    ProBoolean modified;
    if (ProMdlCurrentGet(&model) != PRO_TK_NO_ERROR || !model || ProMdlNameGet(model, name) != PRO_TK_NO_ERROR) {
        ReplyAdd(",\"active_model\":null");
        return;
    }
    if (desktop) PartReply(name);
    ReplyAdd(",\"active_model\":");
    ReplyWideString(name);
    if (ProMdlTypeGet(model, &type) == PRO_TK_NO_ERROR) {
        if (desktop) ReplyAdd(",\"model_type\":\"%s\"", ModelTypeName(type));
        ReplyAdd(",\"active_model_type\":\"%s\"", ModelTypeName(type));
    }
    if (ProMdlModificationVerify(model, &modified) == PRO_TK_NO_ERROR)
        ReplyAdd(",\"active_modified\":%s", modified ? "true" : "false");
}

static int ClearanceRead(const char *command)
{
    return !strcmp(command, "minimum_distance") || !strcmp(command, "assembly_clearance") ||
           !strcmp(command, "keepout_check");
}

static int ParseExclusions(char *text, BridgeClearanceQuery *query)
{
    char *end, *separator;
    if (!strcmp(text, "-")) return 1;
    do {
        BridgePathPair *pair;
        if (query->excluded_count >= BRIDGE_MAX_EXCLUSIONS) return 0;
        pair = &query->excluded[query->excluded_count++];
        end = strchr(text, ';');
        if (end) *end++ = '\0';
        separator = strchr(text, ',');
        if (!separator) return 0;
        *separator++ = '\0';
        if (!ParseComponentPath(text, &pair->first) || !pair->first.length ||
            !ParseComponentPath(separator, &pair->second) || !pair->second.length) return 0;
        text = end;
    } while (text);
    return 1;
}

static ProError ScreenshotPath(const char *token, ProPath path)
{
    ProPath directory;
    DWORD attributes;
    int index;
    BridgeSetStage("prepare_session_screenshot");
    if (strlen(token) != 24) return PRO_TK_BAD_INPUTS;
    for (index = 0; index < 24; ++index) if (HexDigit(token[index]) < 0) return PRO_TK_BAD_INPUTS;
    if (!JoinPath(directory, session_path, L"reports") ||
        _snwprintf_s(path, PRO_PATH_SIZE, _TRUNCATE, L"%ls\\gap_%hs.jpg", directory, token) < 0)
        return PRO_TK_BAD_INPUTS;
    if (!CreateDirectoryW(directory, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return PRO_TK_GENERAL_ERROR;
    attributes = GetFileAttributesW(directory);
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return PRO_TK_BAD_CONTEXT;
    return PRO_TK_NO_ERROR;
}

static ProError ExecuteClearance(ProAssembly assembly, char **fields, size_t count, int allow_view)
{
    BridgeClearanceQuery query = {0};
    BridgeClearanceTarget target = {0};
    ProPath image;
    ProError status;
    int focus = !strcmp(fields[0], "focus_pair"), nearest, capture;
    BridgeSetStage("validate_clearance_arguments");
    if (count != 8 || !ParseComponentPath(fields[2], &query.scope.first) ||
        !ParseComponentPath(fields[3], &query.scope.second) || !ParseLength(fields[4], 1, &query.threshold) ||
        query.threshold < 0 || !ParseExclusions(fields[5], &query)) return PRO_TK_BAD_INPUTS;
    query.single = focus || !strcmp(fields[0], "minimum_distance");
    query.keepout = !strcmp(fields[0], "keepout_check");
    if ((query.single && (!query.scope.first.length || !query.scope.second.length || query.excluded_count ||
            (query.scope.first.length == query.scope.second.length && !memcmp(query.scope.first.ids,
             query.scope.second.ids, (size_t)query.scope.first.length * sizeof(int))))) ||
        (query.keepout && !query.scope.first.length)) return PRO_TK_BAD_INPUTS;
    nearest = !strcmp(fields[6], "nearest");
    capture = strcmp(fields[7], "-") != 0;
    if ((!allow_view && (focus || capture || strcmp(fields[6], "none"))) ||
        (allow_view && !nearest && strcmp(fields[6], "pair"))) return PRO_TK_BAD_INPUTS;
    status = BridgeClearanceScan(assembly, &query, &target);
    if (status != PRO_TK_NO_ERROR || !allow_view) return status;
    if (!target.paths.first.length) {
        ReplyAdd(",\"screenshot_error\":\"No successfully measured pair to display.\"");
        return PRO_TK_NO_ERROR;
    }
    if (capture) status = ScreenshotPath(fields[7], image);
    if (status == PRO_TK_NO_ERROR) {
        status = BridgeFocusPair(assembly, &target.paths.first, &target.paths.second,
                                 nearest && target.measurement.points_valid ? target.measurement.points : NULL,
                                 capture ? image : NULL);
        ReplyFocus((ProMdl)assembly, status, BridgeLastFocus());
    }
    if (status != PRO_TK_NO_ERROR) {
        if (focus) return status;
        ReplyAdd(",\"screenshot_error\":\"%s (%d)\"", current_stage, (int)status);
    } else if (capture) {
        ReplyAdd(",\"screenshot_path\":");
        ReplyWideString(image);
    }
    return PRO_TK_NO_ERROR;
}

static ProMdlType ReadModelType(const char *command)
{
    static const char *assembly_commands[] = {
        "assembly_inspect", "assembly_geometry", "assembly_get_constraints", "assembly_bom",
        "assembly_interference", "assembly_tree", "component_search", "component_transform",
        "component_coordinates", "component_bounds", "component_mass_properties", "assembly_mass_properties"
    };
    size_t index;
    if (ClearanceRead(command)) return PRO_MDL_ASSEMBLY;
    if (!strcmp(command, "sketch_constraints") || !strcmp(command, "sheet_metal_info") ||
        !strcmp(command, "inspect") || !strcmp(command, "geometry") || !strcmp(command, "part_mass_properties") ||
        !strcmp(command, "model_parameters")) return PRO_MDL_PART;
    for (index = 0; index < _countof(assembly_commands); ++index)
        if (!strcmp(command, assembly_commands[index])) return PRO_MDL_ASSEMBLY;
    return PRO_MDL_UNUSED;
}

static void ReplyVersionStamp(ProMdl model)
{
    ProWVerstamp stamp = NULL;
    char *ascii = NULL;
    wchar_t text[512];
    if (ProMdlVerstampGet(model, &stamp) == PRO_TK_NO_ERROR && stamp &&
        ProVerstampStringGet(stamp, &ascii) == PRO_TK_NO_ERROR && ascii &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ascii, -1, text, _countof(text))) {
        ReplyAdd(",\"version_stamp\":");
        ReplyWideString(text);
    }
    if (ascii) ProVerstampStringFree(&ascii);
    if (stamp) ProVerstampFree(&stamp);
}

static ProError ExecuteDelivery(ProName name, char **fields, size_t count)
{
    ProMdl model;
    ProMdlType type;
    ProPath root, directory;
    ProError status;
    DWORD attributes;
    int index;
    BridgeSetStage("validate_delivery_request");
    if (count != 5 || strlen(fields[4]) != 24 || strspn(fields[4], "0123456789abcdef") != 24)
        return PRO_TK_BAD_INPUTS;
    if (!strcmp(fields[2], "part")) type = PRO_MDL_PART;
    else if (!strcmp(fields[2], "assembly")) type = PRO_MDL_ASSEMBLY;
    else return PRO_TK_BAD_INPUTS;
    status = TrackedModel(name, type, &model);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("require_session_release_directory");
    if (!JoinPath(root, session_path, L"releases") ||
        _snwprintf_s(directory, PRO_PATH_SIZE, _TRUNCATE, L"%ls\\%hs", root, fields[4]) < 0)
        return PRO_TK_BAD_INPUTS;
    for (index = 0; index < 2; ++index) {
        attributes = GetFileAttributesW(index ? directory : root);
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return PRO_TK_BAD_CONTEXT;
    }
    ReplyVersionStamp(model);
    return BridgeDeliver(model, fields[3], directory);
}

static ProError ExecuteRead(char **fields, size_t count)
{
    const char *command = fields[0];
    ProMdlType type = ReadModelType(command);
    ProName name;
    ProMdl model;
    ProError result;
    BridgeComponentPath path = {0};
    ProAsmcomppath native_path;
    int edges, references, quilts, id = 0, offset = 0, limit = 0;
    int parameters = !strcmp(command, "model_parameters");
    BridgeSetStage("validate_read_request");
    if (type == PRO_MDL_UNUSED || count < 2 || !ParseReadName(fields[1], name, 0)) return PRO_TK_BAD_INPUTS;
    if (parameters) {
        if (count != 6 || !ParseComponentPath(fields[3], &path) || !ParsePage(fields + 4, &offset, &limit))
            return PRO_TK_BAD_INPUTS;
        if (!strcmp(fields[2], "assembly")) type = PRO_MDL_ASSEMBLY;
        else if (strcmp(fields[2], "part") || path.length) return PRO_TK_BAD_INPUTS;
    }
    BridgeSetStage(type == PRO_MDL_ASSEMBLY ? "find_loaded_assembly" : "find_loaded_part");
    result = ProMdlInit(name, type, &model);
    if (result != PRO_TK_NO_ERROR) return result;
    PartReply(name);
    if (!strcmp(command, "assembly_inspect") || !strcmp(command, "assembly_bom")) ReplyVersionStamp(model);
    if (parameters) {
        if (path.length) {
            result = BridgeAssemblyResolvePath((ProAssembly)model, &path, &native_path, &model);
            if (result != PRO_TK_NO_ERROR) return result;
            ReplyInstance(&path, model);
        }
        return BridgeReadParameters(model, offset, limit);
    }
    result = ConfirmMetric(model);
    if (result != PRO_TK_NO_ERROR) return result;
    BridgeSetStage("validate_read_arguments");
    if (!strcmp(command, "inspect") && (count == 2 || count == 3)) {
        int include_mass = -1;
        if (count == 3 && !ParseBoolean(fields[2], &include_mass)) return PRO_TK_BAD_INPUTS;
        result = InspectPart(model, include_mass);
        if (result == PRO_TK_NO_ERROR) ReplyVersionStamp(model);
        return result;
    }
    if (!strcmp(command, "sheet_metal_info") && count == 2) return BridgeSheetInfo((ProSolid)model);
    if (!strcmp(command, "sketch_constraints") && count == 3 && ParseInteger(fields[2], 1, &id))
        return BridgeSketchConstraints((ProSolid)model, id);
    if (!strcmp(command, "geometry") && (count == 5 || count == 6) && ParseBoolean(fields[2], &edges) &&
        ParseBoolean(fields[3], &references) && ParseBoolean(fields[4], &quilts) &&
        (count == 5 || ParseInteger(fields[5], 1, &id)))
        return InspectGeometry((ProSolid)model, id, edges, references, quilts);
    if (!strcmp(command, "assembly_inspect") && count == 2) return InspectAssembly(model);
    if (!strcmp(command, "assembly_geometry")) return InspectAssemblyGeometry((ProAssembly)model, fields + 2, count - 2);
    if (!strcmp(command, "assembly_get_constraints") && count == 3 && ParseInteger(fields[2], 1, &id))
        return InspectAssemblyConstraints((ProAssembly)model, id);
    if (!strcmp(command, "assembly_bom") && count == 2) return InspectAssemblyBom((ProAssembly)model);
    if (!strcmp(command, "assembly_interference") && count == 2) return InspectAssemblyInterference((ProAssembly)model);
    if (ClearanceRead(command)) return ExecuteClearance((ProAssembly)model, fields, count, 0);
    if ((!strcmp(command, "assembly_tree") && count == 6) ||
        (!strcmp(command, "component_search") && count >= 10 && count <= 12)) {
        result = InspectOccurrencePage((ProAssembly)model, fields + 2, count - 2);
        if (result == PRO_TK_NO_ERROR) ReplyVersionStamp(model);
        return result;
    }
    if (count == 2 && (!strcmp(command, "assembly_mass_properties") || !strcmp(command, "part_mass_properties")))
        return BridgeReadMass((ProSolid)model, identity_frame);
    if (count == 3 && !strncmp(command, "component_", 10) && strcmp(command, "component_search"))
        return InspectInstance((ProAssembly)model, command, fields[2]);
    return PRO_TK_BAD_INPUTS;
}

static ProError ExecuteFocus(ProName name, char **fields, size_t count)
{
    ProMdl model;
    ProMdlType type;
    ProError status;
    const char *next = follow_mode;
    int feature_id;
    BridgeSetStage("validate_view_focus");
    if (count != 6 || !ParseInteger(fields[4], 0, &feature_id)) return PRO_TK_BAD_INPUTS;
    if (!strcmp(fields[2], "part")) type = PRO_MDL_PART;
    else if (!strcmp(fields[2], "assembly")) type = PRO_MDL_ASSEMBLY;
    else return PRO_TK_BAD_INPUTS;
    if (!strcmp(fields[5], "auto")) next = "auto";
    else if (!strcmp(fields[5], "fit")) next = "fit";
    else if (!strcmp(fields[5], "off")) next = "off";
    else if (strcmp(fields[5], "keep")) return PRO_TK_BAD_INPUTS;
    if (strcmp(fields[3], "fit") && strcmp(fields[3], "refresh") && strcmp(fields[3], "feature"))
        return PRO_TK_BAD_INPUTS;
    status = TrackedModel(name, type, &model);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("focus_model_window");
    status = BridgeFocusView(model, fields[3], feature_id);
    if (status == PRO_TK_NO_ERROR) {
        follow_mode = next;
        ReplyFocus(model, status, BridgeLastFocus());
    }
    return status;
}

static ProError Execute(char *request)
{
    char *fields[REQUEST_FIELDS];
    char *context;
    char *field;
    size_t count = 0;
    ProName name;
    ProMdl model;
    ProFeature feature = {0};
    BridgeSketchPlacement sketch_placement = {0};
    BridgeExtrudeDirection extrude_direction = BRIDGE_EXTRUDE_DEFAULT;
    ProError result;
    double width, height, diameter, center_u = 0.0, center_v = 0.0, angle, depth;
    int reference_id, second_id, instance_count, created_id = 0;
    BridgeSetStage("validate_request");
    for (field = strtok_s(request, "\t\r\n", &context); field; field = strtok_s(NULL, "\t\r\n", &context)) {
        if (count == sizeof(fields) / sizeof(fields[0])) return PRO_TK_BAD_INPUTS;
        fields[count++] = field;
    }
    if (count == 1 && !strcmp(fields[0], "status")) {
        ReplyAdd(",\"pid\":%lu,\"protocol\":%d,\"bridge_version\":\"%s\"",
                 (unsigned long)GetCurrentProcessId(), BRIDGE_PROTOCOL, BRIDGE_VERSION);
        if (tracked_model) PartReply(tracked_name);
        ReplyAdd(",\"follow\":\"%s\"", follow_mode);
        ReplyActiveModel(0);
        return PRO_TK_NO_ERROR;
    }
    if (count == 8 && (!strcmp(fields[0], "focus_pair") || (ClearanceRead(fields[0]) && strcmp(fields[6], "none")))) {
        if (!ParseName(fields[1], name)) return PRO_TK_BAD_INPUTS;
        result = TrackedAssembly(name, &model);
        if (result != PRO_TK_NO_ERROR) return result;
        PartReply(name);
        return ExecuteClearance((ProAssembly)model, fields, count, 1);
    }
    if (count && ReadModelType(fields[0]) != PRO_MDL_UNUSED) return ExecuteRead(fields, count);
    if (count < 2 || !ParseName(fields[1], name)) return PRO_TK_BAD_INPUTS;
    PartReply(name);
    if (!strcmp(fields[0], "view_focus")) return ExecuteFocus(name, fields, count);
    if (!strcmp(fields[0], "deliver")) return ExecuteDelivery(name, fields, count);
    if (!strcmp(fields[0], "new") && count == 3 &&
        (!strcmp(fields[2], "solid") || !strcmp(fields[2], "sheet_metal")))
        return NewPart(name, !strcmp(fields[2], "sheet_metal"));
    if (!strcmp(fields[0], "new_assembly") && count == 2) return NewAssembly(name);
    if (!strcmp(fields[0], "open") && count == 3 && ParseInteger(fields[2], 0, &reference_id) && reference_id <= 1)
        return OpenPart(name, reference_id);
    if (!strcmp(fields[0], "open_assembly") && count == 3 && ParseInteger(fields[2], 0, &reference_id) && reference_id <= 1)
        return OpenAssembly(name, reference_id);
    if (!strncmp(fields[0], "assembly_", 9)) return ExecuteAssembly(name, fields, count);
    if (!strcmp(fields[0], "save_assembly") && count == 2) {
        result = TrackedAssembly(name, &model);
        if (result != PRO_TK_NO_ERROR) return result;
        return SaveModel(model, PRO_MDL_ASSEMBLY);
    }
    result = TrackedPart(name, &model);
    if (result != PRO_TK_NO_ERROR) return result;
    if (!strcmp(fields[0], "save") && count == 2) return SavePart(model);
    BridgeSetStage("validate_model_arguments");
    if (!strcmp(fields[0], "copy_part") && count == 3) {
        ProName destination;
        if (!ParseName(fields[2], destination)) return PRO_TK_BAD_INPUTS;
        return CopyPart(model, destination);
    }
    if (!strcmp(fields[0], "set_sketch_ratio") && count == 5 && ParseInteger(fields[2], 1, &reference_id) &&
        ParseLength(fields[3], 1, &width) && width >= 0.0 && width <= 1000.0 && ParseBoolean(fields[4], &second_id))
        return RectangleRatio((ProSolid)model, reference_id, width, second_id);
    if (!strcmp(fields[0], "flip_extrusion") && count == 4 && ParseInteger(fields[2], 1, &reference_id) &&
        ParseBoolean(fields[3], &second_id)) {
        result = BridgeFlipExtrusion((ProSolid)model, reference_id, second_id);
        if (result == PRO_TK_NO_ERROR && !second_id) FollowEdit(model, reference_id);
        return result;
    }
    if (!strcmp(fields[0], "dimension") || !strcmp(fields[0], "redefine_features"))
        return ChangeDimensions((ProSolid)model, fields + 2, count - 2, !strcmp(fields[0], "redefine_features"));
    if (!strcmp(fields[0], "feature_state") && count == 5 && ParseInteger(fields[2], 1, &reference_id) &&
        (!strcmp(fields[3], "suppress") || !strcmp(fields[3], "resume")) && ParseBoolean(fields[4], &second_id)) {
        int resume = !strcmp(fields[3], "resume");
        result = BridgeFeatureState((ProSolid)model, reference_id, resume, second_id);
        if (result == PRO_TK_NO_ERROR && !second_id) FollowEdit(model, resume ? reference_id : 0);
        return result;
    }
    if (!strcmp(fields[0], "sketch") &&
        (count == 4 || (ParseSketchPlacement(fields, count, 6, &sketch_placement) &&
                        ParseLength(fields[4], 1, &center_u) && ParseLength(fields[5], 1, &center_v))) &&
        ParseLength(fields[2], 0, &width) && ParseLength(fields[3], 0, &height)) {
        result = BridgeSketchCreate((ProSolid)model, width, height, center_u, center_v, &sketch_placement, &feature);
    } else if (!strcmp(fields[0], "line") && ParseSketchPlacement(fields, count, 6, &sketch_placement) &&
               ParseLength(fields[2], 1, &width) &&
               ParseLength(fields[3], 1, &height) && ParseLength(fields[4], 1, &center_u) &&
               ParseLength(fields[5], 1, &center_v)) {
        result = BridgeLineSketchCreate((ProSolid)model, width, height, center_u, center_v,
                                        &sketch_placement, &feature, &reference_id);
        if (result == PRO_TK_NO_ERROR) ReplyAdd(",\"curve_id\":%d", reference_id);
    } else if (!strcmp(fields[0], "circle") && ParseSketchPlacement(fields, count, 5, &sketch_placement) &&
               ParseLength(fields[2], 1, &center_u) &&
               ParseLength(fields[3], 1, &center_v) && ParseLength(fields[4], 0, &diameter)) {
        result = BridgeCircleSketchCreate((ProSolid)model, center_u, center_v, diameter,
                                          &sketch_placement, &feature, &reference_id);
        if (result == PRO_TK_NO_ERROR) ReplyAdd(",\"curve_id\":%d", reference_id);
    } else if (!strcmp(fields[0], "ring_sketch") && ParseSketchPlacement(fields, count, 6, &sketch_placement) &&
               ParseLength(fields[2], 1, &center_u) && ParseLength(fields[3], 1, &center_v) &&
               ParseLength(fields[4], 0, &width) && ParseLength(fields[5], 0, &height) && width > height) {
        result = BridgeRingSketchCreate((ProSolid)model, center_u, center_v, width, height, &sketch_placement, &feature);
    } else if (!strcmp(fields[0], "arc") && ParseSketchPlacement(fields, count, 7, &sketch_placement) &&
               ParseLength(fields[2], 1, &center_u) &&
               ParseLength(fields[3], 1, &center_v) && ParseLength(fields[4], 0, &width) &&
               ParseLength(fields[5], 1, &angle) && fabs(angle) <= 360.0 &&
               ParseLength(fields[6], 0, &depth) && depth < 360.0) {
        result = BridgeArcSketchCreate((ProSolid)model, center_u, center_v, width, angle, depth,
                                       &sketch_placement, &feature, &reference_id);
        if (result == PRO_TK_NO_ERROR) ReplyAdd(",\"curve_id\":%d", reference_id);
    } else if (!strcmp(fields[0], "axis") && count == 4 &&
               (!strcmp(fields[2], "x") || !strcmp(fields[2], "y") || !strcmp(fields[2], "z")) &&
               ParseLength(fields[3], 1, &width) && (fields[2][0] != 'z' || width == 0.0)) {
        result = BridgeAxisCreate((ProSolid)model, fields[2][0] - 'x', width, &created_id, &reference_id);
        if (result == PRO_TK_NO_ERROR) ReplyAdd(",\"axis_id\":%d", reference_id);
    } else if (!strcmp(fields[0], "extrude") &&
               (count == 4 || (count == 5 && ParseExtrudeDirection(fields[4], &extrude_direction))) &&
               ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 0, &width)) {
        result = BridgeExtrudeCreate((ProSolid)model, reference_id, width, extrude_direction, &feature);
    } else if (!strcmp(fields[0], "extrude_cut") && count == 5 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 1, &depth) && depth >= 0.0 &&
               ParseExtrudeDirection(fields[4], &extrude_direction)) {
        result = BridgeExtrudeCutCreate((ProSolid)model, reference_id, depth, extrude_direction, &created_id);
    } else if (!strcmp(fields[0], "revolve") && count == 6 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseInteger(fields[3], 1, &second_id) && ParseLength(fields[4], 0, &angle) && angle <= 360.0 &&
               (!strcmp(fields[5], "solid") || !strcmp(fields[5], "surface"))) {
        result = BridgeRevolveCreate((ProSolid)model, reference_id, second_id, angle,
                                     !strcmp(fields[5], "surface"), &created_id);
    } else if (!strcmp(fields[0], "sweep") && count == 6 &&
               (!strcmp(fields[2], "curve") || !strcmp(fields[2], "edge")) &&
               ParseInteger(fields[3], 1, &reference_id) && ParseLength(fields[4], 0, &diameter) &&
               (!strcmp(fields[5], "solid") || !strcmp(fields[5], "surface"))) {
        result = BridgeSweepCreate((ProSolid)model, reference_id, !strcmp(fields[2], "edge"), diameter,
                                   !strcmp(fields[5], "surface"), &created_id);
    } else if (!strcmp(fields[0], "fill_surface") && count == 3 && ParseInteger(fields[2], 1, &reference_id)) {
        result = BridgeFillSurfaceCreate((ProSolid)model, reference_id, &created_id);
    } else if (!strcmp(fields[0], "thicken") && count == 5 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 0, &depth) && (!strcmp(fields[4], "both") || !strcmp(fields[4], "one") || !strcmp(fields[4], "two"))) {
        result = BridgeThicken((ProSolid)model, reference_id, depth,
            !strcmp(fields[4], "both") ? 0 : !strcmp(fields[4], "one") ? -1 : 1, &created_id);
    } else if (!strcmp(fields[0], "extrude_surface") && (count == 4 || (count == 5 && ParseExtrudeDirection(fields[4], &extrude_direction))) &&
               ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 0, &depth)) {
        result = BridgeExtrudeSurfaceCreate((ProSolid)model, reference_id, depth, extrude_direction, &created_id);
    } else if (!strcmp(fields[0], "hole") && count == 7 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 1, &width) && ParseLength(fields[4], 1, &height) &&
               ParseLength(fields[5], 0, &diameter) &&
               (!strcmp(fields[6], "edge_offset") || !strcmp(fields[6], "datum_xy"))) {
        result = BridgeHoleCreate((ProSolid)model, reference_id, width, height, diameter,
                                  !strcmp(fields[6], "datum_xy"), &feature);
    } else if (!strcmp(fields[0], "face_hole") && count == 7 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 1, &center_u) && ParseLength(fields[4], 1, &center_v) &&
               ParseLength(fields[5], 0, &diameter) && ParseLength(fields[6], 1, &depth) && depth >= 0.0) {
        result = BridgeFaceHoleCreate((ProSolid)model, reference_id, center_u, center_v, diameter, depth, &feature);
    } else if (!strcmp(fields[0], "slot") && count == 9 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 1, &center_u) && ParseLength(fields[4], 1, &center_v) &&
               ParseLength(fields[5], 0, &width) && ParseLength(fields[6], 0, &height) && width > height &&
               ParseLength(fields[7], 1, &angle) && fabs(angle) <= 360.0 &&
               ParseLength(fields[8], 1, &depth) && depth >= 0.0) {
        result = BridgeSlotCutCreate((ProSolid)model, reference_id, center_u, center_v, width, height, angle, depth, &feature);
    } else if (!strcmp(fields[0], "chamfer") && count == 4 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 0, &width)) {
        result = BridgeChamferCreate((ProSolid)model, reference_id, width, &created_id);
    } else if (!strcmp(fields[0], "round") && count == 4 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 0, &width)) {
        result = BridgeRoundCreate((ProSolid)model, reference_id, width, &created_id);
    } else if (!strcmp(fields[0], "mirror_quilt") && count == 4 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseInteger(fields[3], 1, &second_id)) {
        result = BridgeMirrorQuiltCreate((ProSolid)model, reference_id, second_id, &created_id);
    } else if (!strcmp(fields[0], "linear_pattern") && (count == 6 || count == 9) &&
               ParseInteger(fields[2], 1, &reference_id) && ParseInteger(fields[3], 1, &second_id) &&
               ParseLength(fields[4], 1, &width) && fabs(width) >= 1e-6 &&
               ParseInteger(fields[5], 2, &instance_count) && instance_count <= 100) {
        int plane = 0, rows = 1;
        height = 0.0;
        if (count == 9 && (!ParseInteger(fields[6], 1, &plane) || plane == second_id ||
            !ParseLength(fields[7], 1, &height) || fabs(height) < 1e-6 ||
            !ParseInteger(fields[8], 2, &rows) || rows > 100 / instance_count)) return PRO_TK_BAD_INPUTS;
        result = BridgeLinearPatternCreate((ProSolid)model, reference_id, second_id, width, instance_count,
                                           plane, height, rows, &created_id);
        if (result == PRO_TK_NO_ERROR) ReplyAdd(",\"seed_feature_id\":%d,\"pattern_count\":%d", reference_id, instance_count * rows);
    } else if (!strcmp(fields[0], "circular_pattern") && count == 5 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseInteger(fields[3], 1, &second_id) && ParseInteger(fields[4], 2, &instance_count) && instance_count <= 100) {
        result = BridgeCircularPatternCreate((ProSolid)model, reference_id, second_id, instance_count, &created_id);
        if (result == PRO_TK_NO_ERROR) ReplyAdd(",\"seed_feature_id\":%d,\"pattern_count\":%d", reference_id, instance_count);
    } else if (!strcmp(fields[0], "pattern_count") && count == 4 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseInteger(fields[3], 2, &instance_count) && instance_count <= 100) {
        result = BridgeCircularPatternSetCount((ProSolid)model, reference_id, instance_count, &created_id);
        if (result == PRO_TK_NO_ERROR) ReplyAdd(",\"seed_feature_id\":%d,\"pattern_count\":%d", reference_id, instance_count);
    } else if (!strcmp(fields[0], "sheet_base") && count == 4 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 0, &width)) {
        result = BridgeSheetBaseCreate((ProSolid)model, reference_id, width, &created_id);
    } else if (!strcmp(fields[0], "sheet_flange") && count == 6 && ParseInteger(fields[2], 1, &reference_id) &&
               ParseLength(fields[3], 0, &height) && ParseLength(fields[4], 0, &angle) && angle < 180.0 &&
               ParseLength(fields[5], 0, &width)) {
        result = BridgeSheetFlangeCreate((ProSolid)model, reference_id, height, angle, width, &created_id);
    } else if (!strcmp(fields[0], "sheet_flat") && count == 3 && ParseInteger(fields[2], 1, &reference_id)) {
        result = BridgeSheetFlatPatternCreate((ProSolid)model, reference_id, &created_id);
    } else return PRO_TK_BAD_INPUTS;
    if (result == PRO_TK_NO_ERROR) {
        ProFeattype type;
        FollowEdit(model, created_id ? created_id : feature.id);
        if (created_id) {
            ReplyAdd(",\"feature_id\":%d", created_id);
            if (ProFeatureInit((ProSolid)model, created_id, &feature) != PRO_TK_NO_ERROR) return result;
        } else ReplyAdd(",\"feature_id\":%d", feature.id);
        if (ProFeatureTypeGet(&feature, &type) == PRO_TK_NO_ERROR) {
            ReplyAdd(",\"type\":\"%s\"", FeatureType(&feature, type));
            if (type == PRO_FEAT_CURVE) ReplySketchFrame(&feature);
        }
    }
    return result;
}

static void FinishResponse(ProError result)
{
    if (result == PRO_TK_NO_ERROR) ReplyAdd("}\n");
    if (response_full) {
        result = ERR_OUTPUT_LIMIT;
        BridgeSetStage("inspection_exceeds_response_limit");
    }
    if (result != PRO_TK_NO_ERROR) {
        wchar_t stage[_countof(current_stage)];

        ReplyReset();
        ReplyAdd("{\"ok\":false,\"code\":%d,\"stage\":", (int)result);
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, current_stage, -1, stage, _countof(stage))) {
            wcscpy_s(stage, _countof(stage), L"Creo TOOLKIT operation failed");
        }
        ReplyWideString(stage);
        ReplyAdd("}\n");
    }
}

static void WriteResponse(const wchar_t *path, ProError result)
{
    FinishResponse(result);
    WriteAtomic(path);
}

const char *BridgeDesktopRead(char **fields, size_t count)
{
    wire_locale = _create_locale(LC_NUMERIC, "C");
    if (!wire_locale) return "{\"ok\":false,\"stage\":\"initialize_reader_locale\"}\n";
    ReplyReset();
    ReplyAdd("{\"ok\":true");
    BridgeSetStage("validate_desktop_read_request");
    if (count == 1 && !strcmp(fields[0], "status")) {
        ReplyAdd(",\"reader_version\":\"%s\",\"creo_version\":\"2.0 M250\"", BRIDGE_VERSION);
        ReplyActiveModel(1);
        FinishResponse(PRO_TK_NO_ERROR);
    } else FinishResponse(count >= 2 ? ExecuteRead(fields, count) : PRO_TK_BAD_INPUTS);
    _free_locale(wire_locale);
    wire_locale = NULL;
    return response;
}

static int ValidRequestName(const wchar_t *name)
{
    size_t index;
    if (wcslen(name) != 36 || wcscmp(name + 32, L".req")) return 0;
    for (index = 0; index < 32; ++index) {
        if ((name[index] < L'0' || name[index] > L'9') &&
            (name[index] < L'a' || name[index] > L'f')) return 0;
    }
    return 1;
}

static unsigned __int64 CurrentUnixMilliseconds(void)
{
    FILETIME current;
    ULARGE_INTEGER ticks;
    GetSystemTimeAsFileTime(&current);
    ticks.LowPart = current.dwLowDateTime;
    ticks.HighPart = current.dwHighDateTime;
    return (ticks.QuadPart - 116444736000000000ULL) / 10000ULL;
}

static ProError ProcessSessionRequest(char *request)
{
    char *field_end, *digit;
    unsigned __int64 deadline, now;
    ProError result;
    BridgeSetStage("request_expired_or_belongs_to_another_creo_session");
    if (strlen(request) < 47 || memcmp(request, session_epoch, 32) != 0 || request[32] != '\t')
        return ERR_STALE_REQUEST;
    field_end = strchr(request + 33, '\t');
    if (field_end == NULL || field_end - (request + 33) != 13) return ERR_STALE_REQUEST;
    for (digit = request + 33; digit < field_end; ++digit) {
        if (*digit < '0' || *digit > '9') return ERR_STALE_REQUEST;
    }
    deadline = _strtoui64(request + 33, NULL, 10);
    now = CurrentUnixMilliseconds();
    if (deadline < now || deadline - now > 60000ULL) return ERR_STALE_REQUEST;
    result = Execute(field_end + 1);
    if (result == DEFER_RELOAD) reload_deadline = deadline;
    return result;
}

static ProError ContinueReload(void)
{
    ProPath saved_path;
    ProMdl model;
    ProError result;
    int is_current;
    int expired = GetTickCount() - reload_started >= RELOAD_WAIT_MS || CurrentUnixMilliseconds() >= reload_deadline;

    if (expired && !reload_erase_requested) {
        BridgeSetStage("reload_deadline_expired_before_erase");
        return PRO_TK_E_BUSY;
    }
    BridgeSetStage("verify_model_erased_before_loading_from_disk");
    result = ProMdlInit(reload_name, reload_type, &model);
    if (result == PRO_TK_E_NOT_FOUND) {
        ForgetManagedPart(reload_name, reload_type);
        return reload_type == PRO_MDL_ASSEMBLY ? OpenAssembly(reload_name, 0) : OpenPart(reload_name, 0);
    }
    if (result != PRO_TK_NO_ERROR) return result;
    if (model != reload_model) return PRO_TK_E_FOUND;
    if (reload_erase_requested) return expired ? PRO_TK_E_BUSY : DEFER_RELOAD;

    BridgeSetStage(reload_type == PRO_MDL_ASSEMBLY ? "verify_saved_assembly_is_inactive_before_erase" :
        "verify_saved_part_is_inactive_before_erase");
    result = IsCurrentPart(model, &is_current);
    if (result != PRO_TK_NO_ERROR) return result;
    if (is_current) return DEFER_RELOAD;

    BridgeSetStage("ensure_saved_before_reload");
    result = CheckCleanPart(model);
    if (result != PRO_TK_NO_ERROR) return result;
    BridgeSetStage(reload_type == PRO_MDL_ASSEMBLY ? "find_saved_assembly_in_session_models" :
        "find_saved_part_in_session_models");
    if (!FindSavedTarget(reload_name, reload_type, saved_path)) return PRO_TK_E_NOT_FOUND;
    if (GetTickCount() - reload_started >= RELOAD_WAIT_MS || CurrentUnixMilliseconds() >= reload_deadline) {
        BridgeSetStage("reload_deadline_expired_before_erase");
        return PRO_TK_E_BUSY;
    }
    BridgeSetStage("erase_saved_model_before_reload");
    result = ProMdlErase(model);
    if (result != PRO_TK_NO_ERROR) return result;
    reload_erase_requested = 1;
    return DEFER_RELOAD;
}

static void ProcessQueue(void)
{
    ProPath pattern, request_path, claimed_path, reply_path;
    wchar_t file_name[40];
    WIN32_FIND_DATAW entry;
    HANDLE search;
    FILE *stream;
    char request[REQUEST_SIZE + 1];
    size_t count;
    ProError result;
    if (reload_reply[0]) {
        ReplyReset();
        ReplyAdd("{\"ok\":true");
        PartReply(reload_name);
        result = ContinueReload();
        if (result == DEFER_RELOAD) return;
        WriteResponse(reload_reply, result);
        reload_reply[0] = L'\0';
        reload_model = NULL;
        return;
    }
    if (!JoinPath(pattern, queue_path, L"*.req")) return;
    search = FindFirstFileW(pattern, &entry);
    if (search == INVALID_HANDLE_VALUE) return;
    do {
        if ((entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !ValidRequestName(entry.cFileName)) continue;
        if (!JoinPath(request_path, queue_path, entry.cFileName)) continue;
        wcscpy_s(file_name, sizeof(file_name) / sizeof(file_name[0]), entry.cFileName);
        wcscpy_s(file_name + 32, 8, L".run");
        if (!JoinPath(claimed_path, queue_path, file_name)) continue;
        wcscpy_s(file_name + 32, 8, L".res");
        if (!JoinPath(reply_path, queue_path, file_name)) continue;
        if (!MoveFileExW(request_path, claimed_path, 0)) continue;
        BridgeSetStage("read_claimed_request");
        ReplyReset();
        ReplyAdd("{\"ok\":true");
        count = 0;
        if (_wfopen_s(&stream, claimed_path, L"rb") == 0) {
            count = fread(request, 1, REQUEST_SIZE, stream);
            fclose(stream);
        }
        request[count] = '\0';
        result = count > 0 && count < REQUEST_SIZE && strlen(request) == count
            ? ProcessSessionRequest(request) : PRO_TK_BAD_INPUTS;
        DeleteFileW(claimed_path);
        if (result == DEFER_RELOAD) wcscpy_s(reload_reply, PRO_PATH_SIZE, reply_path);
        else WriteResponse(reply_path, result);
        break;
    } while (FindNextFileW(search, &entry));
    FindClose(search);
}

static VOID CALLBACK PollQueue(HWND window, UINT message, UINT_PTR id, DWORD elapsed)
{
    HWND active;
    wchar_t window_class[20];
    (void)window;
    (void)message;
    (void)id;
    (void)elapsed;
    if (busy) return;
    active = GetActiveWindow();
    if (active && GetClassNameW(active, window_class, 20) && !wcscmp(window_class, L"#32770")) return;
    busy = 1;
    if (BridgeDeliveryRestoreWindow()) {
        busy = 0;
        return;
    }
    if (repaint_window != PRO_VALUE_UNUSED) {
        int current;
        ProMdl active_model, window_model;
        if (ProWindowCurrentGet(&current) == PRO_TK_NO_ERROR && current == repaint_window &&
            ProMdlCurrentGet(&active_model) == PRO_TK_NO_ERROR && active_model == repaint_model &&
            ProWindowMdlGet(current, &window_model) == PRO_TK_NO_ERROR && window_model == active_model &&
            ProWindowRefresh(current) == PRO_TK_NO_ERROR) ProWindowDeviceFlush(NULL);
        repaint_window = PRO_VALUE_UNUSED;
        repaint_model = NULL;
    }
    ProcessQueue();
    busy = 0;
}

int BridgeInitialize(int argc, char **argv, char *version, char *build, wchar_t error[80])
{
    DWORD size;
    BYTE epoch_bytes[16];
    HCRYPTPROV provider = 0;
    ProError result;
    int index;
    int creo_wchar_size;
    (void)argc;
    (void)argv;
    (void)version;
    (void)build;
    if (ProWcharSizeVerify((int)sizeof(wchar_t), &creo_wchar_size) != PRO_TK_NO_ERROR) {
        wcscpy_s(error, 80, L"Creo and the MCP bridge disagree on wchar_t size.");
        return PRO_TK_GENERAL_ERROR;
    }
    size = GetEnvironmentVariableW(L"CREO2_BRIDGE_SESSION", session_path, PRO_PATH_SIZE);
    if (size == 0 || size >= PRO_PATH_SIZE || !JoinPath(queue_path, session_path, L"queue") ||
        !JoinPath(model_path, session_path, L"models") || !JoinPath(ready_path, session_path, L"ready.json")) {
        wcscpy_s(error, 80, L"Start Creo using the Creo 2.0 MCP launcher.");
        return PRO_TK_BAD_INPUTS;
    }
    size = GetEnvironmentVariableW(L"CREO2_BRIDGE_TEMPLATE", template_path, PRO_PATH_SIZE);
    if (size == 0 || size >= PRO_PATH_SIZE || GetFileAttributesW(template_path) == INVALID_FILE_ATTRIBUTES) {
        wcscpy_s(error, 80, L"Creo 2.0 metric part template is missing.");
        return PRO_TK_E_NOT_FOUND;
    }
    size = GetEnvironmentVariableW(L"CREO2_BRIDGE_SHEET_TEMPLATE", sheet_template_path, PRO_PATH_SIZE);
    if (size == 0 || size >= PRO_PATH_SIZE || GetFileAttributesW(sheet_template_path) == INVALID_FILE_ATTRIBUTES)
        sheet_template_path[0] = L'\0';
    size = GetEnvironmentVariableW(L"CREO2_BRIDGE_ASM_TEMPLATE", assembly_template_path, PRO_PATH_SIZE);
    if (size == 0 || size >= PRO_PATH_SIZE || GetFileAttributesW(assembly_template_path) == INVALID_FILE_ATTRIBUTES)
        assembly_template_path[0] = L'\0';
    wire_locale = _create_locale(LC_NUMERIC, "C");
    if (!wire_locale) return PRO_TK_GENERAL_ERROR;
    if (!CryptAcquireContextW(&provider, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT | CRYPT_SILENT) ||
        !CryptGenRandom(provider, (DWORD)sizeof(epoch_bytes), epoch_bytes)) {
        if (provider) CryptReleaseContext(provider, 0);
        _free_locale(wire_locale);
        wire_locale = NULL;
        wcscpy_s(error, 80, L"Cannot initialize a fresh Creo MCP session identifier.");
        return PRO_TK_GENERAL_ERROR;
    }
    CryptReleaseContext(provider, 0);
    for (index = 0; index < (int)sizeof(epoch_bytes); ++index)
        sprintf_s(session_epoch + index * 2, 3, "%02x", (unsigned)epoch_bytes[index]);
    result = ProNotificationSet(PRO_MDL_ERASE_POST_ALL, (ProFunction)PartErased);
    if (result == PRO_TK_NO_ERROR) {
        result = ProNotificationSet(PRO_MDL_RENAME_POST, (ProFunction)PartRenamed);
        if (result != PRO_TK_NO_ERROR) ProNotificationUnset(PRO_MDL_ERASE_POST_ALL);
    }
    if (result != PRO_TK_NO_ERROR) {
        _free_locale(wire_locale);
        wire_locale = NULL;
        wcscpy_s(error, 80, L"Cannot monitor Creo model erases and renames.");
        return result;
    }
    timer_id = SetTimer(NULL, 0, 220, PollQueue);
    ReplyReset();
    ReplyAdd("{\"pid\":%lu,\"protocol\":%d,\"bridge_version\":\"%s\",\"epoch\":\"%s\"}\n",
             (unsigned long)GetCurrentProcessId(), BRIDGE_PROTOCOL, BRIDGE_VERSION, session_epoch);
    if (!timer_id || !WriteAtomic(ready_path)) {
        if (timer_id) KillTimer(NULL, timer_id);
        timer_id = 0;
        ProNotificationUnset(PRO_MDL_RENAME_POST);
        ProNotificationUnset(PRO_MDL_ERASE_POST_ALL);
        _free_locale(wire_locale);
        wire_locale = NULL;
        wcscpy_s(error, 80, L"Cannot open the Creo 2.0 MCP session folder.");
        return PRO_TK_GENERAL_ERROR;
    }
    return PRO_TK_NO_ERROR;
}

void BridgeTerminate(void)
{
    if (timer_id) KillTimer(NULL, timer_id);
    BridgeClearPairFocus();
    ProNotificationUnset(PRO_MDL_RENAME_POST);
    ProNotificationUnset(PRO_MDL_ERASE_POST_ALL);
    while (managed_parts != NULL) {
        ManagedPart *entry = managed_parts;
        managed_parts = entry->next;
        free(entry);
    }
    if (ready_path[0]) DeleteFileW(ready_path);
    if (wire_locale) _free_locale(wire_locale);
}
