#include <float.h>
#include <math.h>
#include <stdio.h>
#include <wchar.h>

#include "bridge.h"

#include <ProArray.h>
#include <ProDimension.h>
#include <ProElemId.h>
#include <ProElement.h>
#include <ProExtrude.h>
#include <ProFeatForm.h>
#include <ProFeatType.h>
#include <ProMdl.h>
#include <ProModelitem.h>
#include <ProReference.h>
#include <ProSection.h>
#include <ProSelection.h>
#include <ProSheetmetal.h>

#define TRY(call) if ((status = (call)) != PRO_TK_NO_ERROR) goto cleanup

typedef struct SheetFaces {
    ProPart part;
    int count;
    int driving_face;
    int offset_face;
} SheetFaces;

static ProError visit_sheet_face(ProSurface surface, ProError status, ProAppData data)
{
    SheetFaces *faces = (SheetFaces *)data;
    ProSmtSurfType type;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSmtSurfaceTypeGet(faces->part, surface, &type);
    if (status != PRO_TK_NO_ERROR) return status;

    ++faces->count;
    if (type == PRO_SMT_SURF_FACE) faces->driving_face = 1;
    if (type == PRO_SMT_SURF_OFFSET) faces->offset_face = 1;
    return PRO_TK_NO_ERROR;
}

static ProError add_integer(ProElement tree, ProElemId id, int value)
{
    ProElement element = NULL;
    ProError status;

    TRY(ProElementAlloc(id, &element));
    TRY(ProElementIntegerSet(element, value));
    TRY(ProElemtreeElementAdd(tree, NULL, element));
    return PRO_TK_NO_ERROR;

cleanup:
    if (element != NULL) ProElementFree(&element);
    return status;
}

static ProError define_wall(ProElement tree, ProFeature *sketch, int direction, double thickness_mm)
{
    ProElement section = NULL, element = NULL;
    ProSelection sketch_selection = NULL;
    ProReference sketch_reference = NULL;
    ProError status;

    TRY(add_integer(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_DATUM_SURF));
    TRY(add_integer(tree, PRO_E_FEATURE_FORM, PRO_FLAT));
    TRY(add_integer(tree, PRO_E_IS_UNATTACHED_WALL, PRO_B_TRUE));
    TRY(add_integer(tree, PRO_E_STD_DIRECTION, direction));
    TRY(add_integer(tree, PRO_E_STD_SMT_SWAP_DRV_SIDE, PRO_B_FALSE));
    TRY(ProElementAlloc(PRO_E_STD_SMT_THICKNESS, &element));
    TRY(ProElementDecimalsSet(element, 8));
    TRY(ProElementDoubleSet(element, thickness_mm));
    TRY(ProElemtreeElementAdd(tree, NULL, element));
    element = NULL;

    TRY(ProSelectionAlloc(NULL, sketch, &sketch_selection));
    TRY(ProSelectionToReference(sketch_selection, &sketch_reference));
    TRY(ProElementAlloc(PRO_E_STD_SECTION, &section));
    TRY(ProElementAlloc(PRO_E_SEC_USE_SKETCH, &element));
    TRY(ProElementReferenceSet(element, sketch_reference));
    TRY(ProElemtreeElementAdd(section, NULL, element));
    element = NULL;
    TRY(ProElemtreeElementAdd(tree, NULL, section));
    section = NULL;

cleanup:
    if (element != NULL) ProElementFree(&element);
    if (section != NULL) ProElementFree(&section);
    if (sketch_reference != NULL) ProReferenceFree(sketch_reference);
    if (sketch_selection != NULL) ProSelectionFree(&sketch_selection);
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

static ProError check_sketch_parent(ProFeature *feature, int sketch_id)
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

ProError BridgeSheetBaseCreate(ProSolid solid, int sketch_id, double thickness_mm, int *feature_id)
{
    ProFeature sketch, created = { 0 };
    ProMdlsubtype subtype;
    ProFeattype sketch_type;
    ProSection sketch_section = NULL;
    ProSectionShape sketch_shape;
    ProMatrix sketch_location;
    ProModelitem model_item;
    ProSelection placement = NULL;
    ProElement tree = NULL;
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions delete_options[] = { PRO_FEAT_DELETE_NO_OPTS };
    ProErrorlist errors = { 0 };
    ProError status, rollback;
    SheetFaces faces = { 0 };
    ProDimension thickness;
    ProBoolean driving;
    ProName symbol;
    static char detail[160];
    double actual_thickness;
    int direction;

    if (solid == NULL || feature_id == NULL || sketch_id <= 0 ||
        !_finite(thickness_mm) || thickness_mm <= 0.0) return PRO_TK_BAD_INPUTS;

    BridgeSetStage("validate a sheet metal part with no existing solid faces");
    TRY(ProMdlSubtypeGet((ProMdl)solid, &subtype));
    if (subtype != PROMDLSTYPE_PART_SHEETMETAL) return PRO_TK_BAD_CONTEXT;
    faces.part = (ProPart)solid;
    status = ProSolidSurfaceVisit(solid, visit_sheet_face, NULL, &faces);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
    if (faces.count != 0) return PRO_TK_BAD_CONTEXT;

    BridgeSetStage("validate the active closed XY sketch for the first wall");
    TRY(ProFeatureInit(solid, sketch_id, &sketch));
    TRY(ProFeatureTypeGet(&sketch, &sketch_type));
    if (sketch_type != PRO_FEAT_CURVE) return PRO_TK_INVALID_TYPE;
    TRY(check_active_feature(&sketch));
    TRY(ProFeatureSectionCopy(&sketch, 0, &sketch_section));
    TRY(ProSectionShapeGet(sketch_section, &sketch_shape));
    TRY(ProSectionLocationGet(sketch_section, sketch_location));
    if (sketch_shape != PRO_SECSHAPE_1_CLOSED_LOOP ||
        fabs(sketch_location[2][2]) < 1.0 - 1e-9 || fabs(sketch_location[3][2]) > 1e-6) {
        status = PRO_TK_BAD_INPUTS;
        goto cleanup;
    }
    direction = sketch_location[2][2] > 0.0 ? PRO_EXT_CR_IN_SIDE_ONE : PRO_EXT_CR_IN_SIDE_TWO;

    BridgeSetStage("define the first planar wall and link its external sketch");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(define_wall(tree, &sketch, direction, thickness_mm));
    TRY(ProMdlToModelitem((ProMdl)solid, &model_item));
    TRY(ProSelectionAlloc(NULL, &model_item, &placement));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;

    BridgeSetStage("create the native sheet metal planar wall");
    status = ProFeatureWithoptionsCreate(placement, tree, options, PRO_REGEN_NO_FLAGS, &created, &errors);
    if (status != PRO_TK_NO_ERROR) {
        if (errors.error_number > 0 && errors.error_list != NULL) {
            sprintf_s(detail, sizeof(detail), "create the native sheet metal planar wall [element %d, error %d]",
                      errors.error_list[0].err_item_id, errors.error_list[0].error);
            BridgeSetStage(detail);
        }
        goto cleanup;
    }

    BridgeSetStage("verify the visible planar wall and its sketch dependency");
    TRY(check_active_feature(&created));
    TRY(check_sketch_parent(&created, sketch_id));
    TRY(ProSolidSurfaceVisit(solid, visit_sheet_face, NULL, &faces));
    if (!faces.driving_face || !faces.offset_face) {
        status = PRO_TK_BAD_CONTEXT;
        goto cleanup;
    }

    BridgeSetStage("verify the native sheet metal thickness dimension");
    TRY(ProSmtPartThicknessGet((ProPart)solid, &thickness));
    TRY(ProDimensionValueGet(&thickness, &actual_thickness));
    TRY(ProDimensionIsDriving(&thickness, &driving));
    if (!_finite(actual_thickness) || driving != PRO_B_TRUE ||
        fabs(actual_thickness - thickness_mm) > 1e-6 * (1.0 + thickness_mm)) {
        sprintf_s(detail, sizeof(detail), "verify the native sheet metal thickness [actual %.9g mm, driving %d]",
                  actual_thickness, (int)driving);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    if (swprintf_s(symbol, sizeof(symbol) / sizeof(symbol[0]), L"SHEET_THICKNESS_%d", created.id) > 0) {
        ProDimensionSymbolSet(&thickness, symbol);
    }
    *feature_id = created.id;

cleanup:
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback = ProFeatureDelete(solid, &created.id, 1, delete_options, 1);
        if (rollback != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove failed sheet metal planar wall");
            status = rollback;
        }
    }
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (placement != NULL) ProSelectionFree(&placement);
    if (tree != NULL) ProElementFree(&tree);
    if (sketch_section != NULL) ProSectionFree(&sketch_section);
    return status;
}
