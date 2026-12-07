#include "bridge.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <ProArray.h>
#include <ProContour.h>
#include <ProDimension.h>
#include <ProEdge.h>
#include <ProElement.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProHole.h>
#include <ProModelitem.h>
#include <ProReference.h>
#include <ProSelection.h>
#include <ProSolid.h>
#include <ProSurface.h>

#define PLATE_EDGE_TOLERANCE 1.0e-7
#define HOLE_POSITION_TOLERANCE 1.0e-6
#define HOLE_PI 3.14159265358979323846

static const ProElemId hole_distance_ids[] = {PRO_E_HLE_DIM_DIST1, PRO_E_HLE_DIM_DIST2};

typedef struct {
    ProSolid solid;
    ProSurface surface;
    ProGeomitem surface_item;
    ProPoint3d center;
    ProUvParam uv;
    ProEdge lower_edges[2];
    ProGeomitem origin_planes[2];
    double lower[2];
    double upper[2];
} PlateHolePlacement;

typedef struct {
    ProPoint3d origin;
    int found;
} HoleCylinder;

typedef struct {
    PlateHolePlacement *placement;
    double radius;
    int collect_offset_edges;
    int outer;
} HoleBoundary;

typedef struct {
    ProGeomitem item;
    ProPoint3d pick;
    int use_pick;
    double distance;
} HoleOffsetReference;

typedef struct {
    ProGeomitem face;
    ProPoint3d center;
    ProUvParam uv;
    HoleOffsetReference offsets[2];
} HoleReferences;

typedef struct {
    ProSolid solid;
    ProSurface surface;
    ProPlanedata plane;
    ProVector outward;
    HoleReferences references;
    double center_uv[2];
    double anchor_uv[2];
    int reference_priority[2];
    double radius;
    int outer;
} FaceHolePlacement;

typedef struct {
    const FaceHolePlacement *placement;
    double depth;
    double axis_uv[2];
    double floor_area;
    int has_cylinder;
    int has_inward_wall;
} FaceHoleGeometry;

static ProError FindTopFace(ProGeomitem *item, ProError status, ProAppData data)
{
    PlateHolePlacement *placement = (PlateHolePlacement *)data;
    ProSurface surface;
    ProSrftype surface_type;
    ProUvParam parameter_origin = {0.0, 0.0};
    ProPoint3d surface_origin;
    ProVector normal;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProGeomitemToSurface(item, &surface);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSurfaceTypeGet(surface, &surface_type);
    if (status != PRO_TK_NO_ERROR || surface_type != PRO_SRF_PLANE) return status;
    status = ProSurfaceXyzdataEval(surface, parameter_origin, surface_origin,
                                   NULL, NULL, normal);
    if (status != PRO_TK_NO_ERROR) return status;
    if (normal[2] < 1.0 - PLATE_EDGE_TOLERANCE) return PRO_TK_NO_ERROR;
    if (placement->surface == NULL || surface_origin[2] > placement->center[2]) {
        placement->surface = surface;
        placement->surface_item = *item;
        placement->center[2] = surface_origin[2];
    }
    return PRO_TK_NO_ERROR;
}

static ProError FindBoundaryEdges(ProEdge edge, ProError status, ProAppData data)
{
    HoleBoundary *boundary = (HoleBoundary *)data;
    PlateHolePlacement *placement = boundary->placement;
    ProEnttype edge_type;
    ProPoint3d start;
    ProPoint3d end;
    ProPoint3d closest;
    double parameter, distance;
    int axis;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProEdgeParamEval(edge, placement->center, &parameter);
    if (status != PRO_TK_NO_ERROR) return status;
    if (parameter < 0.0) parameter = 0.0;
    if (parameter > 1.0) parameter = 1.0;
    status = ProEdgeXyzdataEval(edge, parameter, closest, NULL, NULL, NULL);
    if (status != PRO_TK_NO_ERROR) return status;
    distance = _hypot(closest[0] - placement->center[0], closest[1] - placement->center[1]);
    if (distance <= boundary->radius + PLATE_EDGE_TOLERANCE) return PRO_TK_OUT_OF_RANGE;
    if (!boundary->collect_offset_edges || !boundary->outer) return PRO_TK_NO_ERROR;

    status = ProEdgeTypeGet(edge, &edge_type);
    if (status != PRO_TK_NO_ERROR || edge_type != PRO_ENT_LINE) return status;
    status = ProEdgeXyzdataEval(edge, 0.0, start, NULL, NULL, NULL);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProEdgeXyzdataEval(edge, 1.0, end, NULL, NULL, NULL);
    if (status != PRO_TK_NO_ERROR) return status;

    for (axis = 0; axis < 2; ++axis) {
        if (fabs(end[axis] - start[axis]) > PLATE_EDGE_TOLERANCE) continue;
        if (start[axis] < placement->lower[axis]) {
            placement->lower[axis] = start[axis];
            placement->lower_edges[axis] = edge;
        }
        if (start[axis] > placement->upper[axis]) placement->upper[axis] = start[axis];
    }
    return PRO_TK_NO_ERROR;
}

static ProError CheckHoleContour(ProContour contour, ProError status, ProAppData data)
{
    HoleBoundary *boundary = (HoleBoundary *)data;
    ProContourTraversal traversal;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProContourTraversalGet(contour, &traversal);
    if (status != PRO_TK_NO_ERROR || traversal == PRO_CONTOUR_TRAV_NONE) return status;
    boundary->outer = traversal == PRO_CONTOUR_TRAV_EXTERNAL;
    return ProContourEdgeVisit(boundary->placement->surface, contour, FindBoundaryEdges, NULL, data);
}

static ProError LocatePlateHole(PlateHolePlacement *placement, int extrude_id, double radius, int datum_xy)
{
    HoleBoundary boundary = {0};
    ProFeature extrusion;
    ProUvStatus uv_status;
    ProError status;
    int axis;

    BridgeSetStage("find extrusion top face");
    status = ProFeatureInit(placement->solid, extrude_id, &extrusion);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProFeatureGeomitemVisit(&extrusion, PRO_SURFACE, FindTopFace, NULL, placement);
    if (status != PRO_TK_NO_ERROR) return status;
    if (placement->surface == NULL) return PRO_TK_E_NOT_FOUND;

    BridgeSetStage("check that the hole fits within the plate");
    boundary.placement = placement;
    boundary.radius = radius;
    boundary.collect_offset_edges = !datum_xy;
    status = ProSurfaceParamEval(placement->solid, placement->surface, placement->center, placement->uv);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSurfaceUvpntVerify(placement->solid, placement->surface, placement->uv, &uv_status);
    if (status != PRO_TK_NO_ERROR) return status;
    if (uv_status != PRO_UV_INSIDE) return PRO_TK_OUT_OF_RANGE;
    status = ProSurfaceContourVisit(placement->surface, CheckHoleContour, NULL, &boundary);
    if (status != PRO_TK_NO_ERROR || datum_xy) return status;
    for (axis = 0; axis < 2; ++axis) {
        if (placement->lower_edges[axis] == NULL || placement->upper[axis] <= placement->lower[axis]) {
            return PRO_TK_INVALID_ITEM;
        }
        if (placement->center[axis] - radius <= placement->lower[axis] ||
            placement->center[axis] + radius >= placement->upper[axis]) {
            return PRO_TK_OUT_OF_RANGE;
        }
    }
    return PRO_TK_NO_ERROR;
}

static ProError FindOriginPlane(ProGeomitem *item, ProError status, ProAppData data)
{
    PlateHolePlacement *placement = (PlateHolePlacement *)data;
    ProGeomitemdata *geometry = NULL;
    ProPlanedata plane;
    double distance;
    int axis;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProGeomitemdataGet(item, &geometry);
    if (status == PRO_TK_NO_ERROR && geometry != NULL &&
        geometry->data.p_surface_data != NULL && geometry->data.p_surface_data->type == PRO_SRF_PLANE) {
        plane = geometry->data.p_surface_data->srf_shape.plane;
        distance = plane.origin[0] * plane.e3[0] + plane.origin[1] * plane.e3[1] +
                   plane.origin[2] * plane.e3[2];
        if (fabs(distance) <= PLATE_EDGE_TOLERANCE) {
            for (axis = 0; axis < 2; ++axis) {
                if (fabs(plane.e3[axis]) > 1.0 - PLATE_EDGE_TOLERANCE &&
                    placement->origin_planes[axis].owner == NULL) {
                    placement->origin_planes[axis] = *item;
                }
            }
        }
    }
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return status;
}

static ProError FindOriginDatum(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeattype type;
    ProFeatStatus feature_status;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProFeatureTypeGet(feature, &type);
    if (status != PRO_TK_NO_ERROR || type != PRO_FEAT_DATUM) return status;
    status = ProFeatureStatusGet(feature, &feature_status);
    if (status != PRO_TK_NO_ERROR || feature_status != PRO_FEAT_ACTIVE) return status;
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, FindOriginPlane, NULL, data);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static ProError FindHoleCylinder(ProGeomitem *item, ProError status, ProAppData data)
{
    HoleCylinder *cylinder = (HoleCylinder *)data;
    ProGeomitemdata *geometry = NULL;

    if (status != PRO_TK_NO_ERROR || cylinder->found) return status;
    status = ProGeomitemdataGet(item, &geometry);
    if (status == PRO_TK_NO_ERROR && geometry != NULL &&
        geometry->data.p_surface_data != NULL && geometry->data.p_surface_data->type == PRO_SRF_CYL &&
        fabs(geometry->data.p_surface_data->srf_shape.cylinder.e3[2]) > 1.0 - PLATE_EDGE_TOLERANCE) {
        cylinder->origin[0] = geometry->data.p_surface_data->srf_shape.cylinder.origin[0];
        cylinder->origin[1] = geometry->data.p_surface_data->srf_shape.cylinder.origin[1];
        cylinder->found = 1;
    }
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return status;
}

static ProError AttachHoleElement(ProElement parent, ProElement child, ProError status)
{
    if (status == PRO_TK_NO_ERROR) status = ProElemtreeElementAdd(parent, NULL, child);
    if (status != PRO_TK_NO_ERROR) ProElementFree(&child);
    return status;
}

static ProError AddHoleCompound(ProElement parent, ProElemId id, ProElement *child)
{
    ProError status = ProElementAlloc(id, child);
    if (status != PRO_TK_NO_ERROR) return status;
    return AttachHoleElement(parent, *child, PRO_TK_NO_ERROR);
}

static ProError AddHoleInteger(ProElement parent, ProElemId id, int value)
{
    ProElement child;
    ProError status = ProElementAlloc(id, &child);
    if (status != PRO_TK_NO_ERROR) return status;
    return AttachHoleElement(parent, child, ProElementIntegerSet(child, value));
}

static ProError AddHoleDouble(ProElement parent, ProElemId id, double value, int precise)
{
    ProElement child;
    ProError status = ProElementAlloc(id, &child);
    if (status != PRO_TK_NO_ERROR) return status;
    if (precise) status = ProElementDecimalsSet(child, 8);
    if (status == PRO_TK_NO_ERROR) status = ProElementDoubleSet(child, value);
    return AttachHoleElement(parent, child, status);
}

static ProError AddHoleReference(ProElement parent, ProElemId id, ProReference reference)
{
    ProElement child;
    ProError status = ProElementAlloc(id, &child);
    if (status != PRO_TK_NO_ERROR) return status;
    return AttachHoleElement(parent, child, ProElementReferenceSet(child, reference));
}

#define HOLE_TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)

static int HoleCoordinatesMatch(double actual, double requested)
{
    return fabs(actual - requested) <= HOLE_POSITION_TOLERANCE;
}

static ProError ReadHoleCylinder(ProFeature *feature, HoleCylinder *cylinder)
{
    ProError status;
    cylinder->found = 0;
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, FindHoleCylinder, NULL, cylinder);
    if (status != PRO_TK_NO_ERROR) return status;
    return cylinder->found ? PRO_TK_NO_ERROR : PRO_TK_E_NOT_FOUND;
}

static ProError HoleDimensionAt(ProFeature *feature, const ProElemId *ids, int count, ProDimension *dimension)
{
    ProElempath path = NULL;
    ProElempathItem items[4];
    ProError status;
    int index, id;

    if (count < 1 || count > 4) return PRO_TK_BAD_INPUTS;
    for (index = 0; index < count; ++index) {
        items[index].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
        items[index].path_item.elem_id = ids[index];
    }
    HOLE_TRY(ProElempathAlloc(&path));
    HOLE_TRY(ProElempathDataSet(path, items, count));
    HOLE_TRY(ProFeatureElemDimensionIdGet(feature, path, &id));
    HOLE_TRY(ProModelitemInit(feature->owner, id, PRO_DIMENSION, dimension));

cleanup:
    if (path != NULL) ProElempathFree(&path);
    return status;
}

static ProError HoleOffsetDimension(ProFeature *feature, int axis, ProDimension *dimension)
{
    ProElemId path[2];
    if (axis < 0 || axis > 1) return PRO_TK_BAD_INPUTS;
    path[0] = PRO_E_HLE_PLACEMENT;
    path[1] = hole_distance_ids[axis];
    return HoleDimensionAt(feature, path, 2, dimension);
}

static ProError LabelHoleDimension(ProDimension *dimension, const wchar_t *prefix, int feature_id)
{
    ProBoolean driving;
    ProName symbol;
    ProError status;

    HOLE_TRY(ProDimensionIsDriving(dimension, &driving));
    if (driving != PRO_B_TRUE || swprintf_s(symbol, PRO_NAME_SIZE, L"%ls_%d", prefix, feature_id) < 0)
        return PRO_TK_GENERAL_ERROR;
    status = ProDimensionSymbolSet(dimension, symbol);
    if (status == PRO_TK_NO_CHANGE) return PRO_TK_NO_ERROR;

cleanup:
    return status;
}

static ProError NameDatumOffsets(ProFeature *feature, const double *center)
{
    ProDimension dimension;
    ProError status = PRO_TK_NO_ERROR;
    int axis;

    BridgeSetStage("label the native datum hole offsets");
    for (axis = 0; axis < 2; ++axis) {
        if (center[axis] == 0.0) continue;
        HOLE_TRY(HoleOffsetDimension(feature, axis, &dimension));
        HOLE_TRY(LabelHoleDimension(&dimension, axis == 0 ? L"HOLE_OFFSET_X" : L"HOLE_OFFSET_Y", feature->id));
    }
    return PRO_TK_NO_ERROR;

cleanup:
    return status;
}

static ProError CorrectHoleOffsets(ProSolid solid, ProFeature *feature,
                                    const double *actual, const double *requested)
{
    ProDimension dimensions[2];
    double edits[2] = {0.0, 0.0};
    double value;
    ProBoolean negative;
    ProError status;
    int axis, flipped;

    BridgeSetStage("resolve native hole offset directions and magnitudes");
    for (axis = 0; axis < 2; ++axis) {
        if (HoleCoordinatesMatch(actual[axis], requested[axis])) continue;
        if (actual[axis] == 0.0 || requested[axis] == 0.0) return PRO_TK_GENERAL_ERROR;
        HOLE_TRY(HoleOffsetDimension(feature, axis, &dimensions[axis]));
        HOLE_TRY(ProDimensionValueGet(&dimensions[axis], &value));
        HOLE_TRY(ProDimensionIsRegenednegative(&dimensions[axis], &negative));
        if (value == 0.0 || !HoleCoordinatesMatch(fabs(value), fabs(actual[axis]))) return PRO_TK_GENERAL_ERROR;
        flipped = negative == PRO_B_TRUE || value < 0.0;
        if ((actual[axis] < 0.0) != (requested[axis] < 0.0)) flipped = !flipped;
        edits[axis] = flipped ? -fabs(requested[axis]) : fabs(requested[axis]);
    }

    BridgeSetStage("set corrected native hole offsets");
    for (axis = 0; axis < 2; ++axis) {
        if (edits[axis] != 0.0) HOLE_TRY(ProDimensionValueSet(&dimensions[axis], edits[axis]));
    }
    BridgeSetStage("regenerate corrected native hole");
    HOLE_TRY(ProSolidRegenerate(solid, PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL));

cleanup:
    return status;
}

static ProError CreateStraightHole(ProSelection model, ProReference face_reference, ProReference *offset_reference,
                                   const double *distances, double diameter_mm, double depth_mm, int precise,
                                   ProFeature *created)
{
    const ProElemId reference_ids[] = {PRO_E_HLE_DIM_REF1, PRO_E_HLE_DIM_REF2};
    const ProElemId align_ids[] = {PRO_E_HLE_PLC_ALIGN_OPT1, PRO_E_HLE_PLC_ALIGN_OPT2};
    ProElement tree = NULL;
    ProElement hole;
    ProElement depth;
    ProElement depth_to;
    ProElement depth_from;
    ProElement position;
    ProFeatureCreateOptions *options = NULL;
    ProErrorlist errors = {0};
    ProError status;
    char detail[128];
    int axis;

    BridgeSetStage("build native straight hole definition");
    HOLE_TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    HOLE_TRY(AddHoleInteger(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_HOLE));
    HOLE_TRY(AddHoleInteger(tree, PRO_E_FEATURE_FORM, PRO_HLE_TYPE_STRAIGHT));
    HOLE_TRY(AddHoleCompound(tree, PRO_E_HLE_COM, &hole));
    HOLE_TRY(AddHoleInteger(hole, PRO_E_HLE_TYPE_NEW, PRO_HLE_NEW_TYPE_STRAIGHT));
    HOLE_TRY(AddHoleInteger(hole, PRO_E_HLE_MAKE_LIGHTWT, PRO_HLE_REGULAR));
    HOLE_TRY(AddHoleDouble(hole, PRO_E_DIAMETER, diameter_mm, precise));
    HOLE_TRY(AddHoleCompound(hole, PRO_E_HOLE_STD_DEPTH, &depth));
    HOLE_TRY(AddHoleCompound(depth, PRO_E_HOLE_DEPTH_TO, &depth_to));
    HOLE_TRY(AddHoleInteger(depth_to, PRO_E_HOLE_DEPTH_TO_TYPE,
                           depth_mm > 0.0 ? PRO_HLE_STRGHT_BLIND_DEPTH : PRO_HLE_STRGHT_THRU_ALL_DEPTH));
    if (depth_mm > 0.0) HOLE_TRY(AddHoleDouble(depth_to, PRO_E_EXT_DEPTH_TO_VALUE, depth_mm, precise));
    HOLE_TRY(AddHoleCompound(depth, PRO_E_HOLE_DEPTH_FROM, &depth_from));
    HOLE_TRY(AddHoleInteger(depth_from, PRO_E_HOLE_DEPTH_FROM_TYPE, PRO_HLE_STRGHT_NONE_DEPTH));

    BridgeSetStage("build hole placement definition");
    HOLE_TRY(AddHoleCompound(tree, PRO_E_HLE_PLACEMENT, &position));
    HOLE_TRY(AddHoleReference(position, PRO_E_HLE_PRIM_REF, face_reference));
    HOLE_TRY(AddHoleInteger(position, PRO_E_HLE_PL_TYPE, PRO_HLE_PL_TYPE_LIN));
    for (axis = 0; axis < 2; ++axis) {
        HOLE_TRY(AddHoleReference(position, reference_ids[axis], offset_reference[axis]));
        if (distances[axis] == 0.0) {
            HOLE_TRY(AddHoleInteger(position, align_ids[axis], PRO_HLE_PLC_ALIGN));
        } else {
            HOLE_TRY(AddHoleDouble(position, hole_distance_ids[axis], fabs(distances[axis]), precise));
        }
    }

    BridgeSetStage("create native straight hole");
    HOLE_TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    status = ProFeatureWithoptionsCreate(model, tree, options, PRO_REGEN_NO_FLAGS, created, &errors);
    if (status != PRO_TK_NO_ERROR && errors.error_number > 0 && errors.error_list != NULL) {
        sprintf_s(detail, sizeof(detail), "create native straight hole [element %d, error %d]",
                  errors.error_list[0].err_item_id, errors.error_list[0].error);
        BridgeSetStage(detail);
    }

cleanup:
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (tree != NULL) ProElementFree(&tree);
    return status;
}

static ProError FinishHole(ProSolid solid, ProFeature *created, ProError status, ProFeature *feature)
{
    ProFeatureDeleteOptions delete_options[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProError rollback;

    if (status == PRO_TK_NO_ERROR) *feature = *created;
    else if (created->id > 0) {
        rollback = ProFeatureDelete(solid, &created->id, 1, delete_options, 1);
        if (rollback != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove failed hole feature");
            status = rollback;
        }
    }
    return status;
}

ProError BridgeHoleCreate(ProSolid solid, int extrude_id, double x_mm, double y_mm,
                          double diameter_mm, int datum_xy, ProFeature *feature)
{
    PlateHolePlacement placement = {0};
    HoleCylinder cylinder = {0};
    ProFeature created = {0};
    ProSelection face = NULL;
    ProSelection offset[2] = {NULL, NULL};
    ProReference face_reference = NULL;
    ProReference offset_reference[2] = {NULL, NULL};
    ProSelection model = NULL;
    ProModelitem model_item;
    ProGeomitem offset_item;
    ProPoint3d datum_pick;
    double distances[2];
    ProError status;
    int axis;
    char detail[128];

    BridgeSetStage("validate hole inputs");
    if (solid == NULL || feature == NULL || extrude_id <= 0 || (datum_xy != 0 && datum_xy != 1) ||
        !_finite(x_mm) || !_finite(y_mm) || !_finite(diameter_mm) || diameter_mm <= 0.0) {
        return PRO_TK_BAD_INPUTS;
    }

    placement.solid = solid;
    placement.center[0] = x_mm;
    placement.center[1] = y_mm;
    for (axis = 0; axis < 2; ++axis) {
        placement.lower[axis] = DBL_MAX;
        placement.upper[axis] = -DBL_MAX;
    }
    HOLE_TRY(LocatePlateHole(&placement, extrude_id, diameter_mm * 0.5, datum_xy));

    if (datum_xy) {
        BridgeSetStage("find origin datum planes normal to X and Y");
        HOLE_TRY(ProSolidFeatVisit(solid, FindOriginDatum, NULL, &placement));
        if (placement.origin_planes[0].owner == NULL || placement.origin_planes[1].owner == NULL) {
            return PRO_TK_E_NOT_FOUND;
        }
    }

    BridgeSetStage(datum_xy ? "select top face and origin datum planes" : "select top face and offset edges");
    HOLE_TRY(ProSelectionAlloc(NULL, &placement.surface_item, &face));
    HOLE_TRY(ProSelectionUvParamSet(face, placement.uv));
    HOLE_TRY(ProSelectionPoint3dSet(placement.center, &face));
    HOLE_TRY(ProSelectionToReference(face, &face_reference));
    for (axis = 0; axis < 2; ++axis) {
        if (datum_xy) {
            offset_item = placement.origin_planes[axis];
            distances[axis] = fabs(placement.center[axis]);
        } else {
            HOLE_TRY(ProEdgeToGeomitem(solid, placement.lower_edges[axis], &offset_item));
            distances[axis] = placement.center[axis] - placement.lower[axis];
        }
        HOLE_TRY(ProSelectionAlloc(NULL, &offset_item, &offset[axis]));
        if (datum_xy) {
            datum_pick[0] = placement.center[0];
            datum_pick[1] = placement.center[1];
            datum_pick[2] = placement.center[2];
            datum_pick[axis] = 0.0;
            HOLE_TRY(ProSelectionPoint3dSet(datum_pick, &offset[axis]));
        }
        HOLE_TRY(ProSelectionToReference(offset[axis], &offset_reference[axis]));
    }
    HOLE_TRY(ProMdlToModelitem((ProMdl)solid, &model_item));
    HOLE_TRY(ProSelectionAlloc(NULL, &model_item, &model));

    HOLE_TRY(CreateStraightHole(model, face_reference, offset_reference, distances, diameter_mm, 0.0, 0, &created));

    BridgeSetStage("verify through-hole axis");
    HOLE_TRY(ReadHoleCylinder(&created, &cylinder));
    if (datum_xy &&
        (!HoleCoordinatesMatch(cylinder.origin[0], x_mm) || !HoleCoordinatesMatch(cylinder.origin[1], y_mm)) &&
        HoleCoordinatesMatch(fabs(cylinder.origin[0]), fabs(x_mm)) &&
        HoleCoordinatesMatch(fabs(cylinder.origin[1]), fabs(y_mm))) {
        HOLE_TRY(CorrectHoleOffsets(solid, &created, cylinder.origin, placement.center));
        BridgeSetStage("verify corrected datum hole axis");
        HOLE_TRY(ReadHoleCylinder(&created, &cylinder));
    }
    if (!HoleCoordinatesMatch(cylinder.origin[0], x_mm) || !HoleCoordinatesMatch(cylinder.origin[1], y_mm)) {
        sprintf_s(detail, sizeof(detail), "verify through-hole axis [actual X=%.9g, Y=%.9g]",
                  cylinder.origin[0], cylinder.origin[1]);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    if (datum_xy) HOLE_TRY(NameDatumOffsets(&created, placement.center));

cleanup:
    if (model != NULL) ProSelectionFree(&model);
    if (face_reference != NULL) ProReferenceFree(face_reference);
    if (face != NULL) ProSelectionFree(&face);
    for (axis = 0; axis < 2; ++axis) {
        if (offset_reference[axis] != NULL) ProReferenceFree(offset_reference[axis]);
        if (offset[axis] != NULL) ProSelectionFree(&offset[axis]);
    }
    return FinishHole(solid, &created, status, feature);
}

static double HoleDot(const double *first, const double *second)
{
    return first[0] * second[0] + first[1] * second[1] + first[2] * second[2];
}

static double HoleProjection(const double *point, const double *origin, const double *axis)
{
    ProVector delta;
    int index;
    for (index = 0; index < 3; ++index) delta[index] = point[index] - origin[index];
    return HoleDot(delta, axis);
}

static const double *FaceHoleAxis(const FaceHolePlacement *placement, int axis)
{
    return axis == 0 ? placement->plane.e1 : placement->plane.e2;
}

static void KeepFaceHoleReference(FaceHolePlacement *placement, int axis, ProGeomitem *item, double anchor,
                                  int priority, int use_pick)
{
    HoleOffsetReference *reference = &placement->references.offsets[axis];
    const double *direction = FaceHoleAxis(placement, axis);
    double distance = placement->center_uv[axis] - anchor;
    int index;

    if (fabs(distance) <= PLATE_EDGE_TOLERANCE) {
        if (item->type == PRO_EDGE) return;
        distance = 0.0;
        priority = 1;
    }
    if (priority <= placement->reference_priority[axis]) return;
    placement->reference_priority[axis] = priority;
    placement->anchor_uv[axis] = anchor;
    reference->item = *item;
    reference->distance = distance;
    reference->use_pick = use_pick;
    for (index = 0; index < 3; ++index)
        reference->pick[index] = placement->references.center[index] - distance * direction[index];
}

static ProError FindFaceHoleDatumPlane(ProGeomitem *item, ProError status, ProAppData data)
{
    FaceHolePlacement *placement = (FaceHolePlacement *)data;
    ProGeomitemdata *geometry = NULL;
    ProPlanedata *plane;
    int axis;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProGeomitemdataGet(item, &geometry);
    if (status == PRO_TK_NO_ERROR && geometry != NULL && geometry->data.p_surface_data != NULL &&
        geometry->data.p_surface_data->type == PRO_SRF_PLANE) {
        plane = &geometry->data.p_surface_data->srf_shape.plane;
        for (axis = 0; axis < 2; ++axis) {
            const double *direction = FaceHoleAxis(placement, axis);
            if (fabs(HoleDot(plane->e3, direction)) > 1.0 - PLATE_EDGE_TOLERANCE) {
                double anchor = HoleProjection(plane->origin, placement->plane.origin, direction);
                int priority = fabs(HoleDot(plane->origin, plane->e3)) <= PLATE_EDGE_TOLERANCE ? 4 : 3;
                KeepFaceHoleReference(placement, axis, item, anchor, priority, 1);
            }
        }
    }
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return status;
}

static ProError FindFaceHoleDatum(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeattype type;
    ProFeatStatus active;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProFeatureTypeGet(feature, &type) != PRO_TK_NO_ERROR || type != PRO_FEAT_DATUM ||
        ProFeatureStatusGet(feature, &active) != PRO_TK_NO_ERROR || active != PRO_FEAT_ACTIVE)
        return PRO_TK_NO_ERROR;
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, FindFaceHoleDatumPlane, NULL, data);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static ProError CheckFaceHoleEdge(ProEdge edge, ProError status, ProAppData data)
{
    FaceHolePlacement *placement = (FaceHolePlacement *)data;
    ProGeomitem item;
    ProEnttype type;
    ProPoint3d point;
    ProVector derivatives[2];
    double parameter, distance;
    int axis;

    if (status != PRO_TK_NO_ERROR) return status;
    HOLE_TRY(ProEdgeParamEval(edge, placement->references.center, &parameter));
    parameter = parameter < 0.0 ? 0.0 : (parameter > 1.0 ? 1.0 : parameter);
    HOLE_TRY(ProEdgeXyzdataEval(edge, parameter, point, NULL, NULL, NULL));
    distance = _hypot(HoleProjection(point, placement->references.center, placement->plane.e1),
                      HoleProjection(point, placement->references.center, placement->plane.e2));
    if (distance <= placement->radius + PLATE_EDGE_TOLERANCE) return PRO_TK_OUT_OF_RANGE;
    if (!placement->outer) return PRO_TK_NO_ERROR;
    HOLE_TRY(ProEdgeTypeGet(edge, &type));
    if (type != PRO_ENT_LINE) return PRO_TK_NO_ERROR;
    HOLE_TRY(ProEdgeXyzdataEval(edge, parameter, point, derivatives[0], NULL, NULL));
    for (axis = 0; axis < 2; ++axis) {
        const double *direction = FaceHoleAxis(placement, axis);
        if (fabs(HoleDot(derivatives[0], direction)) <= PLATE_EDGE_TOLERANCE &&
            fabs(HoleDot(derivatives[0], FaceHoleAxis(placement, 1 - axis))) > PLATE_EDGE_TOLERANCE) {
            HOLE_TRY(ProEdgeToGeomitem(placement->solid, edge, &item));
            KeepFaceHoleReference(placement, axis, &item, HoleProjection(point, placement->plane.origin, direction), 2, 0);
        }
    }

cleanup:
    return status;
}

static ProError CheckFaceHoleContour(ProContour contour, ProError status, ProAppData data)
{
    FaceHolePlacement *placement = (FaceHolePlacement *)data;
    ProContourTraversal traversal;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProContourTraversalGet(contour, &traversal);
    if (status != PRO_TK_NO_ERROR || traversal == PRO_CONTOUR_TRAV_NONE) return status;
    placement->outer = traversal == PRO_CONTOUR_TRAV_EXTERNAL;
    return ProContourEdgeVisit(placement->surface, contour, CheckFaceHoleEdge, NULL, data);
}

static ProError MatchHoleSolidFace(ProSurface surface, ProError status, ProAppData data)
{
    int id;
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSurfaceIdGet(surface, &id);
    if (status != PRO_TK_NO_ERROR) return status;
    return id == *(const int *)data ? PRO_TK_E_FOUND : PRO_TK_NO_ERROR;
}

static ProError LocateFaceHole(FaceHolePlacement *placement, int surface_id)
{
    ProGeomitemdata *geometry = NULL;
    HoleReferences *references = &placement->references;
    ProUvStatus uv_status;
    ProError status;
    int index;

    BridgeSetStage("find the planar solid hole face");
    HOLE_TRY(ProSurfaceInit((ProMdl)placement->solid, surface_id, &placement->surface));
    status = ProSolidSurfaceVisit(placement->solid, MatchHoleSolidFace, NULL, &surface_id);
    if (status != PRO_TK_E_FOUND) return status == PRO_TK_NO_ERROR ? PRO_TK_INVALID_TYPE : status;
    HOLE_TRY(ProSurfaceToGeomitem(placement->solid, placement->surface, &references->face));
    HOLE_TRY(ProSurfaceDataGet(placement->surface, &geometry));
    if (geometry == NULL || geometry->data.p_surface_data == NULL ||
        geometry->data.p_surface_data->type != PRO_SRF_PLANE) {
        status = PRO_TK_INVALID_TYPE;
        goto cleanup;
    }
    placement->plane = geometry->data.p_surface_data->srf_shape.plane;
    for (index = 0; index < 3; ++index) {
        references->center[index] = placement->plane.origin[index] +
                                    placement->center_uv[0] * placement->plane.e1[index] +
                                    placement->center_uv[1] * placement->plane.e2[index];
    }

    BridgeSetStage("check that the hole fits inside the target face");
    HOLE_TRY(ProSurfaceParamEval(placement->solid, placement->surface, references->center, references->uv));
    HOLE_TRY(ProSurfaceUvpntVerify(placement->solid, placement->surface, references->uv, &uv_status));
    if (uv_status != PRO_UV_INSIDE) {
        status = PRO_TK_OUT_OF_RANGE;
        goto cleanup;
    }
    HOLE_TRY(ProSurfaceXyzdataEval(placement->surface, references->uv, NULL, NULL, NULL, placement->outward));
    HOLE_TRY(ProSurfaceContourVisit(placement->surface, CheckFaceHoleContour, NULL, placement));
    BridgeSetStage("find linear hole references aligned with face U and V");
    status = ProSolidFeatVisit(placement->solid, FindFaceHoleDatum, NULL, placement);
    if (status == PRO_TK_E_NOT_FOUND) status = PRO_TK_NO_ERROR;
    if (status == PRO_TK_NO_ERROR && (references->offsets[0].item.owner == NULL || references->offsets[1].item.owner == NULL))
        status = PRO_TK_E_NOT_FOUND;

cleanup:
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return status;
}

static ProError VerifyFaceHoleSurface(ProGeomitem *item, ProError status, ProAppData data)
{
    FaceHoleGeometry *measurement = (FaceHoleGeometry *)data;
    const FaceHolePlacement *placement = measurement->placement;
    ProGeomitemdata *geometry = NULL;
    ProSurfacedata *surface_data;
    ProSurface surface;
    ProUvParam parameters;
    ProPoint3d point;
    double depth, area;
    int axis;

    if (status != PRO_TK_NO_ERROR) return status;
    HOLE_TRY(ProGeomitemdataGet(item, &geometry));
    if (geometry == NULL || geometry->data.p_surface_data == NULL) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    surface_data = geometry->data.p_surface_data;
    if (surface_data->type == PRO_SRF_CYL) {
        ProCylinderdata *cylinder = &surface_data->srf_shape.cylinder;
        if (fabs(HoleDot(cylinder->e3, placement->outward)) < 1.0 - PLATE_EDGE_TOLERANCE ||
            !HoleCoordinatesMatch(cylinder->radius, placement->radius)) return ProGeomitemdataFree(&geometry);
        for (axis = 0; axis < 2; ++axis) {
            double coordinate = HoleProjection(cylinder->origin, placement->plane.origin, FaceHoleAxis(placement, axis));
            if (measurement->has_cylinder && !HoleCoordinatesMatch(coordinate, measurement->axis_uv[axis])) {
                status = PRO_TK_GENERAL_ERROR;
                goto cleanup;
            }
            measurement->axis_uv[axis] = coordinate;
        }
        measurement->has_cylinder = 1;
        HOLE_TRY(ProGeomitemToSurface(item, &surface));
        memcpy(parameters, surface_data->uv_min, sizeof(parameters));
        HOLE_TRY(ProSurfaceXyzdataEval(surface, parameters, point, NULL, NULL, NULL));
        depth = HoleProjection(point, placement->references.center, placement->outward);
        if (depth < -HOLE_POSITION_TOLERANCE) measurement->has_inward_wall = 1;
        memcpy(parameters, surface_data->uv_max, sizeof(parameters));
        HOLE_TRY(ProSurfaceXyzdataEval(surface, parameters, point, NULL, NULL, NULL));
        depth = HoleProjection(point, placement->references.center, placement->outward);
        if (depth < -HOLE_POSITION_TOLERANCE) measurement->has_inward_wall = 1;
    } else if (surface_data->type == PRO_SRF_PLANE && measurement->depth > 0.0) {
        ProPlanedata *plane = &surface_data->srf_shape.plane;
        if (fabs(HoleDot(plane->e3, placement->outward)) > 1.0 - PLATE_EDGE_TOLERANCE &&
            HoleCoordinatesMatch(HoleProjection(plane->origin, placement->references.center, placement->outward), -measurement->depth)) {
            HOLE_TRY(ProGeomitemToSurface(item, &surface));
            HOLE_TRY(ProSurfaceAreaEval(surface, &area));
            measurement->floor_area += area;
        }
    }

cleanup:
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return status;
}

static ProError MeasureFaceHole(ProFeature *feature, const FaceHolePlacement *placement,
                               double depth, FaceHoleGeometry *measurement)
{
    ProFeatStatus active;
    ProError status;

    memset(measurement, 0, sizeof(*measurement));
    measurement->placement = placement;
    measurement->depth = depth;
    HOLE_TRY(ProFeatureStatusGet(feature, &active));
    if (active != PRO_FEAT_ACTIVE) return PRO_TK_GENERAL_ERROR;
    HOLE_TRY(ProFeatureGeomitemVisit(feature, PRO_SURFACE, VerifyFaceHoleSurface, NULL, measurement));
    if (!measurement->has_cylinder || !measurement->has_inward_wall) return PRO_TK_E_NOT_FOUND;

cleanup:
    return status;
}

static ProError NameFaceHoleDimensions(ProFeature *feature, const double *distances, double diameter, double depth)
{
    const ProElemId diameter_path[] = {PRO_E_HLE_COM, PRO_E_DIAMETER};
    const ProElemId depth_path[] = {PRO_E_HLE_COM, PRO_E_HOLE_STD_DEPTH, PRO_E_HOLE_DEPTH_TO, PRO_E_EXT_DEPTH_TO_VALUE};
    ProDimension dimension;
    double actual;
    ProError status;
    int axis;

    BridgeSetStage("name native hole diameter");
    HOLE_TRY(HoleDimensionAt(feature, diameter_path, 2, &dimension));
    HOLE_TRY(ProDimensionValueGet(&dimension, &actual));
    if (!HoleCoordinatesMatch(actual, diameter)) return PRO_TK_GENERAL_ERROR;
    HOLE_TRY(LabelHoleDimension(&dimension, L"HOLE_DIAMETER", feature->id));
    if (depth > 0.0) {
        BridgeSetStage("name native blind hole depth");
        HOLE_TRY(HoleDimensionAt(feature, depth_path, 4, &dimension));
        HOLE_TRY(ProDimensionValueGet(&dimension, &actual));
        if (!HoleCoordinatesMatch(actual, depth)) return PRO_TK_GENERAL_ERROR;
        HOLE_TRY(LabelHoleDimension(&dimension, L"HOLE_DEPTH", feature->id));
    }
    BridgeSetStage("name native hole U and V offset dimensions");
    for (axis = 0; axis < 2; ++axis) {
        if (distances[axis] == 0.0) continue;
        HOLE_TRY(HoleOffsetDimension(feature, axis, &dimension));
        HOLE_TRY(ProDimensionValueGet(&dimension, &actual));
        if (!HoleCoordinatesMatch(fabs(actual), fabs(distances[axis]))) return PRO_TK_GENERAL_ERROR;
        HOLE_TRY(LabelHoleDimension(&dimension, axis == 0 ? L"HOLE_OFFSET_U" : L"HOLE_OFFSET_V", feature->id));
    }

cleanup:
    return status;
}

ProError BridgeFaceHoleCreate(ProSolid solid, int surface_id, double center_u_mm, double center_v_mm,
                              double diameter_mm, double depth_mm, ProFeature *feature)
{
    FaceHolePlacement placement = {0};
    FaceHoleGeometry measurement;
    HoleReferences *references = &placement.references;
    ProFeature created = {0};
    ProSelection face = NULL;
    ProSelection offset[2] = {NULL, NULL};
    ProReference face_reference = NULL;
    ProReference offset_reference[2] = {NULL, NULL};
    ProSelection model = NULL;
    ProModelitem model_item;
    double distances[2], actual[2], floor_area;
    ProError status;
    int axis;
    char detail[512];

    BridgeSetStage("validate planar hole inputs");
    if (solid == NULL || feature == NULL || surface_id <= 0 || !_finite(center_u_mm) || !_finite(center_v_mm) ||
        !_finite(diameter_mm) || diameter_mm <= 0.0 || !_finite(depth_mm) || depth_mm < 0.0)
        return PRO_TK_BAD_INPUTS;
    placement.solid = solid;
    placement.radius = diameter_mm * 0.5;
    placement.center_uv[0] = center_u_mm;
    placement.center_uv[1] = center_v_mm;
    HOLE_TRY(LocateFaceHole(&placement, surface_id));

    BridgeSetStage("select planar hole face and linear references");
    HOLE_TRY(ProSelectionAlloc(NULL, &references->face, &face));
    HOLE_TRY(ProSelectionUvParamSet(face, references->uv));
    HOLE_TRY(ProSelectionPoint3dSet(references->center, &face));
    HOLE_TRY(ProSelectionToReference(face, &face_reference));
    for (axis = 0; axis < 2; ++axis) {
        HoleOffsetReference *reference = &references->offsets[axis];
        distances[axis] = reference->distance;
        HOLE_TRY(ProSelectionAlloc(NULL, &reference->item, &offset[axis]));
        if (reference->use_pick) HOLE_TRY(ProSelectionPoint3dSet(reference->pick, &offset[axis]));
        HOLE_TRY(ProSelectionToReference(offset[axis], &offset_reference[axis]));
    }
    HOLE_TRY(ProMdlToModelitem((ProMdl)solid, &model_item));
    HOLE_TRY(ProSelectionAlloc(NULL, &model_item, &model));
    HOLE_TRY(CreateStraightHole(model, face_reference, offset_reference, distances, diameter_mm, depth_mm, 1, &created));

    BridgeSetStage("verify native hole cylinder and inward direction");
    HOLE_TRY(MeasureFaceHole(&created, &placement, depth_mm, &measurement));
    if (!HoleCoordinatesMatch(measurement.axis_uv[0], center_u_mm) ||
        !HoleCoordinatesMatch(measurement.axis_uv[1], center_v_mm)) {
        for (axis = 0; axis < 2; ++axis) actual[axis] = measurement.axis_uv[axis] - placement.anchor_uv[axis];
        status = CorrectHoleOffsets(solid, &created, actual, distances);
        if (status != PRO_TK_NO_ERROR) {
            ProDimension dimension;
            ProError dimension_status[2];
            double dimension_value[2] = {0.0, 0.0};
            for (axis = 0; axis < 2; ++axis) {
                dimension_status[axis] = HoleOffsetDimension(&created, axis, &dimension);
                if (dimension_status[axis] == PRO_TK_NO_ERROR)
                    dimension_status[axis] = ProDimensionValueGet(&dimension, &dimension_value[axis]);
            }
            sprintf_s(detail, sizeof(detail),
                      "correct native hole offsets [U actual %.9g expected %.9g ref type %d id %d anchor %.9g, "
                      "V actual %.9g expected %.9g ref type %d id %d anchor %.9g, dimensions %d:%.9g %d:%.9g]",
                      actual[0], distances[0], references->offsets[0].item.type, references->offsets[0].item.id,
                      placement.anchor_uv[0], actual[1], distances[1], references->offsets[1].item.type,
                      references->offsets[1].item.id, placement.anchor_uv[1], dimension_status[0], dimension_value[0],
                      dimension_status[1], dimension_value[1]);
            BridgeSetStage(detail);
            goto cleanup;
        }
        BridgeSetStage("verify corrected native hole cylinder and inward direction");
        HOLE_TRY(MeasureFaceHole(&created, &placement, depth_mm, &measurement));
    }
    if (!HoleCoordinatesMatch(measurement.axis_uv[0], center_u_mm) ||
        !HoleCoordinatesMatch(measurement.axis_uv[1], center_v_mm)) {
        sprintf_s(detail, sizeof(detail), "verify planar hole center [actual U=%.9g, V=%.9g]",
                  measurement.axis_uv[0], measurement.axis_uv[1]);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    floor_area = HOLE_PI * placement.radius * placement.radius;
    if (depth_mm > 0.0 && fabs(measurement.floor_area - floor_area) > HOLE_POSITION_TOLERANCE * floor_area) {
        BridgeSetStage("verify intact blind-hole floor at the requested depth");
        status = PRO_TK_OUT_OF_RANGE;
        goto cleanup;
    }
    HOLE_TRY(NameFaceHoleDimensions(&created, distances, diameter_mm, depth_mm));

cleanup:
    if (model != NULL) ProSelectionFree(&model);
    if (face_reference != NULL) ProReferenceFree(face_reference);
    if (face != NULL) ProSelectionFree(&face);
    for (axis = 0; axis < 2; ++axis) {
        if (offset_reference[axis] != NULL) ProReferenceFree(offset_reference[axis]);
        if (offset[axis] != NULL) ProSelectionFree(&offset[axis]);
    }
    return FinishHole(solid, &created, status, feature);
}
