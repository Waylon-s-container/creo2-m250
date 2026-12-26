#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <ProAnnotation.h>
#include <ProArray.h>
#include <ProContour.h>
#include <ProDimension.h>
#include <ProDrawing.h>
#include <ProDtlnote.h>
#include <ProEdge.h>
#include <ProGeomitem.h>
#include <ProIntf3Dexport.h>
#include <ProPDF.h>
#include <ProSurface.h>
#include <ProWindows.h>
#include "delivery.h"
#include "view_focus.h"

static int pending_attempts;
static ProName pending_name;
static ProMdlType pending_type;

int BridgeDeliveryRestoreWindow(void)
{
    ProMdl model = NULL, active = NULL;
    if (!pending_attempts) return 0;
    --pending_attempts;
    if (ProMdlCurrentGet(&active) == PRO_TK_NO_ERROR && active) {
        if (pending_attempts == 3) return 1;
        pending_attempts = 0;
        return 0;
    }
    if (ProMdlInit(pending_name, pending_type, &model) == PRO_TK_NO_ERROR && model)
        BridgeFocusView(model, "refresh", 0);
    return 1;
}

static BOOL CALLBACK CheckStartupDialog(HWND window, LPARAM data)
{
    DWORD process = 0;
    wchar_t title[64], window_class[32];
    GetWindowThreadProcessId(window, &process);
    if (process != GetCurrentProcessId() || !IsWindowVisible(window) ||
        !GetClassNameW(window, window_class, _countof(window_class)) || wcscmp(window_class, L"Dialog") ||
        !GetWindowTextW(window, title, _countof(title))) return TRUE;
    if (!_wcsicmp(title, L"Retrieve") || !wcscmp(title, L"\x68c0\x7d22") || !wcscmp(title, L"\x6aa2\x7d22")) {
        *(int *)data = 1;
        return FALSE;
    }
    return TRUE;
}

static int ValidFile(const wchar_t *path)
{
    WIN32_FILE_ATTRIBUTE_DATA info;
    return GetFileAttributesExW(path, GetFileExInfoStandard, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        (info.nFileSizeHigh || info.nFileSizeLow);
}

static ProError OutputPath(const wchar_t *directory, const wchar_t *name, const wchar_t *suffix, ProPath path)
{
    if (_snwprintf_s(path, PRO_PATH_SIZE, _TRUNCATE, L"%ls\\%ls%ls", directory, name, suffix) < 0)
        return PRO_TK_INVALID_NAME;
    return GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND
        ? PRO_TK_NO_ERROR : PRO_TK_E_FOUND;
}

static ProError ActualName(ProPath path)
{
    WIN32_FIND_DATAW item;
    HANDLE search = FindFirstFileW(path, &item);
    wchar_t *file;
    if (search == INVALID_HANDLE_VALUE) return PRO_TK_E_NOT_FOUND;
    FindClose(search);
    file = wcsrchr(path, L'\\');
    if (!file || _wcsicmp(file + 1, item.cFileName) || !ValidFile(path)) return PRO_TK_NOT_VALID;
    wcscpy_s(file + 1, PRO_PATH_SIZE - ((size_t)(file - path) + 1), item.cFileName);
    return PRO_TK_NO_ERROR;
}

static ProError DetectFace(ProSurface face, ProError status, ProAppData data)
{
    (void)face;
    (void)data;
    return status == PRO_TK_NO_ERROR ? PRO_TK_USER_ABORT : status;
}

static ProError DetectQuilt(ProQuilt quilt, ProError status, ProAppData data)
{
    (void)quilt;
    (void)data;
    return status == PRO_TK_NO_ERROR ? PRO_TK_USER_ABORT : status;
}

static ProError CheckPartGeometry(ProSolid solid, int quilts)
{
    ProError status = ProSolidSurfaceVisit(solid, DetectFace, NULL, NULL);
    if (status == PRO_TK_E_NOT_FOUND && quilts)
        status = ProSolidQuiltVisit(solid, DetectQuilt, NULL, NULL);
    if (status == PRO_TK_USER_ABORT) return PRO_TK_NO_ERROR;
    return status == PRO_TK_NO_ERROR ? PRO_TK_E_NOT_FOUND : status;
}

static ProError RequireGeometry(ProMdl model, const char *format)
{
    ProMdlType type;
    BridgeAssemblyBom bom;
    int index;
    int quilts = !strcmp(format, "step") || !strcmp(format, "drawing");
    ProError status = ProMdlTypeGet(model, &type);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("require_exportable_model_geometry");
    if (type == PRO_MDL_PART) return CheckPartGeometry((ProSolid)model, quilts);
    if (type != PRO_MDL_ASSEMBLY) return PRO_TK_INVALID_TYPE;
    status = BridgeAssemblyBomGet((ProAssembly)model, &bom);
    if (status != PRO_TK_NO_ERROR) return status;
    status = PRO_TK_E_NOT_FOUND;
    for (index = 0; index < bom.occurrence_count; ++index) {
        const BridgeBomOccurrence *item = &bom.occurrences[index];
        ProAsmcomppath path;
        ProMdl part;
        if (!item->available || item->model_type != PRO_MDL_PART || item->feature_status != PRO_FEAT_ACTIVE) continue;
        status = BridgeAssemblyResolvePath((ProAssembly)model, &item->path, &path, &part);
        if (status != PRO_TK_NO_ERROR) break;
        status = CheckPartGeometry((ProSolid)part, quilts);
        if (status != PRO_TK_E_NOT_FOUND) break;
    }
    BridgeAssemblyBomFree(&bom);
    BridgeSetStage("require_exportable_model_geometry");
    return status;
}

static ProError ExportBrep(ProMdl model, ProName name, int step)
{
    ProIntf3DExportType format = step ? PRO_INTF_EXPORT_STEP : PRO_INTF_EXPORT_IGES;
    ProOutputAssemblyConfiguration configuration = PRO_OUTPUT_ASSEMBLY_SINGLE_FILE;
    ProOutputBrepRepresentation brep = NULL;
    ProOutputInclusion inclusion = NULL;
    ProOutputLayerOptions layers = NULL;
    ProBoolean supported = PRO_B_FALSE;
    ProError status;

    BridgeSetStage("check_single_file_export_configuration");
    status = ProOutputAssemblyConfigurationIsSupported(format, configuration, &supported);
    if (status == PRO_TK_NO_ERROR && !supported) {
        configuration = PRO_OUTPUT_ASSEMBLY_FLAT_FILE;
        status = ProOutputAssemblyConfigurationIsSupported(format, configuration, &supported);
    }
    if (status != PRO_TK_NO_ERROR) return status;
    if (!supported) return PRO_TK_UNSUPPORTED;
    BridgeSetStage("prepare_brep_export");
    status = ProOutputBrepRepresentationAlloc(&brep);
    if (status == PRO_TK_NO_ERROR)
        status = ProOutputBrepRepresentationFlagsSet(brep, PRO_B_FALSE, step ? PRO_B_FALSE : PRO_B_TRUE,
                                                    step ? PRO_B_TRUE : PRO_B_FALSE, step ? PRO_B_TRUE : PRO_B_FALSE);
    if (status == PRO_TK_NO_ERROR) status = ProOutputBrepRepresentationIsSupported(format, brep, &supported);
    if (status == PRO_TK_NO_ERROR && !supported) status = PRO_TK_UNSUPPORTED;
    if (status == PRO_TK_NO_ERROR) status = ProOutputInclusionAlloc(&inclusion);
    if (status == PRO_TK_NO_ERROR)
        status = ProOutputInclusionFlagsSet(inclusion, PRO_B_FALSE, PRO_B_FALSE, PRO_B_FALSE);
    if (status == PRO_TK_NO_ERROR) status = ProOutputLayerOptionsAlloc(&layers);
    if (status == PRO_TK_NO_ERROR) status = ProOutputLayerOptionsAutoidSet(layers, PRO_B_TRUE);
    if (status == PRO_TK_NO_ERROR) {
        BridgeSetStage(step ? "export_step" : "export_iges");
        status = ProIntf3DFileWrite((ProSolid)model, format, name, configuration, NULL, brep, inclusion, layers);
    }
    if (layers) ProOutputLayerOptionsFree(layers);
    if (inclusion) ProOutputInclusionFree(inclusion);
    if (brep) ProOutputBrepRepresentationFree(brep);
    return status;
}

static ProError ExportStl(ProMdl model, ProName name)
{
    ProFileName output;
    double *settings = NULL;
    int flags = PRO_FACET_CHORD_HEIGHT_DEFAULT | PRO_FACET_ANGLE_CONTROL_DEFAULT | PRO_FACET_STEP_SIZE_OFF;
    ProError status;
    BridgeSetStage("export_binary_stl");
    if (_snwprintf_s(output, PRO_FILE_NAME_SIZE, _TRUNCATE, L"%ls.stl", name) < 0) return PRO_TK_INVALID_NAME;
    status = ProArrayAlloc(3, sizeof(double), 1, (ProArray *)&settings);
    if (status != PRO_TK_NO_ERROR) return status;
    settings[0] = 0.0;
    settings[1] = 0.5;
    settings[2] = 0.0;
    status = ProIntfSliceFileWithOptionsExport(model, output, PRO_SLA_BINARY_FILE, settings, flags, NULL, NULL);
    ProArrayFree((ProArray *)&settings);
    return status;
}

static ProError BackupModel(ProMdl model, const wchar_t *directory, ProPath path)
{
    ProMdldata data;
    ProPath pattern;
    WIN32_FIND_DATAW item;
    HANDLE search;
    ProError status;
    BridgeSetStage("backup_native_model");
    status = ProMdlDataGet(model, &data);
    if (status != PRO_TK_NO_ERROR) return status;
    if (_snwprintf_s(pattern, PRO_PATH_SIZE, _TRUNCATE, L"%ls\\%ls.%ls.*", directory, data.name, data.type) < 0)
        return PRO_TK_INVALID_NAME;
    search = FindFirstFileW(pattern, &item);
    if (search != INVALID_HANDLE_VALUE) {
        FindClose(search);
        return PRO_TK_E_FOUND;
    }
    if (GetLastError() != ERROR_FILE_NOT_FOUND) return PRO_TK_CANT_ACCESS;
    wcscpy_s(data.path, PRO_PATH_SIZE, directory);
    status = ProMdlBackup(model, &data);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("verify_native_backup");
    search = FindFirstFileW(pattern, &item);
    if (search == INVALID_HANDLE_VALUE) return PRO_TK_E_NOT_FOUND;
    FindClose(search);
    if (_snwprintf_s(path, PRO_PATH_SIZE, _TRUNCATE, L"%ls\\%ls", directory, item.cFileName) < 0)
        return PRO_TK_INVALID_NAME;
    return ValidFile(path) ? PRO_TK_NO_ERROR : PRO_TK_CANT_WRITE;
}

typedef struct OverallEdges {
    ProSurface surface;
    Pro3dPnt bounds[2];
    ProEdge edges[3];
    double score[3];
} OverallEdges;

static ProError FindSpan(ProEdge edge, ProError status, ProAppData data)
{
    OverallEdges *spans = (OverallEdges *)data;
    ProEnttype type;
    Pro3dPnt start, end;
    int axis;
    if (status != PRO_TK_NO_ERROR) return status;
    if (ProEdgeTypeGet(edge, &type) != PRO_TK_NO_ERROR || type != PRO_ENT_LINE ||
        ProEdgeXyzdataEval(edge, 0.0, start, NULL, NULL, NULL) != PRO_TK_NO_ERROR ||
        ProEdgeXyzdataEval(edge, 1.0, end, NULL, NULL, NULL) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    for (axis = 0; axis < 3; ++axis) {
        double length = spans->bounds[1][axis] - spans->bounds[0][axis];
        double score = axis == 0 ? start[1] : start[0];
        if (length < 1e-6 || fabs(fabs(end[axis] - start[axis]) - length) > 1e-6 ||
            fabs(end[(axis + 1) % 3] - start[(axis + 1) % 3]) > 1e-6 ||
            fabs(end[(axis + 2) % 3] - start[(axis + 2) % 3]) > 1e-6) continue;
        if (!spans->edges[axis] || score < spans->score[axis]) {
            spans->edges[axis] = edge;
            spans->score[axis] = score;
        }
    }
    return PRO_TK_NO_ERROR;
}

static ProError FindContourSpans(ProContour contour, ProError status, ProAppData data)
{
    if (status != PRO_TK_NO_ERROR) return status;
    return ProContourEdgeVisit(((OverallEdges *)data)->surface, contour, FindSpan, NULL, data);
}

static ProError FindSurfaceSpans(ProSurface surface, ProError status, ProAppData data)
{
    if (status != PRO_TK_NO_ERROR) return status;
    ((OverallEdges *)data)->surface = surface;
    return ProSurfaceContourVisit(surface, FindContourSpans, NULL, data);
}

static ProError DimensionSpan(ProDrawing drawing, ProView view, ProSolid solid, OverallEdges *data, int axis)
{
    ProSelection *selection = NULL;
    ProDimSense *sense = NULL;
    ProGeomitem line;
    ProDimension dimension;
    ProMatrix transform;
    Pro3dPnt outline[2], location = {0};
    int vertical = axis != 0;
    ProError status;
    if (!data->edges[axis]) return PRO_TK_E_NOT_FOUND;
    status = ProDrawingViewTransformGet(drawing, view, PRO_B_TRUE, transform);
    if (status != PRO_TK_NO_ERROR) return status;
    if (fabs(transform[axis][1 - vertical]) > 1e-6 || fabs(transform[axis][2]) > 1e-6) return PRO_TK_INVALID_MATRIX;
    status = ProDrawingViewOutlineGet(drawing, view, outline);
    if (status != PRO_TK_NO_ERROR) return status;
    location[vertical] = (outline[0][vertical] + outline[1][vertical]) * 0.5;
    location[1 - vertical] = outline[0][1 - vertical] - 32.0;
    status = ProEdgeToGeomitem(solid, data->edges[axis], &line);
    if (status == PRO_TK_NO_ERROR) status = ProArrayAlloc(1, sizeof(ProSelection), 1, (ProArray *)&selection);
    if (status != PRO_TK_NO_ERROR) return status;
    selection[0] = NULL;
    status = ProArrayAlloc(1, sizeof(ProDimSense), 1, (ProArray *)&sense);
    if (status == PRO_TK_NO_ERROR) status = ProSelectionAlloc(NULL, &line, selection);
    if (status == PRO_TK_NO_ERROR) status = ProSelectionViewSet(view, selection);
    if (status == PRO_TK_NO_ERROR) {
        memset(sense, 0, sizeof(*sense));
        sense->orient_hint = vertical ? PRO_DIM_ORNT_VERT : PRO_DIM_ORNT_HORIZ;
        status = ProDrawingDimCreate(drawing, selection, sense, location, PRO_B_FALSE, &dimension);
        if (status == PRO_TK_NO_ERROR) {
            status = ProAnnotationShow((ProAnnotation *)&dimension, NULL, view);
            if (status == PRO_TK_NO_CHANGE) status = PRO_TK_NO_ERROR;
        }
    }
    if (*selection) ProSelectionFree(selection);
    ProArrayFree((ProArray *)&selection);
    if (sense) ProArrayFree((ProArray *)&sense);
    return status;
}

static ProError TitleNote(ProDrawing drawing, ProLine value, double height, double bottom)
{
    ProDtlnotetext text = NULL;
    ProDtlnoteline line = NULL;
    ProDtlattach attachment = NULL;
    ProDtlnotedata data = NULL;
    ProDtlnote note;
    ProName font = L"font";
    ProView view = NULL;
    ProVector position = {620.0, 0.0, 0.0};
    ProError status = ProDtlnotedataAlloc((ProMdl)drawing, &data);
    position[1] = bottom;
    if (status == PRO_TK_NO_ERROR) status = ProDrawingOverlayviewGet(drawing, 1, &view);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotetextAlloc(&text);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotetextFontSet(text, font);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotetextHeightSet(text, height);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotetextWidthSet(text, 0.85);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotetextStringSet(text, value);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotelineAlloc(&line);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotelineTextAdd(line, text);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotedataLineAdd(data, line);
    if (status == PRO_TK_NO_ERROR) status = ProDtlattachAlloc(PRO_DTLATTACHTYPE_FREE, view, position, NULL, &attachment);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotedataAttachmentSet(data, attachment);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnotedataDisplayedSet(data, PRO_B_TRUE);
    if (status == PRO_TK_NO_ERROR) status = ProDtlnoteCreate((ProMdl)drawing, NULL, data, &note);
    if (attachment) ProDtlattachFree(attachment);
    if (text) ProDtlnotetextFree(text);
    if (line) ProDtlnotelineFree(line);
    if (data) ProDtlnotedataFree(data);
    return status;
}

static ProError AddAnnotations(ProDrawing drawing, ProMdl model, ProView *views, int allow_dimensions)
{
    ProMdlType type;
    ProLine title, caption;
    ProName name;
    ProError status;
    int axis, dimensions = 0;
    double scale = 0;
    OverallEdges spans = {0};
    BridgeSetStage("annotate_drawing_sheet");
    status = ProMdlTypeGet(model, &type);
    if (status == PRO_TK_NO_ERROR) status = ProMdlNameGet(model, name);
    if (status == PRO_TK_NO_ERROR) status = ProDrawingScaleGet(drawing, (ProSolid)model, 1, &scale);
    if (status != PRO_TK_NO_ERROR) return status;
    if (allow_dimensions && type == PRO_MDL_PART && ProSolidOutlineGet((ProSolid)model, spans.bounds) == PRO_TK_NO_ERROR &&
        ProSolidSurfaceVisit((ProSolid)model, FindSurfaceSpans, NULL, &spans) == PRO_TK_NO_ERROR) {
        for (axis = 0; axis < 3; ++axis) {
            status = DimensionSpan(drawing, views[axis == 2 ? 1 : 0], (ProSolid)model, &spans, axis);
            if (status == PRO_TK_NO_ERROR) ++dimensions;
        }
    }
    ReplyAdd(",\"dimension_count\":%d,\"scale\":%.17g", dimensions, scale);
    wcscpy_s(title, PRO_LINE_SIZE, name);
    _snwprintf_s(caption, PRO_LINE_SIZE, _TRUNCATE, L"%ls   /   A3   /   mm   /   %g : %g",
                 type == PRO_MDL_PART ? L"PART" : L"ASSEMBLY", scale >= 1.0 ? scale : 1.0,
                 scale > 0 && scale < 1.0 ? 1.0 / scale : 1.0);
    status = TitleNote(drawing, title, 12.0, 129.0);
    if (status == PRO_TK_NO_ERROR) status = TitleNote(drawing, caption, 8.5, 105.0);
    if (status != PRO_TK_NO_ERROR) ReplyAdd(",\"title_error\":%d", (int)status);
    return ProDwgSheetRegenerate(drawing, 1);
}

static ProError DrawingViews(ProDrawing drawing, ProMdl model, int *views_found, int allow_dimensions)
{
    ProView *views = NULL;
    int count = 0, index;
    ProError status;
    BridgeSetStage("regenerate_drawing_sheet");
    status = ProDwgSheetRegenerate(drawing, 1);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("verify_drawing_model_views");
    status = ProDrawingViewsCollect(drawing, &views);
    if (status == PRO_TK_NO_ERROR) status = ProArraySizeGet((ProArray)views, &count);
    for (index = 0; index < count && status == PRO_TK_NO_ERROR; ++index) {
        ProSolid owner = NULL;
        if (ProDrawingViewSolidGet(drawing, views[index], &owner) == PRO_TK_NO_ERROR && owner == (ProSolid)model) {
            ProDrawingViewDisplay display;
            if (ProDrawingViewDisplayGet(drawing, views[index], &display) == PRO_TK_NO_ERROR) {
                display.style = PRO_DISPSTYLE_HIDDEN_LINE;
                ProDrawingViewDisplaySet(drawing, views[index], &display);
            }
            ++*views_found;
        }
    }
    if (status == PRO_TK_NO_ERROR && *views_found == 3 && count == 3)
        status = AddAnnotations(drawing, model, views, allow_dimensions);
    if (views) ProArrayFree((ProArray *)&views);
    if (status == PRO_TK_NO_ERROR && *views_found < 3) return PRO_TK_NOT_VALID;
    return status;
}

static ProError ExportPdf(ProDrawing drawing, ProPath path)
{
    ProPDFOptions options = NULL;
    ProError status = ProPDFoptionsAlloc(&options);
    if (status == PRO_TK_NO_ERROR)
        status = ProPDFoptionsIntpropertySet(options, PRO_PDFOPT_PARAM_MODE, PRO_PDF_PARAMS_NONE);
    if (status == PRO_TK_NO_ERROR) status = ProPDFExport((ProMdl)drawing, path, options);
    if (options) ProPDFoptionsFree(options);
    if (status == PRO_TK_NO_ERROR) status = ActualName(path);
    return status;
}

static ProError LoadDrawingTemplate(ProName name)
{
    ProMdl drawing = NULL;
    ProPath path;
    wchar_t *file;
    DWORD length = GetEnvironmentVariableW(L"CREO2_BRIDGE_TEMPLATE", path, PRO_PATH_SIZE);
    BridgeSetStage("load_m250_a3_drawing_template");
    if (!length || length >= PRO_PATH_SIZE) return PRO_TK_INVALID_DIR;
    file = wcsrchr(path, L'\\');
    if (!file) return PRO_TK_INVALID_DIR;
    if (_snwprintf_s(file + 1, PRO_PATH_SIZE - ((size_t)(file - path) + 1), _TRUNCATE, L"%ls.drw", name) < 0)
        return PRO_TK_INVALID_NAME;
    if (!ValidFile(path)) return PRO_TK_E_NOT_FOUND;
    return ProMdlLoad(path, PRO_MDL_DRAWING, PRO_B_FALSE, &drawing);
}

static ProError ExportDrawing(ProMdl model, const wchar_t *directory, ProPath path, ProDrawing *created, int allow_dimensions)
{
    ProName name, template_name = L"a3_drawing";
    ProPath pdf;
    ProMdldata source;
    ProModel reference;
    ProDwgcreateErrs errors = NULL;
    int view_count = 0;
    int window = PRO_VALUE_UNUSED;
    ProError status;

    BridgeSetStage("prepare_a3_drawing");
    status = ProMdlDataGet(model, &source);
    if (status != PRO_TK_NO_ERROR) return status;
    wcscpy_s(reference.name, _countof(reference.name), source.name);
    wcscpy_s(reference.type, _countof(reference.type), source.type);
    if (_snwprintf_s(name, PRO_NAME_SIZE, _TRUNCATE, L"%.18ls_%.10ls", source.name,
                     directory + wcslen(directory) - 10) < 0) return PRO_TK_INVALID_NAME;
    status = OutputPath(directory, name, L".pdf", pdf);
    if (status != PRO_TK_NO_ERROR) return status;
    status = LoadDrawingTemplate(template_name);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("create_a3_drawing_from_template");
    status = ProDrawingFromTmpltCreate(name, template_name, &reference, 0, created, &errors);
    if (errors) ProDwgcreateErrsFree(&errors);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("display_generated_drawing");
    status = ProMdlDisplay((ProMdl)*created);
    if (status == PRO_TK_NO_ERROR) status = ProMdlWindowGet((ProMdl)*created, &window);
    if (status == PRO_TK_NO_ERROR) status = ProWindowCurrentSet(window);
    if (status == PRO_TK_NO_ERROR) status = DrawingViews(*created, model, &view_count, allow_dimensions);
    if (status == PRO_TK_NO_ERROR) status = BackupModel((ProMdl)*created, directory, path);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd(",\"view_count\":%d,\"drawing_name\":", view_count);
    ReplyWideString(name);
    status = ExportPdf(*created, pdf);
    if (status != PRO_TK_NO_ERROR) ReplyAdd(",\"pdf_error\":%d", (int)status);
    else {
        ReplyAdd(",\"pdf_path\":");
        ReplyWideString(pdf);
    }
    return PRO_TK_NO_ERROR;
}

static ProError PrepareDrawing(ProMdl model, const wchar_t *directory, ProPath path, ProDrawing *created)
{
    ProName options[] = {L"create_drawing_dims_only", L"display_coord_sys", L"display_axes", L"display_planes", L"display_points"};
    ProPath values[_countof(options)], yes = L"yes", no = L"no";
    int index, changed[_countof(options)] = {0}, allow_dimensions = 0, blocked = 0;
    ProError status;
    BridgeSetStage("resolve_creo_startup_recovery_dialog_before_drawing");
    EnumWindows(CheckStartupDialog, (LPARAM)&blocked);
    if (blocked) return PRO_TK_E_BUSY;
    for (index = 0; index < (int)_countof(options); ++index) {
        wchar_t *wanted = index ? no : yes;
        ProLine check;
        if (ProConfigoptGet(options[index], values[index]) != PRO_TK_NO_ERROR) continue;
        if (_wcsicmp(values[index], wanted)) {
            if (ProConfigoptSet(options[index], wanted) != PRO_TK_NO_ERROR) continue;
            changed[index] = 1;
        }
        if (!index && ProConfigoptGet(options[index], check) == PRO_TK_NO_ERROR && !_wcsicmp(check, yes))
            allow_dimensions = 1;
    }
    status = ExportDrawing(model, directory, path, created, allow_dimensions);
    for (index = (int)_countof(options) - 1; index >= 0; --index) {
        if (changed[index] && ProConfigoptSet(options[index], values[index]) != PRO_TK_NO_ERROR) {
            BridgeSetStage("restore_drawing_display_options");
            status = PRO_TK_BAD_CONTEXT;
        }
    }
    return status;
}

ProError BridgeDeliver(ProMdl model, const char *format, const wchar_t *directory)
{
    ProPath output, previous, destination;
    ProName name;
    ProDrawing drawing = NULL;
    ProError status, restored;
    ProMdl prior_model = NULL;
    int original_window, created_window;
    const wchar_t *suffix = NULL;
    BridgeSetStage("prepare_export_destination");
    if (!model || !format || !directory || wcslen(directory) < 24 || wcslen(directory) + PRO_FILE_NAME_SIZE >= PRO_PATH_SIZE)
        return PRO_TK_BAD_INPUTS;
    if (!strcmp(format, "step")) suffix = L".stp";
    else if (!strcmp(format, "iges")) suffix = L".igs";
    else if (!strcmp(format, "stl")) suffix = L".stl";
    else if (strcmp(format, "drawing") && strcmp(format, "native")) return PRO_TK_BAD_INPUTS;
    status = ProMdlNameGet(model, name);
    if (status != PRO_TK_NO_ERROR) return status;
    if (suffix) {
        status = OutputPath(directory, name, suffix, output);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    if (strcmp(format, "native")) {
        status = RequireGeometry(model, format);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    status = ProWindowCurrentGet(&original_window);
    if (status == PRO_TK_NO_ERROR && !strcmp(format, "drawing")) {
        if (ProMdlCurrentGet(&prior_model) != PRO_TK_NO_ERROR || !prior_model)
            prior_model = model;
        if (ProMdlNameGet(prior_model, pending_name) != PRO_TK_NO_ERROR ||
            ProMdlTypeGet(prior_model, &pending_type) != PRO_TK_NO_ERROR) prior_model = NULL;
    }
    if (status == PRO_TK_NO_ERROR) status = ProDirectoryCurrentGet(previous);
    wcscpy_s(destination, PRO_PATH_SIZE, directory);
    if (status == PRO_TK_NO_ERROR && suffix) status = ProDirectoryChange(destination);
    if (status != PRO_TK_NO_ERROR) return status;
    if (!strcmp(format, "native")) status = BackupModel(model, directory, output);
    else if (!strcmp(format, "drawing")) status = PrepareDrawing(model, directory, output, &drawing);
    else if (!strcmp(format, "stl")) status = ExportStl(model, name);
    else status = ExportBrep(model, name, !strcmp(format, "step"));
    restored = suffix ? ProDirectoryChange(previous) : PRO_TK_NO_ERROR;
    if (restored != PRO_TK_NO_ERROR) {
        BridgeSetStage("restore_export_working_directory");
        status = restored;
    }
    if (drawing) {
        restored = ProWindowCurrentSet(original_window);
        if (restored == PRO_TK_NO_ERROR && ProMdlWindowGet((ProMdl)drawing, &created_window) == PRO_TK_NO_ERROR &&
            created_window != original_window) restored = ProWindowDelete(created_window);
        if (prior_model) pending_attempts = 4;
        if (restored == PRO_TK_NO_ERROR) restored = ProMdlErase((ProMdl)drawing);
        if (restored != PRO_TK_NO_ERROR) {
            BridgeSetStage("close_generated_drawing");
            status = restored;
        }
    }
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("verify_export_artifact");
    status = ActualName(output);
    if (status != PRO_TK_NO_ERROR) return status;
    ReplyAdd(",\"format\":\"%s\",\"path\":", format);
    ReplyWideString(output);
    return PRO_TK_NO_ERROR;
}
