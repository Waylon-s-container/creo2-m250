#include <float.h>
#include <math.h>
#include <string.h>
#include <ProAsmcomppath.h>
#include <ProAssembly.h>
#include <ProContour.h>
#include <ProCurve.h>
#include <ProEdge.h>
#include <ProFeature.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProSolid.h>
#include <ProSurface.h>
#include <ProView.h>
#include <ProWindows.h>
#include "view_focus.h"

#define LOGICAL_WIDTH 1000.0
#define LOGICAL_HEIGHT 843.75

typedef struct FocusTarget {
    Pro3dPnt bounds[2];
    ProSurface surface;
    int points;
    int items;
} FocusTarget;

static BridgeFocusResult last_focus = {"none", 0.0, PRO_VALUE_UNUSED, PRO_TK_NO_ERROR, PRO_TK_NO_ERROR, 0};

const BridgeFocusResult *BridgeLastFocus(void)
{
    return &last_focus;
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
    double limit = automatic ? 4.0 : 10.0;
    double scale, horizontal, vertical;
    if (!_finite(width) || !_finite(height) || width < 0 || height < 0 || span < 1e-9) return 0;
    horizontal = (rect[0][0] + rect[1][0]) * 0.5;
    vertical = (rect[0][1] + rect[1][1]) * 0.5;
    if (horizontal < 0 || horizontal > LOGICAL_WIDTH || vertical < 0 || vertical > LOGICAL_HEIGHT) return 0;
    scale = (automatic ? 0.50 : 0.72) / span;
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
    status = ProFeatureGeomitemVisit(&feature, type == PRO_FEAT_CURVE ? PRO_CURVE : PRO_SURFACE,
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

ProError BridgeFocusView(ProMdl model, const char *mode, int feature_id)
{
    ProMatrix placement = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    ProMatrix view, panzoom;
    Pro3dPnt bounds[2], rect[2];
    ProError status, paint, target_status = PRO_TK_NO_ERROR;
    int automatic, feature, refresh, activate, window, current = PRO_VALUE_UNUSED;
    memset(&last_focus, 0, sizeof(last_focus));
    last_focus.applied = "none";
    last_focus.window_id = PRO_VALUE_UNUSED;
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
    paint = ProWindowRepaint(window);
    if (paint == PRO_TK_NO_ERROR) paint = ProWindowCurrentGet(&current);
    if (paint == PRO_TK_NO_ERROR && current != window) paint = PRO_TK_BAD_CONTEXT;
    if (paint == PRO_TK_NO_ERROR) paint = ProWindowDeviceFlush(NULL);
    if (status == PRO_TK_NO_ERROR) status = paint;
    if (paint == PRO_TK_NO_ERROR && ProWindowCurrentMatrixGet(panzoom) == PRO_TK_NO_ERROR &&
        _finite(panzoom[0][0]) && panzoom[0][0] > 0.0)
        last_focus.zoom = panzoom[0][0];
    if (activate) {
        last_focus.activation_requested = 1;
        last_focus.activation_code = ProWindowActivate(window);
        if (status == PRO_TK_NO_ERROR) status = last_focus.activation_code;
    }
    return status;
}
