#include <float.h>
#include <math.h>
#include <stdio.h>
#include <wchar.h>

#include <ProArray.h>
#include <ProAxis.h>
#include <ProDimension.h>
#include <ProDtmAxis.h>
#include <ProDtmPln.h>
#include <ProElement.h>
#include <ProFeatForm.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProGeomitemdata.h>
#include <ProMdl.h>
#include <ProModelitem.h>
#include <ProReference.h>
#include <ProRevolve.h>
#include <ProSection.h>
#include <ProStdSection.h>

#include "bridge.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)

typedef struct {
    ProGeomitem item;
    ProPlanedata geometry;
} DatumPlane;

typedef struct {
    DatumPlane *planes;
    int origin_only;
} PlaneLookup;

typedef struct {
    int id;
    int count;
} GeometryLookup;

typedef struct {
    ProDimension dimension;
    int count;
} AngleLookup;

static ProError AddElement(ProElement parent, ProElemId id, ProElement *child)
{
    ProError status = ProElementAlloc(id, child);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProElemtreeElementAdd(parent, NULL, *child);
    if (status != PRO_TK_NO_ERROR) ProElementFree(child);
    return status;
}

static ProError AddInteger(ProElement parent, ProElemId id, int value)
{
    ProElement child;
    ProError status = AddElement(parent, id, &child);
    return status == PRO_TK_NO_ERROR ? ProElementIntegerSet(child, value) : status;
}

static ProError AddDouble(ProElement parent, ProElemId id, double value)
{
    ProElement child;
    ProError status = AddElement(parent, id, &child);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProElementDecimalsSet(child, 8);
    return status == PRO_TK_NO_ERROR ? ProElementDoubleSet(child, value) : status;
}

static ProError AddReference(ProElement parent, ProElemId id, ProModelitem *item)
{
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProElement child;
    ProError status;

    TRY(ProSelectionAlloc(NULL, item, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    TRY(AddElement(parent, id, &child));
    TRY(ProElementReferenceSet(child, reference));
cleanup:
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}

static ProError VerifyActive(ProFeature *feature)
{
    ProFeatStatus active;
    ProBoolean incomplete;
    unsigned int flags;
    ProError status;

    TRY(ProFeatureStatusGet(feature, &active));
    TRY(ProFeatureIsIncomplete(feature, &incomplete));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    if (active != PRO_FEAT_ACTIVE || incomplete ||
        (flags & (PRO_FEAT_STAT_UNREGENERATED | PRO_FEAT_STAT_FAILED |
                  PRO_FEAT_STAT_CHILD_OF_FAILED | PRO_FEAT_STAT_CHILD_OF_EXT_FAILED))) {
        status = PRO_TK_GENERAL_ERROR;
    }
cleanup:
    return status;
}

static ProError CreateFeature(ProSolid solid, ProElement tree, ProFeature *feature, const char *stage)
{
    static char detail[200];
    ProModelitem item;
    ProSelection selection = NULL;
    ProFeatureCreateOptions *options = NULL;
    ProErrorlist errors = {0};
    ProError status;

    BridgeSetStage(stage);
    TRY(ProMdlToModelitem((ProMdl)solid, &item));
    TRY(ProSelectionAlloc(NULL, &item, &selection));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    status = ProFeatureWithoptionsCreate(selection, tree, options, PRO_REGEN_NO_FLAGS, feature, &errors);
    if (status != PRO_TK_NO_ERROR && errors.error_number > 0 && errors.error_list != NULL) {
        sprintf_s(detail, sizeof(detail), "%s [element %d, error %d]", stage,
                  errors.error_list[0].err_item_id, errors.error_list[0].error);
        BridgeSetStage(detail);
    }
cleanup:
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}

static ProError DeleteCreated(ProSolid solid, ProFeature *feature, ProError status, const char *stage)
{
    ProFeatureDeleteOptions options[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProError rollback;

    if (status == PRO_TK_NO_ERROR || feature->id <= 0) return status;
    rollback = ProFeatureDelete(solid, &feature->id, 1, options, 1);
    if (rollback == PRO_TK_NO_ERROR) return status;
    BridgeSetStage(stage);
    return rollback;
}

static double Dot(const double *first, const double *second)
{
    return first[0] * second[0] + first[1] * second[1] + first[2] * second[2];
}

static ProError FindDatumPlane(ProGeomitem *item, ProError status, ProAppData data)
{
    PlaneLookup *lookup = (PlaneLookup *)data;
    ProGeomitemdata *geometry = NULL;
    ProPlanedata *plane;
    int axis;

    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProGeomitemdataGet(item, &geometry));
    if (geometry == NULL || geometry->data.p_surface_data == NULL ||
        geometry->data.p_surface_data->type != PRO_SRF_PLANE) goto cleanup;
    plane = &geometry->data.p_surface_data->srf_shape.plane;
    if (lookup->origin_only && fabs(Dot(plane->origin, plane->e3)) > 1.0e-6) goto cleanup;
    for (axis = 0; axis < 3; ++axis) {
        if (fabs(plane->e3[axis]) > 1.0 - 1.0e-9 && lookup->planes[axis].item.owner == NULL) {
            lookup->planes[axis].item = *item;
            lookup->planes[axis].geometry = *plane;
        }
    }
cleanup:
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return status;
}

static ProError FindOriginDatum(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeattype type;
    ProFeatStatus active;

    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProFeatureTypeGet(feature, &type));
    TRY(ProFeatureStatusGet(feature, &active));
    if (type != PRO_FEAT_DATUM || active != PRO_FEAT_ACTIVE) return PRO_TK_NO_ERROR;
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, FindDatumPlane, NULL, data);
    if (status == PRO_TK_E_NOT_FOUND) status = PRO_TK_NO_ERROR;
cleanup:
    return status;
}

static ProError CreateOffsetPlane(ProSolid solid, DatumPlane *base, int perpendicular_axis,
                                  double offset, ProFeature *feature, ProGeomitem *item)
{
    ProElement tree = NULL, constraints, constraint;
    DatumPlane planes[3] = {0};
    PlaneLookup lookup;
    double normal_offset, actual;
    ProError status;

    lookup.planes = planes;
    lookup.origin_only = 0;
    normal_offset = (offset - base->geometry.origin[perpendicular_axis]) *
                    base->geometry.e3[perpendicular_axis];
    BridgeSetStage("define the native datum offset for the axis");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(AddInteger(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_DATUM));
    TRY(AddElement(tree, PRO_E_DTMPLN_CONSTRAINTS, &constraints));
    TRY(AddElement(constraints, PRO_E_DTMPLN_CONSTRAINT, &constraint));
    TRY(AddInteger(constraint, PRO_E_DTMPLN_CONSTR_TYPE, PRO_DTMPLN_OFFS));
    TRY(AddReference(constraint, PRO_E_DTMPLN_CONSTR_REF, &base->item));
    TRY(AddDouble(constraint, PRO_E_DTMPLN_CONSTR_REF_OFFSET, normal_offset));
    TRY(CreateFeature(solid, tree, feature, "create the native datum offset for the axis"));

    BridgeSetStage("verify the location of the offset datum plane");
    TRY(VerifyActive(feature));
    TRY(ProFeatureGeomitemVisit(feature, PRO_SURFACE, FindDatumPlane, NULL, &lookup));
    actual = planes[perpendicular_axis].geometry.origin[perpendicular_axis];
    if (planes[perpendicular_axis].item.owner == NULL ||
        fabs(actual - offset) > fabs(offset) * 1.0e-9 + 1.0e-6) {
        static char detail[160];
        sprintf_s(detail, sizeof(detail), "verify offset datum plane [expected %.9g, actual %.9g]", offset, actual);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    *item = planes[perpendicular_axis].item;
cleanup:
    if (tree != NULL) ProElementFree(&tree);
    return status;
}

static ProError AddAxisConstraint(ProElement constraints, ProGeomitem *plane)
{
    ProElement constraint;
    ProError status;

    TRY(AddElement(constraints, PRO_E_DTMAXIS_CONSTRAINT, &constraint));
    TRY(AddInteger(constraint, PRO_E_DTMAXIS_CONSTR_TYPE, PRO_DTMAXIS_CONSTR_TYPE_THRU));
    TRY(AddReference(constraint, PRO_E_DTMAXIS_CONSTR_REF, plane));
cleanup:
    return status;
}

static ProError ReadGeometryId(ProGeomitem *item, ProError status, ProAppData data)
{
    GeometryLookup *lookup = (GeometryLookup *)data;
    if (status != PRO_TK_NO_ERROR) return status;
    lookup->id = item->id;
    ++lookup->count;
    return PRO_TK_NO_ERROR;
}

static ProError ReadAxisLine(ProGeomitem *item, Pro3dPnt first, Pro3dPnt second)
{
    ProGeomitemdata *geometry = NULL;
    ProError status;

    TRY(ProGeomitemdataGet(item, &geometry));
    if (geometry == NULL || geometry->data.p_curve_data == NULL) {
        status = PRO_TK_INVALID_ITEM;
        goto cleanup;
    }
    TRY(ProLinedataGet(geometry->data.p_curve_data, first, second));
cleanup:
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return status;
}

ProError BridgeAxisCreate(ProSolid solid, int direction, double offset_mm, int *feature_id, int *axis_id)
{
    DatumPlane planes[3] = {0};
    PlaneLookup lookup;
    GeometryLookup geometry = {0};
    ProFeature datum = {0}, axis = {0};
    ProGeomitem offset_plane, axis_item;
    ProElement tree = NULL, constraints;
    Pro3dPnt first, second;
    ProFeattype type;
    ProError status;
    int offset_coordinate, fixed_coordinate;
    double tolerance;

    BridgeSetStage("validate datum axis arguments");
    if (solid == NULL || feature_id == NULL || axis_id == NULL ||
        direction < 0 || direction > 2 || !_finite(offset_mm) ||
        (direction == 2 && offset_mm != 0.0)) return PRO_TK_BAD_INPUTS;
    *feature_id = 0;
    *axis_id = 0;
    offset_coordinate = direction == 0 ? 1 : 0;
    fixed_coordinate = direction == 2 ? 1 : 2;
    lookup.planes = planes;
    lookup.origin_only = 1;
    BridgeSetStage("locate the two origin datum planes for the axis");
    TRY(ProSolidFeatVisit(solid, FindOriginDatum, NULL, &lookup));
    if (planes[fixed_coordinate].item.owner == NULL || planes[offset_coordinate].item.owner == NULL)
        return PRO_TK_E_NOT_FOUND;
    offset_plane = planes[offset_coordinate].item;
    if (offset_mm != 0.0) {
        TRY(CreateOffsetPlane(solid, &planes[offset_coordinate], offset_coordinate, offset_mm, &datum, &offset_plane));
    }
    BridgeSetStage("define the axis as the intersection of its two datum planes");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(AddInteger(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_DATUM_AXIS));
    TRY(AddElement(tree, PRO_E_DTMAXIS_CONSTRAINTS, &constraints));
    TRY(AddAxisConstraint(constraints, &planes[fixed_coordinate].item));
    TRY(AddAxisConstraint(constraints, &offset_plane));
    TRY(CreateFeature(solid, tree, &axis, "create the native datum axis"));

    BridgeSetStage("verify the geometry and identifier of the created datum axis");
    TRY(VerifyActive(&axis));
    TRY(ProFeatureTypeGet(&axis, &type));
    TRY(ProFeatureGeomitemVisit(&axis, PRO_AXIS, ReadGeometryId, NULL, &geometry));
    if (type != PRO_FEAT_DATUM_AXIS || geometry.count != 1 || geometry.id <= 0) {
        status = PRO_TK_INVALID_ITEM;
        goto cleanup;
    }
    TRY(ProModelitemInit((ProMdl)solid, geometry.id, PRO_AXIS, &axis_item));
    TRY(ReadAxisLine(&axis_item, first, second));
    tolerance = fabs(offset_mm) * 1.0e-9 + 1.0e-6;
    if (fabs(first[offset_coordinate] - offset_mm) > tolerance ||
        fabs(second[offset_coordinate] - offset_mm) > tolerance ||
        fabs(first[fixed_coordinate]) > tolerance || fabs(second[fixed_coordinate]) > tolerance ||
        fabs(first[direction] - second[direction]) <= 1.0e-9) {
        status = PRO_TK_INVALID_ITEM;
        goto cleanup;
    }
    *feature_id = axis.id;
    *axis_id = geometry.id;

cleanup:
    if (tree != NULL) ProElementFree(&tree);
    status = DeleteCreated(solid, &axis, status, "remove the failed datum axis");
    return DeleteCreated(solid, &datum, status, "remove the failed axis offset datum");
}

static ProError BuildRevolve(ProElement tree, ProFeature *sketch, ProGeomitem *axis, double angle, int surface)
{
    ProElement section, angles, from, to;
    ProError status;

    TRY(AddInteger(tree, PRO_E_FEATURE_FORM, PRO_REVOLVE));
    TRY(AddInteger(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE,
                   surface ? PRO_REV_FEAT_TYPE_SURFACE : PRO_REV_FEAT_TYPE_SOLID));
    TRY(AddInteger(tree, PRO_E_REMOVE_MATERIAL, PRO_REV_MATERIAL_ADD));
    TRY(AddInteger(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_REV_FEAT_FORM_NO_THIN));
    if (surface) TRY(AddInteger(tree, PRO_E_SRF_END_ATTRIBUTES, PRO_REV_SURF_END_ATTR_OPEN));
    TRY(AddInteger(tree, PRO_E_STD_DIRECTION, PRO_REV_CR_IN_SIDE_ONE));
    TRY(AddElement(tree, PRO_E_STD_SECTION, &section));
    TRY(AddReference(section, PRO_E_SEC_USE_SKETCH, sketch));
    TRY(AddInteger(tree, PRO_E_REVOLVE_AXIS_OPT, PRO_REV_AXIS_EXT_REF));
    TRY(AddReference(tree, PRO_E_REVOLVE_AXIS, axis));
    TRY(AddElement(tree, PRO_E_REV_ANGLE, &angles));
    TRY(AddElement(angles, PRO_E_REV_ANGLE_FROM, &from));
    TRY(AddInteger(from, PRO_E_REV_ANGLE_FROM_TYPE, PRO_REV_ANG_FROM_NONE));
    TRY(AddElement(angles, PRO_E_REV_ANGLE_TO, &to));
    TRY(AddInteger(to, PRO_E_REV_ANGLE_TO_TYPE, PRO_REV_ANG_TO_ANGLE));
    TRY(AddDouble(to, PRO_E_REV_ANGLE_TO_VAL, angle));
cleanup:
    return status;
}

static ProError VerifyRevolveParents(ProFeature *feature, int sketch_id, int axis_feature_id)
{
    int *parents = NULL;
    int count, index, sketch_found = 0, axis_found = 0;
    ProError status;

    TRY(ProFeatureParentsGet(feature, &parents, &count));
    for (index = 0; index < count; ++index) {
        if (parents[index] == sketch_id) sketch_found = 1;
        if (parents[index] == axis_feature_id) axis_found = 1;
    }
    if (!sketch_found || !axis_found) status = PRO_TK_E_NOT_FOUND;
cleanup:
    if (parents != NULL) ProArrayFree((ProArray *)&parents);
    return status;
}

static ProError FindDrivingAngle(ProDimension *dimension, ProError status, ProAppData data)
{
    AngleLookup *lookup = (AngleLookup *)data;
    ProDimensiontype type;
    ProBoolean driving;

    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProDimensionTypeGet(dimension, &type));
    if (type != PRODIMTYPE_ANGLE) return PRO_TK_NO_ERROR;
    TRY(ProDimensionIsDriving(dimension, &driving));
    if (driving) {
        lookup->dimension = *dimension;
        ++lookup->count;
    }
cleanup:
    return status;
}

static ProError VerifyRevolveAngle(ProFeature *feature, double angle)
{
    AngleLookup lookup = {0};
    ProName symbol;
    ProError status;
    double actual;

    BridgeSetStage("locate the native driving revolve angle");
    TRY(ProFeatureDimensionVisit(feature, FindDrivingAngle, NULL, &lookup));
    if (lookup.count != 1) return PRO_TK_INVALID_ITEM;
    BridgeSetStage("verify the requested revolve angle");
    TRY(ProDimensionValueGet(&lookup.dimension, &actual));
    if (!_finite(actual) || fabs(actual - angle) > angle * 1.0e-8 + 1.0e-10) {
        static char detail[160];
        sprintf_s(detail, sizeof(detail), "verify the revolve angle [expected %.9g, actual %.9g]", angle, actual);
        BridgeSetStage(detail);
        return PRO_TK_GENERAL_ERROR;
    }
    BridgeSetStage("label the native revolve angle");
    if (swprintf_s(symbol, PRO_NAME_SIZE, L"REVOLVE_ANGLE_%d", feature->id) < 0) return PRO_TK_GENERAL_ERROR;
    status = ProDimensionSymbolSet(&lookup.dimension, symbol);
    if (status == PRO_TK_NO_CHANGE) status = PRO_TK_NO_ERROR;
cleanup:
    return status;
}

ProError BridgeRevolveCreate(ProSolid solid, int sketch_id, int axis_id, double angle_deg,
                             int surface, int *feature_id)
{
    ProFeature sketch, axis_feature, created = {0};
    ProAxis axis;
    ProGeomitem axis_item;
    ProSection section = NULL;
    ProSectionShape shape;
    ProMatrix location;
    Pro3dPnt first, second;
    ProElement tree = NULL;
    GeometryLookup geometry = {0};
    ProFeattype sketch_type, actual_type;
    ProError status;
    double plane_offset, tolerance;

    BridgeSetStage("validate revolve arguments");
    if (solid == NULL || feature_id == NULL || sketch_id <= 0 || axis_id <= 0 ||
        (surface != 0 && surface != 1) || !_finite(angle_deg) || angle_deg <= 0.0 || angle_deg > 360.0) {
        return PRO_TK_BAD_INPUTS;
    }
    *feature_id = 0;
    BridgeSetStage("locate and verify the closed external revolve sketch");
    TRY(ProFeatureInit(solid, sketch_id, &sketch));
    TRY(ProFeatureTypeGet(&sketch, &sketch_type));
    if (sketch_type != PRO_FEAT_CURVE) return PRO_TK_INVALID_TYPE;
    TRY(VerifyActive(&sketch));
    TRY(ProFeatureSectionCopy(&sketch, 0, &section));
    TRY(ProSectionShapeGet(section, &shape));
    if (shape != PRO_SECSHAPE_1_CLOSED_LOOP) {
        status = PRO_TK_INVALID_ITEM;
        goto cleanup;
    }
    TRY(ProSectionLocationGet(section, location));
    BridgeSetStage("verify that the selected revolve axis lies in the sketch plane");
    TRY(ProAxisInit(solid, axis_id, &axis));
    TRY(ProAxisToGeomitem(solid, axis, &axis_item));
    TRY(ProGeomitemFeatureGet(&axis_item, &axis_feature));
    TRY(VerifyActive(&axis_feature));
    TRY(ReadAxisLine(&axis_item, first, second));
    plane_offset = Dot(location[3], location[2]);
    tolerance = fabs(plane_offset) * 1.0e-9 + 1.0e-6;
    if (fabs(Dot(first, location[2]) - plane_offset) > tolerance ||
        fabs(Dot(second, location[2]) - plane_offset) > tolerance) {
        status = PRO_TK_INVALID_ITEM;
        goto cleanup;
    }

    BridgeSetStage("define the native revolve and its linked sketch and axis");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(BuildRevolve(tree, &sketch, &axis_item, angle_deg, surface));
    TRY(CreateFeature(solid, tree, &created, surface ? "create the native surface revolve" : "create the native solid revolve"));
    BridgeSetStage("verify the regenerated revolve geometry and output type");
    TRY(VerifyActive(&created));
    TRY(ProFeatureTypeGet(&created, &actual_type));
    if (actual_type != (surface ? PRO_FEAT_DATUM_SURF : PRO_FEAT_PROTRUSION)) {
        status = PRO_TK_INVALID_TYPE;
        goto cleanup;
    }
    TRY(ProFeatureGeomitemVisit(&created, PRO_SURFACE, ReadGeometryId, NULL, &geometry));
    if (geometry.count <= 0) {
        status = PRO_TK_E_NOT_FOUND;
        goto cleanup;
    }
    BridgeSetStage("verify the linked revolve sketch and axis dependencies");
    TRY(VerifyRevolveParents(&created, sketch_id, axis_feature.id));
    TRY(VerifyRevolveAngle(&created, angle_deg));
    *feature_id = created.id;

cleanup:
    if (tree != NULL) ProElementFree(&tree);
    if (section != NULL) ProSectionFree(&section);
    return DeleteCreated(solid, &created, status, "remove the failed revolve");
}
