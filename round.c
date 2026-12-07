#include <float.h>
#include <math.h>
#include <stdio.h>
#include <wchar.h>

#include <ProArray.h>
#include <ProCrvcollection.h>
#include <ProDimension.h>
#include <ProEdge.h>
#include <ProElement.h>
#include <ProFeatType.h>
#include <ProModelitem.h>
#include <ProRound.h>
#include <ProSelection.h>
#include <ProSurface.h>

#include "bridge.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)

typedef struct {
    ProDimension dimension;
    int count;
} RoundRadius;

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

static ProError find_round_face(ProGeomitem *item, ProError status, ProAppData data)
{
    int *found = (int *)data;
    ProSurface surface;
    double area;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProGeomitemToSurface(item, &surface) == PRO_TK_NO_ERROR &&
        ProSurfaceAreaEval(surface, &area) == PRO_TK_NO_ERROR && _finite(area) && area > 0.0) {
        *found = 1;
    }
    return PRO_TK_NO_ERROR;
}

static ProError find_radius(ProDimension *dimension, ProError status, ProAppData data)
{
    RoundRadius *radius = (RoundRadius *)data;
    ProDimensiontype type;
    ProBoolean driving;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProDimensionTypeGet(dimension, &type);
    if (status != PRO_TK_NO_ERROR || (type != PRODIMTYPE_RADIUS && type != PRODIMTYPE_LINEAR)) return status;
    status = ProDimensionIsDriving(dimension, &driving);
    if (status == PRO_TK_NO_ERROR && driving == PRO_B_TRUE) {
        radius->dimension = *dimension;
        ++radius->count;
    }
    return status;
}

static ProError verify_round(ProFeature *feature, double radius_mm)
{
    RoundRadius match = {0};
    ProFeattype type;
    ProFeatStatus state;
    ProBoolean incomplete;
    unsigned int flags;
    int has_face = 0;
    double value;
    ProName symbol;
    ProError status;

    BridgeSetStage("verify the native round is active");
    TRY(ProFeatureTypeGet(feature, &type));
    TRY(ProFeatureIsIncomplete(feature, &incomplete));
    TRY(ProFeatureStatusGet(feature, &state));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    if (type != PRO_FEAT_ROUND || incomplete == PRO_B_TRUE || state != PRO_FEAT_ACTIVE ||
        (flags & (PRO_FEAT_STAT_FAILED | PRO_FEAT_STAT_UNREGENERATED |
                  PRO_FEAT_STAT_CHILD_OF_FAILED | PRO_FEAT_STAT_CHILD_OF_EXT_FAILED))) {
        return PRO_TK_GENERAL_ERROR;
    }

    BridgeSetStage("verify the round generated a face");
    TRY(ProFeatureGeomitemVisit(feature, PRO_SURFACE, find_round_face, NULL, &has_face));
    if (!has_face) return PRO_TK_E_NOT_FOUND;

    BridgeSetStage("verify the editable round radius");
    TRY(ProFeatureDimensionVisit(feature, find_radius, NULL, &match));
    if (match.count != 1) return PRO_TK_GENERAL_ERROR;
    TRY(ProDimensionValueGet(&match.dimension, &value));
    if (!_finite(value) || fabs(value - radius_mm) > 1e-8 * (1.0 + radius_mm)) {
        return PRO_TK_GENERAL_ERROR;
    }
    if (swprintf_s(symbol, sizeof(symbol) / sizeof(*symbol), L"ROUND_RADIUS_%d", feature->id) < 0) {
        return PRO_TK_GENERAL_ERROR;
    }
    TRY(ProDimensionSymbolSet(&match.dimension, symbol));

cleanup:
    return status;
}

ProError BridgeRoundCreate(ProSolid solid, int edge_id, double radius_mm, int *feature_id)
{
    ProElement tree = NULL;
    ProElement sets, set, conic, references, collection, spine, radii, radius, leg, value, transitions;
    ProSelection model = NULL;
    ProModelitem model_item;
    ProFeature created = {0};
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions delete_options[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProErrorlist errors = {0};
    ProError status, rollback;
    char detail[128];

    BridgeSetStage("validate round inputs");
    if (solid == NULL || feature_id == NULL || edge_id <= 0 ||
        !_finite(radius_mm) || radius_mm <= 0.0) return PRO_TK_BAD_INPUTS;
    *feature_id = 0;

    BridgeSetStage("define the constant-radius round");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(add_integer(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_ROUND));
    TRY(add_element(tree, PRO_E_RNDCH_SETS, &sets));
    TRY(add_element(sets, PRO_E_RNDCH_SET, &set));
    TRY(add_integer(set, PRO_E_RNDCH_SHAPE_OPTIONS, PRO_ROUND_TYPE_CONSTANT));
    TRY(add_element(set, PRO_E_RNDCH_COMPOUND_CONIC, &conic));
    TRY(add_integer(conic, PRO_E_RNDCH_CONIC_TYPE, PRO_ROUND_CONIC_DISABLE));
    TRY(add_element(set, PRO_E_RNDCH_REFERENCES, &references));
    TRY(add_integer(references, PRO_E_RNDCH_REFERENCE_TYPE, PRO_ROUND_REF_EDGE));
    TRY(add_element(references, PRO_E_STD_CURVE_COLLECTION_APPL, &collection));
    BridgeSetStage("resolve the round edge");
    TRY(set_edge_collection(collection, solid, edge_id));

    BridgeSetStage("set the rolling-ball radius and attachment");
    TRY(add_element(set, PRO_E_RNDCH_COMPOUND_SPINE, &spine));
    TRY(add_integer(spine, PRO_E_RNDCH_BALL_SPINE, PRO_ROUND_ROLLING_BALL));
    TRY(add_integer(set, PRO_E_RNDCH_AUTO_CONTINUE, PRO_ROUND_AUTO_CONT_DISABLE));
    TRY(add_element(set, PRO_E_RNDCH_RADII, &radii));
    TRY(add_element(radii, PRO_E_RNDCH_RADIUS, &radius));
    TRY(add_element(radius, PRO_E_RNDCH_LEG1, &leg));
    TRY(add_integer(leg, PRO_E_RNDCH_LEG_TYPE, PRO_ROUND_RADIUS_TYPE_VALUE));
    TRY(add_element(leg, PRO_E_RNDCH_LEG_VALUE, &value));
    TRY(ProElementDecimalsSet(value, 8));
    TRY(ProElementDoubleSet(value, radius_mm));
    TRY(add_integer(tree, PRO_E_RNDCH_ATTACH_TYPE, PRO_ROUND_ATTACHED));
    TRY(add_element(tree, PRO_E_RNDCH_TRANSITIONS, &transitions));

    BridgeSetStage("create the native edge round");
    TRY(ProMdlToModelitem((ProMdl)solid, &model_item));
    TRY(ProSelectionAlloc(NULL, &model_item, &model));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    status = ProFeatureWithoptionsCreate(model, tree, options,
                                         PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL,
                                         &created, &errors);
    if (status != PRO_TK_NO_ERROR) {
        if (errors.error_number > 0 && errors.error_list != NULL) {
            sprintf_s(detail, sizeof(detail), "create the native edge round [element %d, error %d]",
                      errors.error_list[0].err_item_id, errors.error_list[0].error);
            BridgeSetStage(detail);
        }
        goto cleanup;
    }
    TRY(verify_round(&created, radius_mm));
    *feature_id = created.id;

cleanup:
    if (tree != NULL) ProElementFree(&tree);
    if (model != NULL) ProSelectionFree(&model);
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback = ProFeatureInit(solid, created.id, &created);
        if (rollback == PRO_TK_NO_ERROR) rollback = ProFeatureDelete(solid, &created.id, 1, delete_options, 1);
        if (rollback != PRO_TK_NO_ERROR && rollback != PRO_TK_NOT_EXIST) {
            BridgeSetStage("remove the failed edge round");
            return rollback;
        }
    }
    return status;
}
