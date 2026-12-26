#include <float.h>
#include <io.h>
#include <math.h>
#include <string.h>
#include <wchar.h>
#include <ProAsmcomppath.h>
#include <ProAssembly.h>
#include <ProContour.h>
#include <ProCurve.h>
#include <ProEdge.h>
#include <ProFeature.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProGraphic.h>
#include <ProPattern.h>
#include <ProSelection.h>
#include <ProSolid.h>
#include <ProSurface.h>
#include <ProUtil.h>
#include <ProView.h>
#include <ProWindows.h>
#include "view_focus.h"

#define LOGICAL_WIDTH 1000.0
#define LOGICAL_HEIGHT 843.75
#define MANUAL_FRAME_FRACTION 0.72
#define MANUAL_MAX_ZOOM 10.0

typedef struct FocusTarget {
    Pro3dPnt bounds[2];
    ProSurface surface;
    int points;
    int items;
} FocusTarget;

typedef struct PairTarget {
    ProSelection selection;
    Pro3dPnt bounds[2];
    ProMatrix placement;
} PairTarget;

static BridgeFocusResult last_focus = {"none", 0.0, PRO_VALUE_UNUSED, PRO_TK_NO_ERROR, PRO_TK_NO_ERROR, 0, 0, 0};
static ProSelection highlighted[2];
static ProMdl highlighted_model;
static int highlighted_window = PRO_VALUE_UNUSED;

const BridgeFocusResult *BridgeLastFocus(void)
{
    return &last_focus;
}

static void ResetFocus(void)
{
    memset(&last_focus, 0, sizeof(last_focus));
    last_focus.applied = "none";
    last_focus.window_id = PRO_VALUE_UNUSED;
}

void BridgeClearPairFocus(void)
{
    ProMdl owner = NULL;
    int index, current = PRO_VALUE_UNUSED, visible;
    if (!highlighted_model) return;
    visible = ProWindowMdlGet(highlighted_window, &owner) == PRO_TK_NO_ERROR && owner == highlighted_model &&
              ProWindowCurrentGet(&current) == PRO_TK_NO_ERROR && current != PRO_VALUE_UNUSED &&
              (current == highlighted_window || ProWindowCurrentSet(highlighted_window) == PRO_TK_NO_ERROR);
    for (index = 0; index < 2; ++index) {
        if (!highlighted[index]) continue;
        if (visible && ProSelectionVerify(highlighted[index]) == PRO_TK_NO_ERROR)
            ProSelectionUnhighlight(highlighted[index]);
        ProSelectionFree(&highlighted[index]);
        highlighted[index] = NULL;
    }
    if (visible) {
        ProWindowRefresh(highlighted_window);
        ProWindowDeviceFlush(NULL);
        if (current != highlighted_window) ProWindowCurrentSet(current);
    }
    highlighted_window = PRO_VALUE_UNUSED;
    highlighted_model = NULL;
    last_focus.highlighted = 0;
}

static ProError AddPoint(FocusTarget *target, const double *point)
{
    int axis;
    for (axis = 0; axis < 3; ++axis) {
        if (!_finite(point[axis])) return PRO_TK_GENERAL_ERROR;
        if (!target->points || point[axis] < target->bounds[0][axis]) target->bounds[0][axis] = point[axis];
        if (!target->points || point[axis] > target->bounds[1][axis]) target->bounds[1][axis] = point[axis];
    }
    ++target->points;
    return PRO_TK_NO_ERROR;
}

static void TransformPoint(const double *point, const ProMatrix transform, Pro3dPnt result)
{
    int axis;
    for (axis = 0; axis < 3; ++axis)
        result[axis] = point[0] * transform[0][axis] + point[1] * transform[1][axis] +
                       point[2] * transform[2][axis] + transform[3][axis];
}

static ProError ProjectTarget(const Pro3dPnt bounds[2], const ProMatrix placement,
                              const ProMatrix view, Pro3dPnt rect[2])
{
    FocusTarget projection = {0};
    Pro3dPnt corner, model, screen;
    int index, axis;
    for (index = 0; index < 8; ++index) {
        for (axis = 0; axis < 3; ++axis) corner[axis] = bounds[(index >> axis) & 1][axis];
        TransformPoint(corner, placement, model);
        TransformPoint(model, view, screen);
        if (AddPoint(&projection, screen) != PRO_TK_NO_ERROR) return PRO_TK_GENERAL_ERROR;
    }
    memcpy(rect, projection.bounds, sizeof(projection.bounds));
    if ((rect[1][0] - rect[0][0] < 1e-9 * LOGICAL_WIDTH && rect[1][1] - rect[0][1] < 1e-9 * LOGICAL_HEIGHT) ||
        rect[0][0] + rect[1][0] < 0 || rect[0][0] + rect[1][0] > 2.0 * LOGICAL_WIDTH ||
        rect[0][1] + rect[1][1] < 0 || rect[0][1] + rect[1][1] > 2.0 * LOGICAL_HEIGHT) return PRO_TK_INVALID_MATRIX;
    return PRO_TK_NO_ERROR;
}

static int BuildPanZoom(const Pro3dPnt rect[2], int automatic, ProMatrix matrix)
{
    double width = (rect[1][0] - rect[0][0]) / LOGICAL_WIDTH;
    double height = (rect[1][1] - rect[0][1]) / LOGICAL_HEIGHT;
    double span = width > height ? width : height;
    double limit = automatic ? 4.0 : MANUAL_MAX_ZOOM;
    double scale, horizontal, vertical;
    if (!_finite(width) || !_finite(height) || width < 0 || height < 0 || span < 1e-9) return 0;
    horizontal = (rect[0][0] + rect[1][0]) * 0.5;
    vertical = (rect[0][1] + rect[1][1]) * 0.5;
    if (horizontal < 0 || horizontal > LOGICAL_WIDTH || vertical < 0 || vertical > LOGICAL_HEIGHT) return 0;
    scale = (automatic ? 0.50 : MANUAL_FRAME_FRACTION) / span;
    if (scale < 1.10) return 0;
    if (scale > limit) scale = limit;
    memset(matrix, 0, sizeof(ProMatrix));
    matrix[0][0] = matrix[1][1] = matrix[2][2] = scale;
    matrix[3][0] = LOGICAL_WIDTH * 0.5 - horizontal * scale;
    matrix[3][1] = LOGICAL_HEIGHT * 0.5 - vertical * scale;
    matrix[3][3] = 1.0;
    return 1;
}

static ProError VisitContour(ProContour contour, ProError status, ProAppData data)
{
    FocusTarget *target = (FocusTarget *)data;
    ProContourTraversal traversal;
    Pro3dPnt bounds[2];
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProContourTraversalGet(contour, &traversal);
    if (status != PRO_TK_NO_ERROR || traversal != PRO_CONTOUR_TRAV_EXTERNAL) return status;
    status = ProContourBoundbox3dCompute(target->surface, contour, bounds);
    if (status == PRO_TK_NO_ERROR) status = AddPoint(target, bounds[0]);
    if (status == PRO_TK_NO_ERROR) status = AddPoint(target, bounds[1]);
    return status;
}

static ProError VisitGeometry(ProGeomitem *item, ProError status, ProAppData data)
{
    FocusTarget *target = (FocusTarget *)data;
    ProCurve curve = NULL;
    ProEdge edge = NULL;
    Pro3dPnt point;
    int index;
    if (status != PRO_TK_NO_ERROR) return status;
    if (++target->items > 512) return PRO_TK_MAX_LIMIT_REACHED;
    if (item->type == PRO_SURFACE) {
        status = ProGeomitemToSurface(item, &target->surface);
        if (status != PRO_TK_NO_ERROR) return status;
        return ProSurfaceContourVisit(target->surface, VisitContour, NULL, target);
    }
    if (item->type == PRO_CURVE) status = ProGeomitemToCurve(item, &curve);
    else if (item->type == PRO_EDGE) status = ProGeomitemToEdge(item, &edge);
    else return PRO_TK_BAD_INPUTS;
    if (status != PRO_TK_NO_ERROR) return status;
    for (index = 0; index <= 16; ++index) {
        double parameter = index / 16.0;
        status = curve ? ProCurveXyzdataEval(curve, parameter, point, NULL, NULL) :
                         ProEdgeXyzdataEval(edge, parameter, point, NULL, NULL, NULL);
        if (status != PRO_TK_NO_ERROR) return status;
        status = AddPoint(target, point);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    return PRO_TK_NO_ERROR;
}

static ProError ComponentTarget(ProSolid assembly, int feature_id, Pro3dPnt bounds[2], ProMatrix placement)
{
    ProBoolean exploded;
    ProAsmcomppath path;
    ProMdl component = NULL;
    ProError status = ProAssemblyIsExploded((ProAssembly)assembly, &exploded);
    if (status != PRO_TK_NO_ERROR) return status;
    if (exploded) return PRO_TK_BAD_CONTEXT;
    status = ProAsmcomppathInit(assembly, &feature_id, 1, &path);
    if (status == PRO_TK_NO_ERROR) status = ProAsmcomppathMdlGet(&path, &component);
    if (status == PRO_TK_NO_ERROR) status = ProAsmcomppathTrfGet(&path, PRO_B_TRUE, placement);
    if (status == PRO_TK_NO_ERROR) status = ProSolidOutlineGet((ProSolid)component, bounds);
    return status;
}

static ProError VisitPatternHole(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeatStatus state;
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProFeatureStatusGet(feature, &state);
    if (status != PRO_TK_NO_ERROR || state != PRO_FEAT_ACTIVE) return status;
    return ProFeatureGeomitemVisit(feature, PRO_SURFACE, VisitGeometry, NULL, data);
}

static ProError PatternTarget(ProFeature *header, FocusTarget *target)
{
    ProPattern pattern;
    ProFeature seed;
    ProFeattype type;
    ProError status = ProFeaturePatternGet(header, PRO_FEAT_PATTERN, &pattern);
    if (status == PRO_TK_NO_ERROR) status = ProPatternLeaderGet(&pattern, &seed);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProFeatureTypeGet(&seed, &type);
    if (status != PRO_TK_NO_ERROR || type != PRO_FEAT_HOLE) return PRO_TK_E_NOT_FOUND;
    status = VisitPatternHole(&seed, PRO_TK_NO_ERROR, target);
    if (status != PRO_TK_NO_ERROR) return status;
    return ProPatternMemberVisit(&pattern, VisitPatternHole, NULL, target);
}

static ProError FeatureTarget(ProSolid solid, int feature_id, Pro3dPnt bounds[2], ProMatrix placement)
{
    FocusTarget target = {0};
    ProFeature feature;
    ProFeatStatus state = PRO_FEAT_INVALID;
    ProFeattype type;
    ProError status = ProFeatureInit(solid, feature_id, &feature);
    if (status == PRO_TK_NO_ERROR) status = ProFeatureStatusGet(&feature, &state);
    if (status != PRO_TK_NO_ERROR) return status;
    if (state != PRO_FEAT_ACTIVE) return PRO_TK_BAD_CONTEXT;
    status = ProFeatureTypeGet(&feature, &type);
    if (status != PRO_TK_NO_ERROR) return status;
    if (type == PRO_FEAT_COMPONENT) return ComponentTarget(solid, feature_id, bounds, placement);
    if (type == PRO_FEAT_PATTERN_HEAD) status = PatternTarget(&feature, &target);
    else status = ProFeatureGeomitemVisit(&feature, type == PRO_FEAT_CURVE ? PRO_CURVE : PRO_SURFACE,
                                          VisitGeometry, NULL, &target);
    if (type != PRO_FEAT_CURVE && (status == PRO_TK_E_NOT_FOUND || (status == PRO_TK_NO_ERROR && !target.points))) {
        target.points = 0;
        status = ProFeatureGeomitemVisit(&feature, PRO_EDGE, VisitGeometry, NULL, &target);
    }
    if (status != PRO_TK_NO_ERROR) return status;
    if (!target.points) return PRO_TK_E_NOT_FOUND;
    memcpy(bounds, target.bounds, sizeof(target.bounds));
    return PRO_TK_NO_ERROR;
}

static ProError FocusWindow(ProMdl model, int *window, int *activate)
{
    int current;
    ProMdl active = NULL;
    ProError status = ProMdlWindowGet(model, window);
    if (status == PRO_TK_E_NOT_FOUND) {
        status = ProMdlDisplay(model);
        if (status == PRO_TK_NO_ERROR) status = ProMdlWindowGet(model, window);
    }
    if (status != PRO_TK_NO_ERROR) return status;
    *activate = ProMdlCurrentGet(&active) != PRO_TK_NO_ERROR || active != model;
    if (ProWindowCurrentGet(&current) != PRO_TK_NO_ERROR || current != *window) {
        *activate = 1;
        return ProWindowCurrentSet(*window);
    }
    return PRO_TK_NO_ERROR;
}

static ProError PaintWindow(int window)
{
    int current = PRO_VALUE_UNUSED;
    ProMatrix panzoom;
    ProError paint = ProWindowRepaint(window);
    if (paint == PRO_TK_NO_ERROR) paint = ProWindowCurrentGet(&current);
    if (paint == PRO_TK_NO_ERROR && current != window) paint = PRO_TK_BAD_CONTEXT;
    if (paint == PRO_TK_NO_ERROR) paint = ProWindowDeviceFlush(NULL);
    if (paint == PRO_TK_NO_ERROR && ProWindowCurrentMatrixGet(panzoom) == PRO_TK_NO_ERROR &&
        _finite(panzoom[0][0]) && panzoom[0][0] > 0.0)
        last_focus.zoom = panzoom[0][0];
    return paint;
}

static ProError ActivateWindow(int window, int activate, ProError status)
{
    if (activate) {
        last_focus.activation_requested = 1;
        last_focus.activation_code = ProWindowActivate(window);
        if (status == PRO_TK_NO_ERROR) status = last_focus.activation_code;
    }
    return status;
}

ProError BridgeFocusView(ProMdl model, const char *mode, int feature_id)
{
    ProMatrix placement = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    ProMatrix view, panzoom;
    Pro3dPnt bounds[2], rect[2];
    ProError status, paint, target_status = PRO_TK_NO_ERROR;
    int automatic, feature, refresh, activate, window;
    ResetFocus();
    if (!model || !mode) return PRO_TK_BAD_INPUTS;
    automatic = !strcmp(mode, "auto");
    feature = !strcmp(mode, "feature");
    refresh = !strcmp(mode, "refresh");
    if ((!automatic && !feature && !refresh && strcmp(mode, "fit")) ||
        (feature && feature_id <= 0) || (!automatic && !feature && feature_id > 0)) return PRO_TK_BAD_INPUTS;
    if (feature_id > 0) {
        target_status = FeatureTarget((ProSolid)model, feature_id, bounds, placement);
        if (feature && target_status != PRO_TK_NO_ERROR) return target_status;
    }
    BridgeClearPairFocus();
    status = FocusWindow(model, &window, &activate);
    if (status != PRO_TK_NO_ERROR) return status;
    last_focus.window_id = window;
    if (refresh) last_focus.applied = "refresh";
    else {
        status = ProWindowRefit(window);
        if (status == PRO_TK_NO_ERROR) last_focus.applied = "fit";
    }
    if (status == PRO_TK_NO_ERROR && feature_id > 0) {
        if (target_status == PRO_TK_NO_ERROR) target_status = ProViewMatrixGet(model, NULL, view);
        if (target_status == PRO_TK_NO_ERROR) target_status = ProjectTarget(bounds, placement, view, rect);
        if (target_status == PRO_TK_NO_ERROR && BuildPanZoom(rect, automatic, panzoom)) {
            target_status = ProWindowPanZoomMatrixSet(window, panzoom);
            if (target_status == PRO_TK_NO_ERROR) last_focus.applied = "feature";
        }
        last_focus.fallback_code = target_status;
        if (!automatic) status = target_status;
    }
    paint = PaintWindow(window);
    if (status == PRO_TK_NO_ERROR) status = paint;
    return ActivateWindow(window, activate, status);
}

static ProError PairComponent(ProAssembly assembly, const BridgeComponentPath *path, PairTarget *target)
{
    ProMdl component;
    ProModelitem item;
    ProAsmcomppath native;
    ProError status = BridgeAssemblyResolvePath(assembly, path, &native, &component);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("resolve_pair_focus_target");
    status = ProAsmcomppathTrfGet(&native, PRO_B_TRUE, target->placement);
    if (status == PRO_TK_NO_ERROR) status = ProSolidOutlineGet((ProSolid)component, target->bounds);
    if (status == PRO_TK_NO_ERROR) status = ProMdlToModelitem(component, &item);
    if (status == PRO_TK_NO_ERROR) status = ProSelectionAlloc(&native, &item, &target->selection);
    return status;
}

static ProError ProjectPair(const PairTarget targets[2], const Pro3dPnt *points, const ProMatrix view,
                            FocusTarget *projection)
{
    const double minimum_margin = MANUAL_FRAME_FRACTION / (2.0 * MANUAL_MAX_ZOOM);
    double margin = 0.2;
    int index;
    ProError status;
    Pro3dPnt rect[2];
    for (index = 0; index < 2; ++index) {
        status = ProjectTarget(targets[index].bounds, targets[index].placement, view, rect);
        if (status != PRO_TK_NO_ERROR) return status;
        if (points) {
            double width = (rect[1][0] - rect[0][0]) / LOGICAL_WIDTH;
            double height = (rect[1][1] - rect[0][1]) / LOGICAL_HEIGHT;
            double context = 0.65 * (width > height ? width : height);
            if (context < margin) margin = context;
            TransformPoint(points[index], view, rect[0]);
            status = AddPoint(projection, rect[0]);
        } else {
            status = AddPoint(projection, rect[0]);
            if (status == PRO_TK_NO_ERROR) status = AddPoint(projection, rect[1]);
        }
        if (status != PRO_TK_NO_ERROR) return status;
    }
    if (points) {
        if (margin < minimum_margin) margin = minimum_margin;
        projection->bounds[0][0] -= LOGICAL_WIDTH * margin;
        projection->bounds[0][1] -= LOGICAL_HEIGHT * margin;
        projection->bounds[1][0] += LOGICAL_WIDTH * margin;
        projection->bounds[1][1] += LOGICAL_HEIGHT * margin;
    }
    return PRO_TK_NO_ERROR;
}

static void MarkNearestPoints(ProMdl model, int window, const Pro3dPnt *points, const ProMatrix view)
{
    ProMdl owner;
    Pro3dPnt ends[2];
    ProDrawMode previous_mode, unused;
    ProLinestyle previous_style;
    ProColor marker, previous_color;
    ProError color_status, style_status;
    int current;
    double scale = _hypot(_hypot(view[0][0], view[1][0]), view[2][0]) * last_focus.zoom;
    if (!_finite(scale) || scale < 1e-9 || ProWindowCurrentGet(&current) != PRO_TK_NO_ERROR ||
        current != window || ProWindowMdlGet(window, &owner) != PRO_TK_NO_ERROR || owner != model) return;
    if (ProGraphicsModeSet(PRO_DRAW_SET_MODE, &previous_mode) != PRO_TK_NO_ERROR) return;
    marker.method = PRO_COLOR_METHOD_RGB;
    marker.value.map.red = 1.0;
    marker.value.map.green = 0.65;
    marker.value.map.blue = 0.0;
    color_status = ProGraphicsColorModify(&marker, &previous_color);
    if (color_status == PRO_TK_NO_ERROR || color_status == PRO_TK_NO_CHANGE) {
        style_status = ProLinestyleSet(PRO_LINESTYLE_SOLID, &previous_style);
        memcpy(ends, points, sizeof(ends));
        if (memcmp(ends[0], ends[1], sizeof(Pro3dPnt))) {
            ProGraphicsPenPosition(ends[0]);
            ProGraphicsLineDraw(ends[1]);
            ProGraphicsCircleDraw(ends[1], 6.0 / scale);
        }
        ProGraphicsCircleDraw(ends[0], 6.0 / scale);
        if (style_status == PRO_TK_NO_ERROR) ProLinestyleSet(previous_style, NULL);
        if (color_status == PRO_TK_NO_ERROR) ProGraphicsColorModify(&previous_color, NULL);
    }
    ProGraphicsModeSet(previous_mode, &unused);
    ProWindowDeviceFlush(NULL);
}

static ProError HighlightPair(ProMdl model, int window, PairTarget targets[2])
{
    int index;
    ProError status;
    BridgeSetStage("highlight_pair_instances");
    highlighted_model = model;
    highlighted_window = window;
    for (index = 0; index < 2; ++index) {
        status = ProSelectionHighlight(targets[index].selection, index ? PRO_COLOR_WARNING : PRO_COLOR_ERROR);
        if (status != PRO_TK_NO_ERROR) return status;
        highlighted[index] = targets[index].selection;
        targets[index].selection = NULL;
    }
    last_focus.highlighted = 1;
    status = ProWindowRefresh(window);
    if (status == PRO_TK_NO_ERROR) status = ProWindowDeviceFlush(NULL);
    return status;
}

static ProError PositionPair(ProMdl model, int window, PairTarget targets[2], const Pro3dPnt *points)
{
    ProMatrix view, panzoom;
    FocusTarget projection = {0};
    ProError status;
    BridgeSetStage("frame_pair_in_assembly_view");
    status = ProWindowRefit(window);
    if (status != PRO_TK_NO_ERROR) return status;
    last_focus.applied = "fit";
    status = ProViewMatrixGet(model, NULL, view);
    if (status == PRO_TK_NO_ERROR) status = ProjectPair(targets, points, view, &projection);
    if (status == PRO_TK_NO_ERROR && BuildPanZoom(projection.bounds, 0, panzoom)) {
        status = ProWindowPanZoomMatrixSet(window, panzoom);
        if (status == PRO_TK_NO_ERROR) last_focus.applied = points ? "nearest" : "pair";
    }
    if (status == PRO_TK_NO_ERROR) status = PaintWindow(window);
    if (status == PRO_TK_NO_ERROR) status = HighlightPair(model, window, targets);
    if (status == PRO_TK_NO_ERROR && points) MarkNearestPoints(model, window, points, view);
    return status;
}

ProError BridgeFocusPair(ProAssembly assembly, const BridgeComponentPath *first, const BridgeComponentPath *second,
                         const Pro3dPnt *points, const wchar_t *jpeg_path)
{
    ProMdl model = (ProMdl)assembly;
    PairTarget targets[2] = {0};
    ProError status;
    ProBoolean state;
    ProPath image;
    ProMatrix prior_zoom;
    int prior_window = PRO_VALUE_UNUSED;
    int index, window = PRO_VALUE_UNUSED, activate = 0;
    ResetFocus();
    BridgeSetStage("validate_pair_focus");
    if (!assembly || !first || !second || first->length < 1 || second->length < 1 ||
        first->length > PRO_MAX_ASSEM_LEVEL || second->length > PRO_MAX_ASSEM_LEVEL ||
        (first->length == second->length && !memcmp(first->ids, second->ids, (size_t)first->length * sizeof(int))))
        return PRO_TK_BAD_INPUTS;
    if (jpeg_path) {
        size_t length = wcslen(jpeg_path);
        if (length < 5 || length >= PRO_PATH_SIZE || _wcsicmp(jpeg_path + length - 4, L".jpg"))
            return PRO_TK_BAD_INPUTS;
        if (_waccess(jpeg_path, 0) == 0) return PRO_TK_E_FOUND;
        wcscpy_s(image, PRO_PATH_SIZE, jpeg_path);
    }
    status = ProAssemblyIsExploded(assembly, &state);
    if (status != PRO_TK_NO_ERROR) return status;
    if (state) return PRO_TK_BAD_CONTEXT;
    status = ProAssemblyDynPosGet(assembly, &state);
    if (status != PRO_TK_NO_ERROR) return status;
    if (state) return PRO_TK_BAD_CONTEXT;
    status = PairComponent(assembly, first, &targets[0]);
    if (status == PRO_TK_NO_ERROR) status = PairComponent(assembly, second, &targets[1]);
    if (status == PRO_TK_NO_ERROR) {
        BridgeSetStage("select_pair_focus_window");
        BridgeClearPairFocus();
        ProWindowCurrentGet(&prior_window);
        status = FocusWindow(model, &window, &activate);
    }
    if (status == PRO_TK_NO_ERROR) {
        int restore = ProWindowCurrentMatrixGet(prior_zoom) == PRO_TK_NO_ERROR;
        last_focus.window_id = window;
        status = PositionPair(model, window, targets, points);
        if (status == PRO_TK_NO_ERROR && jpeg_path) {
            BridgeSetStage("export_pair_view_jpeg");
            status = ProRasterFileWrite(window, PRORASTERDEPTH_24, 10.0, 8.4375, PRORASTERDPI_100,
                                        PRORASTERTYPE_JPEG, image);
            if (status == PRO_TK_NO_ERROR && _waccess(image, 0)) status = PRO_TK_E_NOT_FOUND;
            if (status == PRO_TK_NO_ERROR) last_focus.captured = 1;
        }
        if (status == PRO_TK_NO_ERROR && activate) {
            BridgeSetStage("activate_pair_focus_window");
            status = ActivateWindow(window, activate, status);
        }
        if (status != PRO_TK_NO_ERROR) {
            BridgeClearPairFocus();
            if (restore && ProWindowPanZoomMatrixSet(window, prior_zoom) == PRO_TK_NO_ERROR) PaintWindow(window);
            if (prior_window != PRO_VALUE_UNUSED && prior_window != window) ProWindowCurrentSet(prior_window);
        }
    }
    for (index = 0; index < 2; ++index)
        if (targets[index].selection) ProSelectionFree(&targets[index].selection);
    return status;
}
