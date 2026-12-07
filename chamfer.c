#include <float.h>
#include <math.h>
#include <stdio.h>
#include <wchar.h>

#include <ProArray.h>
#include <ProChamfer.h>
#include <ProCrvcollection.h>
#include <ProDimension.h>
#include <ProEdge.h>
#include <ProElement.h>
#include <ProFeatType.h>
#include <ProModelitem.h>
#include <ProRound.h>
#include <ProSelection.h>

#include "bridge.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)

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

static ProError set_edge_collection(ProElement element, ProSolid solid, int edge_id)
{
    ProEdge edge;
    ProGeomitem item;
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProCollection collection = NULL;
    ProCrvcollinstr instruction = NULL;
    ProError status;

    TRY(ProEdgeInit(solid, edge_id, &edge));
    TRY(ProEdgeToGeomitem(solid, edge, &item));
    TRY(ProSelectionAlloc(NULL, &item, &selection));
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

typedef struct {
    ProDimension dimension;
    int count;
} ChamferDistance;

static ProError find_distance(ProDimension *dimension, ProError status, ProAppData data)
{
    ChamferDistance *distance = (ChamferDistance *)data;
    ProDimensiontype type;
    ProBoolean driving;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProDimensionTypeGet(dimension, &type);
    if (status != PRO_TK_NO_ERROR) return status;
    if (type != PRODIMTYPE_LINEAR && type != PRODIMTYPE_DIAMETER && type != PRODIMTYPE_RADIUS) {
        return PRO_TK_NO_ERROR;
    }
    status = ProDimensionIsDriving(dimension, &driving);
    if (status == PRO_TK_NO_ERROR && driving == PRO_B_TRUE) {
        distance->dimension = *dimension;
        ++distance->count;
    }
    return status;
}

static ProError verify_chamfer(ProFeature *feature, double distance_mm)
{
    ChamferDistance match = {0};
    ProFeattype type;
    ProFeatStatus state;
    ProBoolean incomplete;
    unsigned int flags;
    double value;
    ProName symbol;
    ProError status;

    BridgeSetStage("verify the native chamfer is active");
    TRY(ProFeatureTypeGet(feature, &type));
    TRY(ProFeatureIsIncomplete(feature, &incomplete));
    TRY(ProFeatureStatusGet(feature, &state));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    if (type != PRO_FEAT_CHAMFER || incomplete == PRO_B_TRUE || state != PRO_FEAT_ACTIVE ||
        (flags & (PRO_FEAT_STAT_FAILED | PRO_FEAT_STAT_UNREGENERATED | PRO_FEAT_STAT_CHILD_OF_FAILED))) {
        return PRO_TK_GENERAL_ERROR;
    }

    BridgeSetStage("verify the editable chamfer distance");
    TRY(ProFeatureDimensionVisit(feature, find_distance, NULL, &match));
    if (match.count != 1) return PRO_TK_GENERAL_ERROR;
    TRY(ProDimensionValueGet(&match.dimension, &value));
    if (!_finite(value) || value <= 0 || fabs(value - distance_mm) > distance_mm * 1e-8 + 1e-8) {
        return PRO_TK_GENERAL_ERROR;
    }
    if (swprintf_s(symbol, sizeof(symbol) / sizeof(*symbol), L"CHAMFER_DISTANCE_%d", feature->id) < 0) {
        return PRO_TK_GENERAL_ERROR;
    }
    TRY(ProDimensionSymbolSet(&match.dimension, symbol));

cleanup:
    return status;
}

ProError BridgeChamferCreate(ProSolid solid, int edge_id, double distance_mm, int *feature_id)
{
    ProElement tree = NULL;
    ProElement sets, set, references, edge_collection, sizes, size, leg, distance;
    ProSelection model = NULL;
    ProModelitem model_item;
    ProFeature created = {0};
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions delete_options[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProErrorlist errors = {0};
    ProError status, rollback;
    static char detail[128];

    BridgeSetStage("validate chamfer inputs");
    if (solid == NULL || feature_id == NULL || edge_id <= 0 ||
        !_finite(distance_mm) || distance_mm <= 0) return PRO_TK_BAD_INPUTS;
    *feature_id = 0;

    BridgeSetStage("define the equal-distance chamfer");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(add_integer(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_CHAMFER));
    TRY(add_element(tree, PRO_E_RNDCH_SETS, &sets));
    TRY(add_element(sets, PRO_E_RNDCH_SET, &set));
    TRY(add_integer(set, PRO_E_RNDCH_DIMENSIONAL_SCHEMA, PRO_CHM_D_X_D));
    TRY(add_integer(set, PRO_E_RNDCH_CHAMFER_SHAPE, PRO_CHM_OFFSET_SURFACE));
    TRY(add_element(set, PRO_E_RNDCH_REFERENCES, &references));
    TRY(add_element(references, PRO_E_STD_CURVE_COLLECTION_APPL, &edge_collection));
    BridgeSetStage("resolve the chamfer edge");
    TRY(set_edge_collection(edge_collection, solid, edge_id));
    BridgeSetStage("set the chamfer leg distance");
    TRY(add_element(set, PRO_E_RNDCH_RADII, &sizes));
    TRY(add_element(sizes, PRO_E_RNDCH_RADIUS, &size));
    TRY(add_element(size, PRO_E_RNDCH_LEG1, &leg));
    TRY(add_integer(leg, PRO_E_RNDCH_LEG_TYPE, PRO_ROUND_RADIUS_TYPE_VALUE));
    TRY(add_element(leg, PRO_E_RNDCH_LEG_VALUE, &distance));
    TRY(ProElementDoubleSet(distance, distance_mm));
    TRY(add_integer(tree, PRO_E_RNDCH_ATTACH_TYPE, PRO_ROUND_ATTACHED));

    BridgeSetStage("create the native edge chamfer");
    TRY(ProMdlToModelitem((ProMdl)solid, &model_item));
    TRY(ProSelectionAlloc(NULL, &model_item, &model));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    status = ProFeatureWithoptionsCreate(model, tree, options,
                                          PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL,
                                          &created, &errors);
    if (status != PRO_TK_NO_ERROR) {
        if (errors.error_number > 0 && errors.error_list != NULL) {
            sprintf_s(detail, sizeof(detail), "create the native edge chamfer [element %d, error %d]",
                      errors.error_list[0].err_item_id, errors.error_list[0].error);
            BridgeSetStage(detail);
        }
        goto cleanup;
    }
    TRY(verify_chamfer(&created, distance_mm));
    *feature_id = created.id;

cleanup:
    if (tree != NULL) ProElementFree(&tree);
    if (model != NULL) ProSelectionFree(&model);
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback = ProFeatureInit(solid, created.id, &created);
        if (rollback == PRO_TK_NO_ERROR) {
            rollback = ProFeatureDelete(solid, &created.id, 1, delete_options, 1);
        }
        if (rollback != PRO_TK_NO_ERROR && rollback != PRO_TK_NOT_EXIST) {
            BridgeSetStage("remove the failed chamfer");
            return rollback;
        }
    }
    return status;
}
