#include <float.h>
#include <math.h>
#include <stdio.h>
#include <wchar.h>

#include <ProArray.h>
#include <ProDimension.h>
#include <ProElement.h>
#include <ProElempath.h>
#include <ProExtrude.h>
#include <ProFeatForm.h>
#include <ProFeatType.h>
#include <ProModelitem.h>
#include <ProReference.h>
#include <ProSection.h>
#include <ProSelection.h>

#include "bridge.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)
#define CUT_REGEN_FLAGS (PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL)

static ProError add_element(ProElement parent, ProElemId id, ProElement *child)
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
    ProElement child;
    ProError status = add_element(parent, id, &child);
    if (status == PRO_TK_NO_ERROR) status = ProElementIntegerSet(child, value);
    return status;
}

static ProError check_active(ProFeature *feature)
{
    ProBoolean incomplete, visible;
    ProFeatStatus state;
    unsigned int flags;
    ProError status;

    TRY(ProFeatureVisibilityGet(feature, &visible));
    TRY(ProFeatureIsIncomplete(feature, &incomplete));
    TRY(ProFeatureStatusGet(feature, &state));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    if (visible != PRO_B_TRUE || incomplete == PRO_B_TRUE || state != PRO_FEAT_ACTIVE ||
        (flags & (PRO_FEAT_STAT_FAILED | PRO_FEAT_STAT_UNREGENERATED |
                  PRO_FEAT_STAT_CHILD_OF_FAILED | PRO_FEAT_STAT_CHILD_OF_EXT_FAILED))) {
        return PRO_TK_BAD_CONTEXT;
    }

cleanup:
    return status;
}

static ProError read_sketch_location(ProFeature *sketch, ProMatrix location)
{
    ProFeattype type;
    ProSectionShape shape;
    ProSection section = NULL;
    ProError status;

    TRY(ProFeatureTypeGet(sketch, &type));
    if (type != PRO_FEAT_CURVE) return PRO_TK_INVALID_TYPE;
    TRY(check_active(sketch));
    TRY(ProFeatureSectionCopy(sketch, 0, &section));
    TRY(ProSectionShapeGet(section, &shape));
    TRY(ProSectionLocationGet(section, location));
    if (shape != PRO_SECSHAPE_1_CLOSED_LOOP && shape != PRO_SECSHAPE_MULTI_CLOSED_LOOPS) {
        status = PRO_TK_BAD_INPUTS;
    }

cleanup:
    if (section != NULL) ProSectionFree(&section);
    return status;
}

static ProError define_cut(ProElement tree, ProFeature *sketch, int side, double depth_mm)
{
    ProElement section, linked_sketch, depth, from, to, depth_value, draft;
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProError status;

    TRY(add_integer(tree, PRO_E_FEATURE_FORM, PRO_EXTRUDE));
    TRY(add_integer(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE, PRO_EXT_FEAT_TYPE_SOLID));
    TRY(add_integer(tree, PRO_E_REMOVE_MATERIAL, PRO_EXT_MATERIAL_REMOVE));
    TRY(add_integer(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_EXT_FEAT_FORM_NO_THIN));
    TRY(ProSelectionAlloc(NULL, sketch, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    TRY(add_element(tree, PRO_E_STD_SECTION, &section));
    TRY(add_element(section, PRO_E_SEC_USE_SKETCH, &linked_sketch));
    TRY(ProElementReferenceSet(linked_sketch, reference));
    TRY(add_integer(tree, PRO_E_STD_DIRECTION, side));
    TRY(add_integer(tree, PRO_E_STD_MATRLSIDE, PRO_EXT_MATERIAL_SIDE_TWO));
    TRY(add_element(tree, PRO_E_STD_EXT_DEPTH, &depth));
    TRY(add_element(depth, PRO_E_EXT_DEPTH_FROM, &from));
    TRY(add_integer(from, PRO_E_EXT_DEPTH_FROM_TYPE, PRO_EXT_DEPTH_FROM_NONE));
    TRY(add_element(depth, PRO_E_EXT_DEPTH_TO, &to));
    TRY(add_integer(to, PRO_E_EXT_DEPTH_TO_TYPE, depth_mm > 0.0 ? PRO_EXT_DEPTH_TO_BLIND : PRO_EXT_DEPTH_TO_ALL));
    if (depth_mm > 0.0) {
        TRY(add_element(to, PRO_E_EXT_DEPTH_TO_VALUE, &depth_value));
        TRY(ProElementDecimalsSet(depth_value, 8));
        TRY(ProElementDoubleSet(depth_value, depth_mm));
    }
    TRY(add_element(tree, PRO_E_EXT_COMP_DRFT_ANG, &draft));
    TRY(add_integer(draft, PRO_E_EXT_DRFT_ANG, PRO_EXT_DRFT_ANG_NO_DRAFT));

cleanup:
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}

static ProError reverse_cut(ProFeature *feature, ProFeatureCreateOptions *options)
{
    ProElement tree = NULL, direction;
    ProElempath path = NULL;
    ProElempathItem item;
    ProErrorlist errors = {0};
    int side;
    ProError status;

    item.type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    item.path_item.elem_id = PRO_E_STD_DIRECTION;
    TRY(ProFeatureElemtreeExtract(feature, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &tree));
    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, &item, 1));
    TRY(ProElemtreeElementGet(tree, path, &direction));
    TRY(ProElementIntegerGet(direction, NULL, &side));
    if (side != PRO_EXT_CR_IN_SIDE_ONE && side != PRO_EXT_CR_IN_SIDE_TWO) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    TRY(ProElementIntegerSet(direction, -side));
    TRY(ProFeatureWithoptionsRedefine(NULL, feature, tree, options, CUT_REGEN_FLAGS, &errors));

cleanup:
    if (path != NULL) ProElempathFree(&path);
    if (tree != NULL) ProFeatureElemtreeFree(feature, tree);
    return status;
}

static double sketch_normal_offset(const double *point, ProMatrix location)
{
    double offset = 0.0;
    int component;

    for (component = 0; component < 3; ++component) {
        offset += (point[component] - location[3][component]) * location[2][component];
    }
    return offset;
}

static ProError measure_cut(ProSolid solid, ProFeature *feature, const ProMassProperty *before,
                            ProMatrix location, double *removed_mm3, double *removed_offset_mm)
{
    ProMassProperty after;
    ProFeattype type;
    ProError status;
    double after_offset;

    TRY(check_active(feature));
    TRY(ProFeatureTypeGet(feature, &type));
    if (type != PRO_FEAT_CUT) return PRO_TK_INVALID_TYPE;
    TRY(ProSolidMassPropertyGet(solid, NULL, &after));
    after_offset = sketch_normal_offset(after.center_of_gravity, location);
    if (!_finite(after.volume) || after.volume <= 0.0 || !_finite(after_offset)) {
        return PRO_TK_GENERAL_ERROR;
    }

    *removed_mm3 = before->volume - after.volume;
    *removed_offset_mm = 0.0;
    if (*removed_mm3 > 0.0) {
        double before_offset = sketch_normal_offset(before->center_of_gravity, location);
        *removed_offset_mm = (before->volume * before_offset - after.volume * after_offset) / *removed_mm3;
    }
    if (!_finite(*removed_offset_mm)) return PRO_TK_GENERAL_ERROR;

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

static ProError label_depth(ProSolid solid, ProFeature *feature, double depth_mm)
{
    ProElempath path = NULL;
    ProElempathItem items[3];
    ProDimension dimension;
    ProBoolean driving;
    ProName symbol;
    ProError status;
    double value;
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
    TRY(ProDimensionValueGet(&dimension, &value));
    if (driving != PRO_B_TRUE || !_finite(value) || fabs(value - depth_mm) > 1e-8 * (1.0 + depth_mm)) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    if (swprintf_s(symbol, sizeof(symbol) / sizeof(*symbol), L"CUT_DEPTH_%d", feature->id) < 0) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    TRY(ProDimensionSymbolSet(&dimension, symbol));

cleanup:
    if (path != NULL) ProElempathFree(&path);
    return status;
}

ProError BridgeExtrudeCutCreate(ProSolid solid, int sketch_id, double depth_mm,
                                BridgeExtrudeDirection direction, int *feature_id)
{
    ProFeature sketch, created = {0};
    ProMatrix location;
    ProMassProperty before;
    ProElement tree = NULL;
    ProModelitem model_item;
    ProSelection model = NULL;
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions delete_options[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProErrorlist errors = {0};
    ProError status, rollback;
    int side, normal_sign;
    double removed_mm3, removed_offset_mm;
    char detail[200];

    if (solid == NULL || sketch_id <= 0 || feature_id == NULL || !_finite(depth_mm) || depth_mm < 0.0)
        return PRO_TK_BAD_INPUTS;
    *feature_id = 0;

    BridgeSetStage("validate the closed standalone sketch for the cut");
    TRY(ProFeatureInit(solid, sketch_id, &sketch));
    TRY(read_sketch_location(&sketch, location));
    BridgeSetStage("resolve the cut direction from the sketch plane");
    TRY(BridgeResolveExtrudeDirection(location, direction, &normal_sign));
    side = normal_sign > 0 ? PRO_EXT_CR_IN_SIDE_ONE : PRO_EXT_CR_IN_SIDE_TWO;

    BridgeSetStage("measure the existing solid before the cut");
    TRY(ProSolidMassPropertyGet(solid, NULL, &before));
    if (!_finite(before.volume) || before.volume <= 0.0 ||
        !_finite(sketch_normal_offset(before.center_of_gravity, location))) {
        return PRO_TK_BAD_CONTEXT;
    }

    BridgeSetStage("define the cut and link the external sketch");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(define_cut(tree, &sketch, side, depth_mm));
    TRY(ProMdlToModelitem((ProMdl)solid, &model_item));
    TRY(ProSelectionAlloc(NULL, &model_item, &model));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;

    BridgeSetStage("create the linked native cut");
    status = ProFeatureWithoptionsCreate(model, tree, options, CUT_REGEN_FLAGS, &created, &errors);
    if (status != PRO_TK_NO_ERROR) {
        if (errors.error_number > 0 && errors.error_list != NULL) {
            sprintf_s(detail, sizeof(detail), "create the linked native cut [element %d, error %d]",
                      errors.error_list[0].err_item_id, errors.error_list[0].error);
            BridgeSetStage(detail);
        }
        goto cleanup;
    }

    BridgeSetStage("measure the cut's removed material and direction");
    TRY(measure_cut(solid, &created, &before, location, &removed_mm3, &removed_offset_mm));
    if (removed_mm3 <= 0.0 || removed_offset_mm * normal_sign <= 0.0) {
        BridgeSetStage("correct the Creo cut direction");
        TRY(reverse_cut(&created, options));
        BridgeSetStage("measure the corrected cut's removed material and direction");
        TRY(measure_cut(solid, &created, &before, location, &removed_mm3, &removed_offset_mm));
    }
    if (removed_mm3 <= 0.0 || removed_offset_mm * normal_sign <= 0.0 ||
        (depth_mm > 0.0 && fabs(removed_offset_mm) > depth_mm + 1e-6 * (1.0 + depth_mm))) {
        sprintf_s(detail, sizeof(detail), "verify material removed in the requested cut direction [volume %.9g mm3, normal offset %.9g mm]",
                  removed_mm3, removed_offset_mm);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }

    BridgeSetStage("verify the cut still links to the standalone sketch");
    TRY(verify_sketch_parent(&created, sketch_id));
    if (depth_mm > 0.0) {
        BridgeSetStage("verify and name the driving cut depth");
        TRY(label_depth(solid, &created, depth_mm));
    }
    *feature_id = created.id;

cleanup:
    if (tree != NULL) ProElementFree(&tree);
    if (model != NULL) ProSelectionFree(&model);
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback = ProFeatureInit(solid, created.id, &created);
        if (rollback == PRO_TK_NO_ERROR) rollback = ProFeatureDelete(solid, &created.id, 1, delete_options, 1);
        if (rollback != PRO_TK_NO_ERROR && rollback != PRO_TK_NOT_EXIST) {
            BridgeSetStage("remove the failed linked cut");
            return rollback;
        }
    }
    return status;
}
