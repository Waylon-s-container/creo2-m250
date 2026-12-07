#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include <ProArray.h>
#include <ProCrvcollection.h>
#include <ProCurve.h>
#include <ProDimension.h>
#include <ProDirection.h>
#include <ProEdge.h>
#include <ProElement.h>
#include <ProFeatForm.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProMdl.h>
#include <ProSection.h>
#include <ProSecdim.h>
#include <ProSelection.h>
#include <ProStdSection.h>
#include <ProSweep.h>

#include "bridge.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)

typedef struct {
    ProGeomitem item;
    ProPoint3d endpoints[2];
    ProVector endpoint_tangents[2];
    ProVector tangent;
} SweepPath;

typedef struct {
    ProGeomitem datum;
    double alignment;
    const double *tangent;
} SweepStart;

typedef struct {
    ProDimension dimension;
    int matches;
} SweepDiameter;

static double Dot(const double *first, const double *second)
{
    return first[0] * second[0] + first[1] * second[1] + first[2] * second[2];
}

static ProError ValidateSketchArc(ProFeature *owner)
{
    ProSection section = NULL;
    ProIntlist ids = NULL;
    Pro2dEntdef *entity = NULL;
    ProSectionShape shape;
    ProBoolean construction, projection;
    ProError status;
    double span, tolerance = 1e-8;
    int count, index, actual_count = 0, arc_count = 0;

    status = ProFeatureSectionCopy(owner, 0, &section);
    if (status != PRO_TK_NO_ERROR) goto cleanup;
    status = ProSectionShapeGet(section, &shape);
    if (status != PRO_TK_NO_ERROR || shape != PRO_SECSHAPE_1_OPEN_LOOP) {
        status = PRO_TK_INVALID_TYPE;
        goto cleanup;
    }
    status = ProSectionEntityIdsGet(section, &ids, &count);
    if (status != PRO_TK_NO_ERROR) goto cleanup;
    for (index = 0; index < count; ++index) {
        status = ProSectionEntityIsConstruction(section, ids[index], &construction);
        if (status != PRO_TK_NO_ERROR) goto cleanup;
        status = ProSectionEntityIsProjection(section, ids[index], &projection);
        if (status != PRO_TK_NO_ERROR) goto cleanup;
        if (construction || projection) continue;
        ++actual_count;
        status = ProSectionEntityGet(section, ids[index], &entity);
        if (status != PRO_TK_NO_ERROR || entity == NULL) goto cleanup;
        if (entity->type != PRO_2D_ARC) {
            status = PRO_TK_INVALID_TYPE;
            goto cleanup;
        }
        span = fabs(((Pro2dArcdef *)entity)->end_angle - ((Pro2dArcdef *)entity)->start_angle);
        if (!_finite(span) || span <= tolerance || span >= 2.0 * 3.14159265358979323846 - tolerance) {
            status = PRO_TK_INVALID_TYPE;
            goto cleanup;
        }
        ++arc_count;
    }
    status = actual_count == 1 && arc_count == 1 ? PRO_TK_NO_ERROR : PRO_TK_INVALID_TYPE;

cleanup:
    if (ids != NULL) ProArrayFree((ProArray *)&ids);
    if (section != NULL) ProSectionFree(&section);
    return status;
}

static ProError FindPath(ProSolid solid, int id, int use_edge, SweepPath *path)
{
    ProEdge edge;
    ProCurve curve;
    ProFeature owner;
    ProFeattype owner_type;
    ProEnttype type;
    ProError status;
    double length;
    int axis, end;

    if (use_edge) {
        TRY(ProEdgeInit(solid, id, &edge));
        TRY(ProEdgeTypeGet(edge, &type));
        if (type != PRO_ENT_LINE) return PRO_TK_INVALID_TYPE;
        TRY(ProEdgeToGeomitem(solid, edge, &path->item));
        TRY(ProEdgeXyzdataEval(edge, 0.0, path->endpoints[0], NULL, NULL, NULL));
        TRY(ProEdgeXyzdataEval(edge, 1.0, path->endpoints[1], NULL, NULL, NULL));
        for (axis = 0; axis < 3; ++axis) {
            path->endpoint_tangents[0][axis] = path->endpoints[1][axis] - path->endpoints[0][axis];
            path->endpoint_tangents[1][axis] = path->endpoint_tangents[0][axis];
        }
    } else {
        TRY(ProCurveInit(solid, id, &curve));
        TRY(ProCurveTypeGet(curve, &type));
        if (type != PRO_ENT_LINE && type != PRO_ENT_ARC) return PRO_TK_INVALID_TYPE;
        TRY(ProCurveToGeomitem(solid, curve, &path->item));
        TRY(ProGeomitemFeatureGet(&path->item, &owner));
        TRY(ProFeatureTypeGet(&owner, &owner_type));
        if (owner_type != PRO_FEAT_CURVE) return PRO_TK_INVALID_TYPE;
        if (type == PRO_ENT_ARC) {
            BridgeSetStage("verify the open single-arc sketch trajectory");
            TRY(ValidateSketchArc(&owner));
        }
        TRY(ProCurveXyzdataEval(curve, 0.0, path->endpoints[0], NULL, NULL));
        TRY(ProCurveXyzdataEval(curve, 1.0, path->endpoints[1], NULL, NULL));
        if (type == PRO_ENT_ARC) {
            for (end = 0; end < 2; ++end) {
                TRY(ProCurveXyzdataEval(curve, end == 0 ? 0.0 : 1.0,
                                        path->endpoints[end], path->endpoint_tangents[end], NULL));
            }
        } else {
            for (axis = 0; axis < 3; ++axis) {
                path->endpoint_tangents[0][axis] = path->endpoints[1][axis] - path->endpoints[0][axis];
                path->endpoint_tangents[1][axis] = path->endpoint_tangents[0][axis];
            }
        }
    }

    for (axis = 0; axis < 3; ++axis) path->tangent[axis] = path->endpoints[1][axis] - path->endpoints[0][axis];
    length = sqrt(Dot(path->tangent, path->tangent));
    if (!_finite(length) || length <= 1e-9) return PRO_TK_OUT_OF_RANGE;
    for (axis = 0; axis < 3; ++axis) path->tangent[axis] /= length;
    for (end = 0; end < 2; ++end) {
        length = sqrt(Dot(path->endpoint_tangents[end], path->endpoint_tangents[end]));
        if (!_finite(length) || length <= 1e-9) return PRO_TK_OUT_OF_RANGE;
        for (axis = 0; axis < 3; ++axis) path->endpoint_tangents[end][axis] /= length;
    }

cleanup:
    return status;
}

static ProError VisitDatumPlane(ProGeomitem *item, ProError status, ProAppData data)
{
    SweepStart *start = (SweepStart *)data;
    ProGeomitemdata *geometry = NULL;
    double alignment;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProGeomitemdataGet(item, &geometry);
    if (status == PRO_TK_NO_ERROR && geometry != NULL && geometry->data.p_surface_data != NULL &&
        geometry->data.p_surface_data->type == PRO_SRF_PLANE) {
        alignment = fabs(Dot(geometry->data.p_surface_data->srf_shape.plane.e3, start->tangent));
        if (alignment < start->alignment) {
            start->alignment = alignment;
            start->datum = *item;
        }
    }
    if (geometry != NULL) ProGeomitemdataFree(&geometry);
    return PRO_TK_NO_ERROR;
}

static ProError VisitDatumFeature(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeattype type;
    ProFeatStatus activity;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProFeatureTypeGet(feature, &type) != PRO_TK_NO_ERROR || type != PRO_FEAT_DATUM ||
        ProFeatureStatusGet(feature, &activity) != PRO_TK_NO_ERROR || activity != PRO_FEAT_ACTIVE) {
        return PRO_TK_NO_ERROR;
    }
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, VisitDatumPlane, NULL, data);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static ProError AddElement(ProElement parent, ProElemId id, ProElement *child)
{
    ProError status = ProElementAlloc(id, child);
    if (status == PRO_TK_NO_ERROR) {
        status = ProElemtreeElementAdd(parent, NULL, *child);
        if (status != PRO_TK_NO_ERROR) ProElementFree(child);
    }
    return status;
}

static ProError AddInteger(ProElement parent, ProElemId id, int value)
{
    ProElement child;
    ProError status = AddElement(parent, id, &child);
    return status == PRO_TK_NO_ERROR ? ProElementIntegerSet(child, value) : status;
}

static ProError SetPathCollection(ProElement element, ProGeomitem *path)
{
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProCollection collection = NULL;
    ProCrvcollinstr instruction = NULL;
    ProError status;

    TRY(ProSelectionAlloc(NULL, path, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    TRY(ProCrvcollectionAlloc(&collection));
    TRY(ProCrvcollinstrAlloc(PRO_CURVCOLL_ADD_ONE_INSTR, &instruction));
    TRY(ProCrvcollinstrReferenceAdd(instruction, reference));
    TRY(ProCrvcollectionInstructionAdd(collection, instruction));
    instruction = NULL;
    TRY(ProElementCollectionSet(element, collection));

cleanup:
    if (instruction != NULL) ProCrvcollinstrFree(instruction);
    if (collection != NULL) ProCollectionFree(&collection);
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}

static ProError SetStartDirection(ProElement frame, ProGeomitem *datum)
{
    ProElement start, direction, reference_element;
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProError status;

    TRY(AddInteger(frame, PRO_E_FRM_USER_X, PRO_FRAME_USER_START_X));
    TRY(AddElement(frame, PRO_E_FRM_START_X, &start));
    TRY(AddElement(start, PRO_E_DIRECTION_COMPOUND, &direction));
    TRY(AddElement(direction, PRO_E_DIRECTION_REFERENCE, &reference_element));
    TRY(ProSelectionAlloc(NULL, datum, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    TRY(ProElementReferenceSet(reference_element, reference));
    TRY(AddInteger(direction, PRO_E_DIRECTION_FLIP, PRO_DIRECTION_FLIP_ALONG));

cleanup:
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}

static ProError BuildSweepTree(ProElement tree, ProGeomitem *path, ProGeomitem *start, int surface)
{
    ProElement frames, trajectories, trajectory, selected, collection, frame, profile, section, attributes;
    ProError status;

    TRY(AddInteger(tree, PRO_E_FEATURE_FORM, PRO_SWEEP));
    TRY(AddInteger(tree, PRO_E_SWEEP_TYPE, PRO_SWEEP_TYPE_MULTI_TRAJ));
    TRY(AddInteger(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE, surface ? PRO_SWEEP_FEAT_TYPE_SURFACE : PRO_SWEEP_FEAT_TYPE_SOLID));
    TRY(AddInteger(tree, PRO_E_REMOVE_MATERIAL, PRO_SWEEP_MATERIAL_ADD));
    TRY(AddInteger(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_SWEEP_FEAT_FORM_NO_THIN));

    TRY(AddElement(tree, PRO_E_SWEEP_FRAME_COMP, &frames));
    TRY(AddElement(frames, PRO_E_FRM_OPT_TRAJ, &trajectories));
    TRY(AddElement(trajectories, PRO_E_OPT_TRAJ, &trajectory));
    TRY(AddInteger(trajectory, PRO_E_STD_SEC_METHOD, PRO_SEC_SELECT));
    TRY(AddElement(trajectory, PRO_E_STD_SEC_SELECT, &selected));
    TRY(AddElement(selected, PRO_E_STD_CURVE_COLLECTION_APPL, &collection));
    TRY(SetPathCollection(collection, path));

    TRY(AddElement(frames, PRO_E_FRAME_SETUP, &frame));
    TRY(AddInteger(frame, PRO_E_FRM_NORMAL, PRO_FRAME_NORM_ORIGIN));
    TRY(AddInteger(frame, PRO_E_FRM_ORIENT, PRO_FRAME_MIN));
    if (start != NULL) {
        TRY(SetStartDirection(frame, start));
    } else {
        TRY(AddInteger(frame, PRO_E_FRM_USER_X, PRO_FRAME_DEFAULT_START_X));
    }

    TRY(AddElement(tree, PRO_E_SWEEP_PROF_COMP, &profile));
    TRY(AddInteger(profile, PRO_E_SWP_SEC_TYPE, PRO_SWEEP_CONST_SECTION));
    TRY(AddElement(profile, PRO_E_SWEEP_SECTION, &section));
    TRY(AddInteger(section, PRO_E_STD_SEC_METHOD, PRO_SEC_SKETCH));

    TRY(AddElement(tree, PRO_E_SWP_ATTR, &attributes));
    if (surface) TRY(AddInteger(attributes, PRO_E_END_SRF_ATTR, PRO_SWEEP_END_SRF_OPEN));

cleanup:
    return status;
}

static ProError ExtractSketcher(ProElement tree, ProElement *sketcher, ProSection *section)
{
    ProElempath path = NULL;
    ProElempathItem items[] = {
        {PRO_ELEM_PATH_ITEM_TYPE_ID, {PRO_E_SWEEP_PROF_COMP}},
        {PRO_ELEM_PATH_ITEM_TYPE_ID, {PRO_E_SWEEP_SECTION}},
        {PRO_ELEM_PATH_ITEM_TYPE_ID, {PRO_E_SKETCHER}}
    };
    ProAppData value = NULL;
    ProError status;

    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, items, (int)_countof(items)));
    TRY(ProElemtreeElementGet(tree, path, sketcher));
    TRY(ProElementSpecialvalueGet(*sketcher, NULL, &value));
    if (value == NULL) status = PRO_TK_E_NOT_FOUND;
    else *section = (ProSection)value;

cleanup:
    if (path != NULL) ProElempathFree(&path);
    return status;
}

static ProError BuildCircle(ProSection section, SweepPath *path, double diameter)
{
    Pro2dCircledef circle = {0};
    Pro2dEntdef *entity = NULL;
    Pro2dCircledef *actual;
    ProMatrix location;
    ProVector delta[2];
    Pro2dPnt label;
    ProSectionPointType whole = PRO_ENT_WHOLE;
    ProWSecerror errors = NULL;
    ProError status;
    double distance[2], origin_distance[2], tolerance = 1e-8 * (1.0 + diameter);
    int axis, end, circle_id, diameter_id;

    BridgeSetStage("locate the sweep sketch at a trajectory endpoint");
    TRY(ProSectionLocationGet(section, location));
    for (end = 0; end < 2; ++end) {
        for (axis = 0; axis < 3; ++axis) delta[end][axis] = path->endpoints[end][axis] - location[3][axis];
        distance[end] = fabs(Dot(delta[end], location[2]));
        origin_distance[end] = Dot(delta[end], delta[end]);
    }
    if (distance[0] < distance[1] - tolerance) end = 0;
    else if (distance[1] < distance[0] - tolerance) end = 1;
    else end = origin_distance[0] <= origin_distance[1] ? 0 : 1;
    if (distance[end] > 1e-5) return PRO_TK_INVALID_ITEM;
    if (fabs(Dot(location[2], path->endpoint_tangents[end])) < 1.0 - 1e-8) return PRO_TK_INVALID_ITEM;
    circle.type = PRO_2D_CIRCLE;
    circle.center[0] = Dot(delta[end], location[0]);
    circle.center[1] = Dot(delta[end], location[1]);
    circle.radius = diameter / 2.0;
    label[0] = circle.center[0] + diameter;
    label[1] = circle.center[1] + diameter;

    BridgeSetStage("enable Intent Manager for the sweep circle");
    TRY(ProSectionIntentManagerModeSet(section, PRO_B_TRUE));
    BridgeSetStage("add the sweep circle to Sketcher");
    TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&circle, &circle_id));
    BridgeSetStage("create the driving sweep diameter in Sketcher");
    TRY(ProSecdimCreate(section, &circle_id, &whole, 1, PRO_TK_DIM_DIA, label, &diameter_id));
    BridgeSetStage("solve the sweep circle during Intent Manager conversion");
    TRY(ProSectionIntentManagerModeSet(section, PRO_B_FALSE));
    TRY(ProSecerrorAlloc(&errors));
    BridgeSetStage("autodimension the sweep circle center");
    TRY(ProSectionAutodim(section, &errors));
    BridgeSetStage("regenerate the sweep circle at the requested diameter");
    TRY(ProSecdimValueSet(section, diameter_id, diameter));
    TRY(ProSectionRegenerate(section, &errors));

    BridgeSetStage("verify the solved sweep circle");
    TRY(ProSectionEntityGet(section, circle_id, &entity));
    if (entity == NULL || entity->type != PRO_2D_CIRCLE) {
        status = PRO_TK_INVALID_ITEM;
        goto cleanup;
    }
    actual = (Pro2dCircledef *)entity;
    if (!_finite(actual->radius) || !_finite(actual->center[0]) || !_finite(actual->center[1]) ||
        fabs(actual->radius - circle.radius) > tolerance ||
        fabs(actual->center[0] - circle.center[0]) > tolerance ||
        fabs(actual->center[1] - circle.center[1]) > tolerance) status = PRO_TK_GENERAL_ERROR;

cleanup:
    if (errors != NULL) ProSecerrorFree(&errors);
    return status;
}

static ProError VisitDiameter(ProDimension *dimension, ProError status, ProAppData data)
{
    SweepDiameter *found = (SweepDiameter *)data;
    ProDimensiontype type;
    ProBoolean driving;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProDimensionTypeGet(dimension, &type);
    if (status != PRO_TK_NO_ERROR || type != PRODIMTYPE_DIAMETER) return status;
    status = ProDimensionIsDriving(dimension, &driving);
    if (status == PRO_TK_NO_ERROR && driving) {
        found->dimension = *dimension;
        ++found->matches;
    }
    return status;
}

static ProError VerifySweep(ProFeature *feature, int surface, double diameter)
{
    ProFeatStatus activity;
    ProFeattype type;
    ProBoolean incomplete;
    unsigned int flags;
    SweepDiameter found = {0};
    ProName name;
    ProError status;
    double actual;

    BridgeSetStage("verify the native sweep is active");
    TRY(ProFeatureTypeGet(feature, &type));
    TRY(ProFeatureStatusGet(feature, &activity));
    TRY(ProFeatureIsIncomplete(feature, &incomplete));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    if (activity != PRO_FEAT_ACTIVE || incomplete ||
        (flags & (PRO_FEAT_STAT_FAILED | PRO_FEAT_STAT_UNREGENERATED | PRO_FEAT_STAT_CHILD_OF_FAILED)) ||
        (surface ? type != PRO_FEAT_DATUM_SURF : (type != PRO_FEAT_PROTRUSION && type != PRO_FEAT_FIRST_FEAT))) {
        return PRO_TK_GENERAL_ERROR;
    }

    BridgeSetStage("verify and label the driving sweep diameter");
    TRY(ProFeatureDimensionVisit(feature, VisitDiameter, NULL, &found));
    if (found.matches != 1) return PRO_TK_INVALID_ITEM;
    TRY(ProDimensionValueGet(&found.dimension, &actual));
    if (!_finite(actual) || fabs(actual - diameter) > 1e-8 * (1.0 + diameter)) return PRO_TK_GENERAL_ERROR;
    if (swprintf_s(name, _countof(name), L"SWEEP_DIAMETER_%d", feature->id) < 0) return PRO_TK_GENERAL_ERROR;
    TRY(ProDimensionSymbolSet(&found.dimension, name));

cleanup:
    return status;
}

static void SweepErrorStage(const char *stage, const ProErrorlist *errors)
{
    static char detail[200];
    if (errors->error_number > 0 && errors->error_list != NULL) {
        sprintf_s(detail, sizeof(detail), "%s [element %d, error %d]", stage,
                  errors->error_list[0].err_item_id, errors->error_list[0].error);
        BridgeSetStage(detail);
    }
}

ProError BridgeSweepCreate(ProSolid solid, int trajectory_id, int edge, double diameter_mm,
                           int surface, int *feature_id)
{
    ProElement tree = NULL, extracted = NULL, sketcher;
    ProSection section = NULL;
    ProSelection placement = NULL;
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions delete_options[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProFeature created = {0};
    ProModelitem model;
    ProErrorlist errors = {0};
    ProError status, rollback;
    SweepPath path = {0};
    SweepStart start = {0};
    const char *stage;

    BridgeSetStage("validate sweep inputs");
    if (solid == NULL || feature_id == NULL || trajectory_id <= 0 ||
        (edge != 0 && edge != 1) || (surface != 0 && surface != 1) ||
        !_finite(diameter_mm) || diameter_mm <= 0.0) return PRO_TK_BAD_INPUTS;
    *feature_id = 0;
    BridgeSetStage("locate the sweep trajectory");
    TRY(FindPath(solid, trajectory_id, edge, &path));
    if (edge) {
        BridgeSetStage("choose a datum direction transverse to the sweep edge");
        start.tangent = path.tangent;
        start.alignment = 1.0 - 1e-8;
        TRY(ProSolidFeatVisit(solid, VisitDatumFeature, NULL, &start));
        if (start.datum.owner == NULL) return PRO_TK_E_NOT_FOUND;
    }

    BridgeSetStage("build the native constant-section sweep definition");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(BuildSweepTree(tree, &path.item, edge ? &start.datum : NULL, surface));
    TRY(ProMdlToModelitem((ProMdl)solid, &model));
    TRY(ProSelectionAlloc(NULL, &model, &placement));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));

    stage = "create the native sweep with an internal sketch";
    BridgeSetStage(stage);
    options[0] = PRO_FEAT_CR_INCOMPLETE_FEAT;
    status = ProFeatureWithoptionsCreate(placement, tree, options, PRO_REGEN_NO_FLAGS, &created, &errors);
    if (status != PRO_TK_NO_ERROR) {
        SweepErrorStage(stage, &errors);
        goto cleanup;
    }

    BridgeSetStage("extract the native sweep sketch");
    TRY(ProFeatureElemtreeExtract(&created, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &extracted));
    TRY(ExtractSketcher(extracted, &sketcher, &section));
    TRY(BuildCircle(section, &path, diameter_mm));

    stage = "regenerate the native circular sweep";
    BridgeSetStage(stage);
    TRY(ProElementSpecialvalueSet(sketcher, (ProAppData)section));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    status = ProFeatureWithoptionsRedefine(NULL, &created, extracted, options, PRO_REGEN_NO_FLAGS, &errors);
    if (status != PRO_TK_NO_ERROR) {
        SweepErrorStage(stage, &errors);
        goto cleanup;
    }
    TRY(VerifySweep(&created, surface, diameter_mm));
    *feature_id = created.id;

cleanup:
    if (extracted != NULL) ProFeatureElemtreeFree(&created, extracted);
    if (tree != NULL) ProElementFree(&tree);
    if (placement != NULL) ProSelectionFree(&placement);
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback = ProFeatureInit(solid, created.id, &created);
        if (rollback == PRO_TK_NO_ERROR) rollback = ProFeatureDelete(solid, &created.id, 1, delete_options, 1);
        if (rollback != PRO_TK_NO_ERROR && rollback != PRO_TK_NOT_EXIST) {
            BridgeSetStage("remove the failed sweep");
            return rollback;
        }
    }
    return status;
}
