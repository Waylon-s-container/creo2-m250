#include <float.h>
#include <math.h>
#include <stdio.h>
#include <wchar.h>

#include "feature_edit.h"
#include <ProQuilt.h>
#include <ProThicken.h>

#include <ProArray.h>
#include <ProContour.h>
#include <ProDimension.h>
#include <ProEdge.h>
#include <ProElemId.h>
#include <ProElement.h>
#include <ProElempath.h>
#include <ProExtrude.h>
#include <ProFeatForm.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProMdl.h>
#include <ProModelitem.h>
#include <ProReference.h>
#include <ProSection.h>
#include <ProSelection.h>
#include <ProSurface.h>

#define TRY(call) if ((status = (call)) != PRO_TK_NO_ERROR) goto cleanup

typedef struct QuiltGeometry {
    ProSolid solid;
    ProSurface surface;
    int face_count;
    int positive_end;
    int negative_end;
    ProVector origin;
    ProVector direction;
    double depth;
} QuiltGeometry;

static ProError add_compound(ProElement parent, ProElemId id, ProElement *child)
{
    ProError status = ProElementAlloc(id, child);
    if (status == PRO_TK_NO_ERROR) {
        status = ProElemtreeElementAdd(parent, NULL, *child);
        if (status != PRO_TK_NO_ERROR) ProElementFree(child);
    }
    return status;
}

static ProError add_integer(ProElement parent, ProElemId id, int value)
{
    ProElement element = NULL;
    ProError status;

    TRY(ProElementAlloc(id, &element));
    TRY(ProElementIntegerSet(element, value));
    TRY(ProElemtreeElementAdd(parent, NULL, element));
    return PRO_TK_NO_ERROR;

cleanup:
    if (element != NULL) ProElementFree(&element);
    return status;
}

static ProError add_linked_sketch(ProElement tree, ProFeature *sketch)
{
    ProElement section, element = NULL;
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProError status;

    TRY(ProSelectionAlloc(NULL, sketch, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    TRY(add_compound(tree, PRO_E_STD_SECTION, &section));
    TRY(ProElementAlloc(PRO_E_SEC_USE_SKETCH, &element));
    TRY(ProElementReferenceSet(element, reference));
    TRY(ProElemtreeElementAdd(section, NULL, element));
    element = NULL;

cleanup:
    if (element != NULL) ProElementFree(&element);
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}

static ProError add_surface_depth(ProElement tree, int direction, double depth_mm)
{
    ProElement depth, from, to, no_draft, depth_value = NULL;
    ProError status;

    TRY(add_integer(tree, PRO_E_STD_DIRECTION, direction));
    TRY(add_integer(tree, PRO_E_SRF_END_ATTRIBUTES, PRO_EXT_SURF_END_ATTR_OPEN));
    TRY(add_compound(tree, PRO_E_STD_EXT_DEPTH, &depth));
    TRY(add_compound(depth, PRO_E_EXT_DEPTH_FROM, &from));
    TRY(add_integer(from, PRO_E_EXT_DEPTH_FROM_TYPE, PRO_EXT_DEPTH_FROM_NONE));
    TRY(add_compound(depth, PRO_E_EXT_DEPTH_TO, &to));
    TRY(add_integer(to, PRO_E_EXT_DEPTH_TO_TYPE, PRO_EXT_DEPTH_TO_BLIND));
    TRY(ProElementAlloc(PRO_E_EXT_DEPTH_TO_VALUE, &depth_value));
    TRY(ProElementDecimalsSet(depth_value, 8));
    TRY(ProElementDoubleSet(depth_value, depth_mm));
    TRY(ProElemtreeElementAdd(to, NULL, depth_value));
    depth_value = NULL;
    TRY(add_compound(tree, PRO_E_EXT_COMP_DRFT_ANG, &no_draft));
    TRY(add_integer(no_draft, PRO_E_EXT_DRFT_ANG, PRO_EXT_DRFT_ANG_NO_DRAFT));

cleanup:
    if (depth_value != NULL) ProElementFree(&depth_value);
    return status;
}

static ProError check_active_feature(ProFeature *feature)
{
    ProBoolean incomplete, visible;
    ProFeatStatus feature_status;
    unsigned int flags;
    ProError status;

    TRY(ProFeatureStatusGet(feature, &feature_status));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    TRY(ProFeatureIsIncomplete(feature, &incomplete));
    TRY(ProFeatureVisibilityGet(feature, &visible));
    if (feature_status != PRO_FEAT_ACTIVE || incomplete == PRO_B_TRUE || visible != PRO_B_TRUE ||
        (flags & (PRO_FEAT_STAT_FAILED | PRO_FEAT_STAT_UNREGENERATED |
                  PRO_FEAT_STAT_CHILD_OF_FAILED | PRO_FEAT_STAT_CHILD_OF_EXT_FAILED))) {
        return PRO_TK_BAD_CONTEXT;
    }

cleanup:
    return status;
}

static ProError verify_sketch_parent(ProFeature *feature, int sketch_id)
{
    int *parents = NULL;
    int count, index;
    ProError status;

    TRY(ProFeatureParentsGet(feature, &parents, &count));
    status = PRO_TK_E_NOT_FOUND;
    for (index = 0; index < count; ++index) {
        if (parents[index] == sketch_id) {
            status = PRO_TK_NO_ERROR;
            break;
        }
    }

cleanup:
    if (parents != NULL) ProArrayFree((ProArray *)&parents);
    return status;
}

static ProError visit_quilt_edge(ProEdge edge, ProError status, ProAppData data)
{
    QuiltGeometry *geometry = (QuiltGeometry *)data;
    double tolerance = geometry->depth * 1e-6 + 1e-6;
    ProPoint3d point;
    double distance;
    int end;

    if (status != PRO_TK_NO_ERROR) return status;
    for (end = 0; end <= 1; ++end) {
        status = ProEdgeXyzdataEval(edge, (double)end, point, NULL, NULL, NULL);
        if (status != PRO_TK_NO_ERROR) return status;
        distance = (point[0] - geometry->origin[0]) * geometry->direction[0] +
                   (point[1] - geometry->origin[1]) * geometry->direction[1] +
                   (point[2] - geometry->origin[2]) * geometry->direction[2];
        if (fabs(distance - geometry->depth) <= tolerance) geometry->positive_end = 1;
        if (fabs(distance + geometry->depth) <= tolerance) geometry->negative_end = 1;
    }
    return PRO_TK_NO_ERROR;
}

static ProError visit_quilt_contour(ProContour contour, ProError status, ProAppData data)
{
    QuiltGeometry *geometry = (QuiltGeometry *)data;
    if (status != PRO_TK_NO_ERROR) return status;
    return ProContourEdgeVisit(geometry->surface, contour, visit_quilt_edge, NULL, data);
}

static ProError visit_quilt_face(ProGeomitem *item, ProError status, ProAppData data)
{
    QuiltGeometry *geometry = (QuiltGeometry *)data;
    ProQuilt quilt;
    ProSrftype type;
    double area;

    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProGeomitemToSurface(item, &geometry->surface));
    status = ProSurfaceQuiltGet(geometry->solid, geometry->surface, &quilt);
    if (status == PRO_TK_E_NOT_FOUND) return PRO_TK_NO_ERROR;
    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProSurfaceAreaEval(geometry->surface, &area));
    if (!_finite(area) || area <= 0.0) return PRO_TK_GENERAL_ERROR;

    ++geometry->face_count;
    if (geometry->depth == 0.0) {
        TRY(ProSurfaceTypeGet(geometry->surface, &type));
        if (type != PRO_SRF_PLANE) return PRO_TK_INVALID_TYPE;
    } else {
        TRY(ProSurfaceContourVisit(geometry->surface, visit_quilt_contour, NULL, data));
    }

cleanup:
    return status;
}

static ProError reverse_surface_extrusion(ProFeature *feature, ProFeatureCreateOptions *options)
{
    ProElement tree = NULL, direction;
    ProElempath path = NULL;
    ProElempathItem item;
    ProErrorlist errors = { 0 };
    ProError status;
    int side;

    item.type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    item.path_item.elem_id = PRO_E_STD_DIRECTION;
    TRY(ProFeatureElemtreeExtract(feature, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &tree));
    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, &item, 1));
    TRY(ProElemtreeElementGet(tree, path, &direction));
    TRY(ProElementIntegerGet(direction, NULL, &side));
    TRY(ProElementIntegerSet(direction, -side));
    TRY(ProFeatureWithoptionsRedefine(NULL, feature, tree, options, PRO_REGEN_NO_FLAGS, &errors));
    TRY(check_active_feature(feature));

cleanup:
    if (path != NULL) ProElempathFree(&path);
    if (tree != NULL) ProFeatureElemtreeFree(feature, tree);
    return status;
}

static ProError label_depth_dimension(ProSolid solid, ProFeature *feature, double depth_mm)
{
    ProElempath path = NULL;
    ProElempathItem items[3];
    ProDimension dimension;
    ProBoolean driving;
    ProName symbol;
    ProError status;
    double depth;
    int id;

    items[0].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[0].path_item.elem_id = PRO_E_STD_EXT_DEPTH;
    items[1].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[1].path_item.elem_id = PRO_E_EXT_DEPTH_TO;
    items[2].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[2].path_item.elem_id = PRO_E_EXT_DEPTH_TO_VALUE;
    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, items, 3));
    TRY(ProFeatureElemDimensionIdGet(feature, path, &id));
    TRY(ProModelitemInit((ProMdl)solid, id, PRO_DIMENSION, &dimension));
    TRY(ProDimensionIsDriving(&dimension, &driving));
    TRY(ProDimensionValueGet(&dimension, &depth));
    if (driving != PRO_B_TRUE || !_finite(depth) || fabs(depth - depth_mm) > 1e-6 * (1.0 + depth_mm)) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    if (swprintf_s(symbol, sizeof(symbol) / sizeof(symbol[0]), L"SURFACE_DEPTH_%d", feature->id) < 0) {
        status = PRO_TK_BAD_INPUTS;
        goto cleanup;
    }
    TRY(ProDimensionSymbolSet(&dimension, symbol));

cleanup:
    if (path != NULL) ProElempathFree(&path);
    return status;
}

static ProError create_surface(ProSolid solid, int sketch_id, double depth_mm,
                               BridgeExtrudeDirection direction, int *feature_id)
{
    ProFeature sketch, created = { 0 };
    ProFeattype type;
    ProSection section = NULL;
    ProSectionShape shape;
    ProMatrix location;
    ProElement tree = NULL;
    ProModelitem model_item;
    ProSelection placement = NULL;
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions delete_options[] = { PRO_FEAT_DELETE_NO_OPTS };
    ProErrorlist errors = { 0 };
    ProError status, rollback;
    QuiltGeometry geometry = { 0 };
    char detail[160];
    int axis, sign, flip_direction = 0;

    if (solid == NULL || feature_id == NULL || sketch_id <= 0) return PRO_TK_BAD_INPUTS;

    BridgeSetStage("validate the active planar sketch for the surface");
    TRY(ProFeatureInit(solid, sketch_id, &sketch));
    TRY(ProFeatureTypeGet(&sketch, &type));
    if (type != PRO_FEAT_CURVE) return PRO_TK_INVALID_TYPE;
    TRY(check_active_feature(&sketch));
    TRY(ProFeatureSectionCopy(&sketch, 0, &section));
    TRY(ProSectionShapeGet(section, &shape));
    if (shape != PRO_SECSHAPE_1_CLOSED_LOOP && shape != PRO_SECSHAPE_MULTI_CLOSED_LOOPS &&
        !(depth_mm > 0.0 && shape == PRO_SECSHAPE_1_OPEN_LOOP)) {
        status = PRO_TK_BAD_INPUTS;
        goto cleanup;
    }
    geometry.solid = solid;
    geometry.depth = depth_mm;
    if (depth_mm > 0.0) {
        TRY(ProSectionLocationGet(section, location));
        TRY(BridgeResolveExtrudeDirection(location, direction, &sign));
        flip_direction = sign < 0;
        for (axis = 0; axis < 3; ++axis) {
            geometry.origin[axis] = location[3][axis];
            geometry.direction[axis] = flip_direction ? -location[2][axis] : location[2][axis];
        }
    }

    BridgeSetStage("define the native surface and linked sketch");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    if (depth_mm > 0.0) {
        TRY(add_integer(tree, PRO_E_FEATURE_FORM, PRO_EXTRUDE));
        TRY(add_integer(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE, PRO_EXT_FEAT_TYPE_SURFACE));
        TRY(add_integer(tree, PRO_E_REMOVE_MATERIAL, PRO_EXT_MATERIAL_ADD));
        TRY(add_integer(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_EXT_FEAT_FORM_NO_THIN));
    } else {
        TRY(add_integer(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_DATUM_SURF));
        TRY(add_integer(tree, PRO_E_FEATURE_FORM, PRO_FLAT));
    }
    TRY(add_linked_sketch(tree, &sketch));
    if (depth_mm > 0.0) {
        TRY(add_surface_depth(tree, flip_direction ? PRO_EXT_CR_IN_SIDE_TWO : PRO_EXT_CR_IN_SIDE_ONE, depth_mm));
    }
    TRY(ProMdlToModelitem((ProMdl)solid, &model_item));
    TRY(ProSelectionAlloc(NULL, &model_item, &placement));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;

    BridgeSetStage(depth_mm > 0.0 ? "create the native surface extrusion" : "create the native planar fill");
    status = ProFeatureWithoptionsCreate(placement, tree, options, PRO_REGEN_NO_FLAGS, &created, &errors);
    if (status != PRO_TK_NO_ERROR) {
        if (errors.error_number > 0 && errors.error_list != NULL) {
            sprintf_s(detail, sizeof(detail), "create the native %s [element %d, error %d]",
                      depth_mm > 0.0 ? "surface extrusion" : "planar fill",
                      errors.error_list[0].err_item_id, errors.error_list[0].error);
            BridgeSetStage(detail);
        }
        goto cleanup;
    }

    BridgeSetStage("verify the active Creo surface feature");
    TRY(check_active_feature(&created));
    if (depth_mm == 0.0) {
        TRY(ProFeatureTypeGet(&created, &type));
        if (type != PRO_FEAT_DATUM_SURF) {
            status = PRO_TK_INVALID_TYPE;
            goto cleanup;
        }
    }
    BridgeSetStage("verify the native surface quilt geometry and direction");
    TRY(ProFeatureGeomitemVisit(&created, PRO_SURFACE, visit_quilt_face, NULL, &geometry));
    if (depth_mm > 0.0 && !geometry.positive_end && geometry.negative_end) {
        TRY(reverse_surface_extrusion(&created, options));
        geometry.face_count = 0;
        geometry.negative_end = 0;
        TRY(ProFeatureGeomitemVisit(&created, PRO_SURFACE, visit_quilt_face, NULL, &geometry));
    }
    if (!geometry.face_count || (depth_mm > 0.0 && (!geometry.positive_end || geometry.negative_end))) {
        status = PRO_TK_E_NOT_FOUND;
        goto cleanup;
    }

    BridgeSetStage("verify the surface still references its standalone sketch");
    TRY(verify_sketch_parent(&created, sketch_id));
    if (depth_mm > 0.0) {
        BridgeSetStage("verify and name the native driving surface depth");
        TRY(label_depth_dimension(solid, &created, depth_mm));
    }
    *feature_id = created.id;

cleanup:
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback = ProFeatureDelete(solid, &created.id, 1, delete_options, 1);
        if (rollback != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove the failed native surface feature");
            status = rollback;
        }
    }
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (placement != NULL) ProSelectionFree(&placement);
    if (tree != NULL) ProElementFree(&tree);
    if (section != NULL) ProSectionFree(&section);
    return status;
}

ProError BridgeFillSurfaceCreate(ProSolid solid, int sketch_id, int *feature_id)
{
    return create_surface(solid, sketch_id, 0.0, BRIDGE_EXTRUDE_DEFAULT, feature_id);
}

ProError BridgeExtrudeSurfaceCreate(ProSolid solid, int sketch_id, double depth_mm,
                                    BridgeExtrudeDirection direction, int *feature_id)
{
    if (!_finite(depth_mm) || depth_mm <= 0.0) return PRO_TK_BAD_INPUTS;
    return create_surface(solid, sketch_id, depth_mm, direction, feature_id);
}

ProError BridgeThicken(ProSolid solid, int quilt_id, double thickness, int side, int *id)
{
    ProFeature created = {0};
    ProModelitem owner, quilt;
    ProQuilt handle;
    ProSelection target = NULL, source = NULL;
    ProReference reference = NULL;
    ProElement tree = NULL, element;
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions deletion[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProErrorlist errors = {0};
    ProMassProperty before, after;
    ProMdlsubtype subtype;
    ProError status;
    if (!solid || !id || side < -1 || side > 1 || !_finite(thickness) || thickness <= 0) return PRO_TK_BAD_INPUTS;
    BridgeSetStage("select_part_quilt_to_thicken");
    TRY(ProMdlSubtypeGet((ProMdl)solid, &subtype));
    if (subtype == PROMDLSTYPE_PART_SHEETMETAL) return PRO_TK_INVALID_TYPE;
    TRY(ProSolidMassPropertyGet(solid, NULL, &before));
    TRY(ProQuiltInit(solid, quilt_id, &handle));
    TRY(ProModelitemInit((ProMdl)solid, quilt_id, PRO_QUILT, &quilt));
    TRY(ProSelectionAlloc(NULL, &quilt, &source));
    TRY(ProSelectionToReference(source, &reference));
    TRY(ProMdlToModelitem((ProMdl)solid, &owner));
    TRY(ProSelectionAlloc(NULL, &owner, &target));
    BridgeSetStage("define_native_thicken_feature");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(add_integer(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_PROTRUSION));
    TRY(add_integer(tree, PRO_E_FEATURE_FORM, PRO_USE_SURFS));
    TRY(add_integer(tree, PRO_E_FEAT_FORM_ALWAYS_THIN, PRO_THIN));
    TRY(add_compound(tree, PRO_E_STD_USEQLT_QLT, &element));
    TRY(ProElementReferenceSet(element, reference));
    TRY(add_integer(tree, PRO_E_STD_USEQLT_SIDE, side));
    TRY(add_compound(tree, PRO_E_THICKNESS, &element));
    TRY(ProElementDecimalsSet(element, 8));
    TRY(ProElementDoubleSet(element, thickness));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    BridgeSetStage("create_native_thicken_feature");
    TRY(ProFeatureWithoptionsCreate(target, tree, options, PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL, &created, &errors));
    BridgeSetStage("verify_thickened_volume");
    TRY(check_active_feature(&created));
    TRY(ProSolidMassPropertyGet(solid, NULL, &after));
    if (!_finite(after.volume) || !(after.volume > before.volume)) { status = PRO_TK_NOT_VALID; goto cleanup; }
    ReplyAdd(",\"volume_added_mm3\":%.17g", after.volume - before.volume);
    *id = created.id;
cleanup:
    if (status != PRO_TK_NO_ERROR && created.id > 0 &&
        ProFeatureDelete(solid, &created.id, 1, deletion, 1) != PRO_TK_NO_ERROR) {
        BridgeSetStage("thicken_rollback_failed");
        status = PRO_TK_GENERAL_ERROR;
    }
    if (options) ProArrayFree((ProArray *)&options);
    if (tree) ProElementFree(&tree);
    if (reference) ProReferenceFree(reference);
    if (source) ProSelectionFree(&source);
    if (target) ProSelectionFree(&target);
    return status;
}
