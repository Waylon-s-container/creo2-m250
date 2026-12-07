#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <wchar.h>

#include <ProArray.h>
#include <ProContour.h>
#include <ProDimension.h>
#include <ProEdge.h>
#include <ProElement.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProMdl.h>
#include <ProMdlUnits.h>
#include <ProModelitem.h>
#include <ProReference.h>
#include <ProRegularUnbend.h>
#include <ProSection.h>
#include <ProSecdim.h>
#include <ProSheetmetal.h>
#include <ProSmtFlatWall.h>
#include <ProStdSection.h>
#include <ProSurface.h>

#include "bridge.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)

typedef struct {
    double height;
    double angle;
    double radius;
} FlangeDimensions;

static ProError AddCompound(ProElement parent, ProElemId id, ProElement *child)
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
    ProError status = AddCompound(parent, id, &child);
    return status == PRO_TK_NO_ERROR ? ProElementIntegerSet(child, value) : status;
}

static ProError AddDouble(ProElement parent, ProElemId id, double value)
{
    ProElement child;
    ProError status = AddCompound(parent, id, &child);
    return status == PRO_TK_NO_ERROR ? ProElementDoubleSet(child, value) : status;
}

static ProError AddBoolean(ProElement parent, ProElemId id, ProBoolean value)
{
    ProElement child;
    ProError status = AddCompound(parent, id, &child);
    return status == PRO_TK_NO_ERROR ? ProElementBooleanSet(child, value) : status;
}

static ProError AddReference(ProElement parent, ProElemId id, ProReference reference)
{
    ProElement child;
    ProError status = AddCompound(parent, id, &child);
    return status == PRO_TK_NO_ERROR ? ProElementReferenceSet(child, reference) : status;
}

static ProError CheckSheetPart(ProSolid solid)
{
    ProMdlsubtype subtype;
    ProError status = ProMdlSubtypeGet((ProMdl)solid, &subtype);
    if (status != PRO_TK_NO_ERROR) return status;
    return subtype == PROMDLSTYPE_PART_SHEETMETAL ? PRO_TK_NO_ERROR : PRO_TK_BAD_CONTEXT;
}

static ProError MillimetreScale(ProSolid solid, double *scale)
{
    ProUnitsystem system;
    ProUnititem millimetre, model_unit;
    ProUnitConversion conversion;
    ProError status;

    TRY(ProMdlPrincipalunitsystemGet((ProMdl)solid, &system));
    TRY(ProUnitsystemUnitGet(&system, PRO_UNITTYPE_LENGTH, &model_unit));
    TRY(ProUnitInit((ProMdl)solid, L"mm", &millimetre));
    TRY(ProUnitConversionCalculate(&millimetre, &model_unit, &conversion));
    *scale = conversion.scale;
cleanup:
    return status;
}

static ProError CheckPlanarSheetFace(ProSolid solid, ProSurface face)
{
    ProSrftype surface_type;
    ProSmtSurfType sheet_type;
    ProError status;

    if (face == NULL) return PRO_TK_INVALID_ITEM;
    TRY(ProSurfaceTypeGet(face, &surface_type));
    if (surface_type != PRO_SRF_PLANE) return PRO_TK_INVALID_ITEM;
    TRY(ProSmtSurfaceTypeGet((ProPart)solid, face, &sheet_type));
    if (sheet_type != PRO_SMT_SURF_FACE && sheet_type != PRO_SMT_SURF_OFFSET) return PRO_TK_INVALID_ITEM;
cleanup:
    return status;
}

typedef struct {
    ProSurface face;
    int edge_id;
} OuterEdgeLookup;

static ProError FindContourEdge(ProEdge edge, ProError status, ProAppData data)
{
    const OuterEdgeLookup *lookup = (const OuterEdgeLookup *)data;
    int edge_id;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProEdgeIdGet(edge, &edge_id);
    if (status != PRO_TK_NO_ERROR) return status;
    return edge_id == lookup->edge_id ? PRO_TK_E_FOUND : PRO_TK_NO_ERROR;
}

static ProError FindExternalContourEdge(ProContour contour, ProError status, ProAppData data)
{
    const OuterEdgeLookup *lookup = (const OuterEdgeLookup *)data;
    ProContourTraversal traversal;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProContourTraversalGet(contour, &traversal);
    if (status != PRO_TK_NO_ERROR || traversal != PRO_CONTOUR_TRAV_EXTERNAL) return status;
    return ProContourEdgeVisit(lookup->face, contour, FindContourEdge, NULL, data);
}

static ProError AttachmentEdgeItem(ProSolid solid, int edge_id, ProGeomitem *item)
{
    ProEdge edge, neighbor_first, neighbor_second;
    ProSurface first, second, side;
    ProSmtSurfType side_type;
    ProEnttype edge_type;
    OuterEdgeLookup lookup;
    ProError status;

    TRY(ProEdgeInit(solid, edge_id, &edge));
    TRY(ProEdgeTypeGet(edge, &edge_type));
    if (edge_type != PRO_ENT_LINE) return PRO_TK_INVALID_ITEM;
    TRY(ProEdgeNeighborsGet(edge, &neighbor_first, &neighbor_second, &first, &second));
    if (CheckPlanarSheetFace(solid, first) == PRO_TK_NO_ERROR) {
        lookup.face = first;
        side = second;
    } else {
        TRY(CheckPlanarSheetFace(solid, second));
        lookup.face = second;
        side = first;
    }
    if (side == NULL) return PRO_TK_INVALID_ITEM;
    BridgeSetStage("verify the flange edge borders a sheet thickness face");
    TRY(ProSmtSurfaceTypeGet((ProPart)solid, side, &side_type));
    if (side_type != PRO_SMT_SURF_SIDE) return PRO_TK_INVALID_ITEM;
    lookup.edge_id = edge_id;
    BridgeSetStage("verify the flange edge is on the outer sheet contour");
    status = ProSurfaceContourVisit(lookup.face, FindExternalContourEdge, NULL, &lookup);
    if (status == PRO_TK_NO_ERROR || status == PRO_TK_E_NOT_FOUND) return PRO_TK_INVALID_ITEM;
    if (status != PRO_TK_E_FOUND) return status;
    return ProEdgeToGeomitem(solid, edge, item);
cleanup:
    return status;
}

static ProError ReadRectangleSection(ProSection *section)
{
    ProPath root, path;
    DWORD length;
    wchar_t *separator;
    int component;

    length = GetEnvironmentVariableW(L"PRO_DIRECTORY", root, PRO_PATH_SIZE);
    if (length > 0 && length < PRO_PATH_SIZE &&
        swprintf_s(path, PRO_PATH_SIZE, L"%ls\\text\\smt\\flat_shapes\\rect_flat_wall.sec", root) > 0 &&
        GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
        return ProMdlLoad(path, PRO_MDL_UNUSED, PRO_B_FALSE, (ProMdl *)section);
    }

    length = GetModuleFileNameW(NULL, root, PRO_PATH_SIZE);
    if (length == 0 || length >= PRO_PATH_SIZE) return PRO_TK_INVALID_DIR;
    for (component = 0; component < 3; ++component) {
        separator = wcsrchr(root, L'\\');
        if (separator == NULL) return PRO_TK_INVALID_DIR;
        *separator = L'\0';
    }
    if (swprintf_s(path, PRO_PATH_SIZE, L"%ls\\text\\smt\\flat_shapes\\rect_flat_wall.sec", root) < 0) {
        return PRO_TK_INVALID_DIR;
    }
    return ProMdlLoad(path, PRO_MDL_UNUSED, PRO_B_FALSE, (ProMdl *)section);
}

static ProError FindFlangeHeightDimension(ProFeature *feature, ProDimension *height)
{
    const int height_dimension = 0;
    ProSection section = NULL;
    ProIntlist section_ids = NULL, solid_ids = NULL;
    ProSecdimType section_type;
    ProDimensiontype model_type;
    ProBoolean driving;
    ProError status;
    int count, index, model_id = -1;

    BridgeSetStage("copy the attached flange section [ProFeatureSectionCopy]");
    TRY(ProFeatureSectionCopy(feature, 0, &section));
    BridgeSetStage("identify the attached rectangle height [ProSecdimTypeGet, dimension 0]");
    TRY(ProSecdimTypeGet(section, height_dimension, &section_type));
    if (section_type != PRO_TK_DIM_LINE) {
        status = PRO_TK_INVALID_ITEM;
        goto cleanup;
    }
    BridgeSetStage("map the attached rectangle height [ProSectionDimensionIdsGet, dimension 0]");
    TRY(ProSectionDimensionIdsGet(section, &section_ids, &solid_ids, &count));
    for (index = 0; index < count; ++index) {
        if (section_ids[index] != height_dimension) continue;
        if (model_id >= 0) {
            status = PRO_TK_INVALID_ITEM;
            goto cleanup;
        }
        model_id = solid_ids[index];
    }
    if (model_id < 0) {
        status = PRO_TK_E_NOT_FOUND;
        goto cleanup;
    }

    BridgeSetStage("initialize the driving flange height [ProModelitemInit]");
    TRY(ProModelitemInit(feature->owner, model_id, PRO_DIMENSION, height));
    BridgeSetStage("verify the driving flange height type [ProDimensionTypeGet]");
    TRY(ProDimensionTypeGet(height, &model_type));
    BridgeSetStage("verify that the flange height is driving [ProDimensionIsDriving]");
    TRY(ProDimensionIsDriving(height, &driving));
    if (!driving || model_type != PRODIMTYPE_LINEAR) status = PRO_TK_INVALID_ITEM;

cleanup:
    if (section_ids != NULL) ProArrayFree((ProArray *)&section_ids);
    if (solid_ids != NULL) ProArrayFree((ProArray *)&solid_ids);
    if (section != NULL) ProSectionFree(&section);
    return status;
}

static ProError SetFlangeHeight(ProSolid solid, ProFeature *feature, double height)
{
    static char detail[200];
    ProName symbol;
    ProDimension dimension;
    ProSolidRegenerationStatus regeneration;
    ProError status;
    double previous, actual, tolerance = height * 1.0e-8 + 1.0e-10;

    TRY(FindFlangeHeightDimension(feature, &dimension));
    BridgeSetStage("read the driving flange height [ProDimensionValueGet]");
    TRY(ProDimensionValueGet(&dimension, &previous));
    if (fabs(previous - height) > tolerance) {
        sprintf_s(detail, sizeof(detail), "set driving flange height %d from %.9g to %.9g [ProDimensionValueSet]",
                  dimension.id, previous, height);
        BridgeSetStage(detail);
        TRY(ProDimensionValueSet(&dimension, height));
        BridgeSetStage("regenerate the flange with its requested height [ProSolidRegenerate]");
        TRY(ProSolidRegenerate(solid, PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL));
        BridgeSetStage("verify flange height regeneration [ProSolidRegenerationstatusGet]");
        TRY(ProSolidRegenerationstatusGet(solid, &regeneration));
        if (regeneration == PRO_SOLID_FAILED_REGENERATION || regeneration == PRO_SOLID_CONNECT_FAILED) {
            return PRO_TK_GENERAL_ERROR;
        }
    }

    BridgeSetStage("re-read the regenerated flange height [ProDimensionValueGet]");
    TRY(ProDimensionValueGet(&dimension, &actual));
    if (!_finite(actual) || fabs(actual - height) > tolerance) {
        sprintf_s(detail, sizeof(detail), "verify driving flange height %d [expected %.9g, actual %.9g]",
                  dimension.id, height, actual);
        BridgeSetStage(detail);
        return PRO_TK_GENERAL_ERROR;
    }
    BridgeSetStage("label the driving flange height [ProDimensionSymbolSet]");
    if (swprintf_s(symbol, PRO_NAME_SIZE, L"SHEET_FLANGE_HEIGHT_%d", feature->id) < 0) return PRO_TK_GENERAL_ERROR;
    status = ProDimensionSymbolSet(&dimension, symbol);
    if (status == PRO_TK_NO_CHANGE) status = PRO_TK_NO_ERROR;
cleanup:
    return status;
}

typedef struct {
    ProDimension dimension;
    int count;
} BendDimensionMatch;

typedef struct {
    const int *section_ids;
    int section_count;
    double expected_radius;
    BendDimensionMatch angle;
    BendDimensionMatch radius;
    BendDimensionMatch linear;
} BendDimensionLookup;

static int DimensionValueMatches(double value, double expected)
{
    return _finite(value) && fabs(value - expected) <= expected * 1.0e-8 + 1.0e-10;
}

static ProError FindBendDimensions(ProDimension *dimension, ProError status, ProAppData data)
{
    BendDimensionLookup *lookup = (BendDimensionLookup *)data;
    BendDimensionMatch *match;
    ProDimensiontype type;
    ProBoolean driving;
    double value;
    int index;

    if (status != PRO_TK_NO_ERROR) return status;
    for (index = 0; index < lookup->section_count; ++index) {
        if (dimension->id == lookup->section_ids[index]) return PRO_TK_NO_ERROR;
    }
    status = ProDimensionIsDriving(dimension, &driving);
    if (status != PRO_TK_NO_ERROR || !driving) return status;
    status = ProDimensionTypeGet(dimension, &type);
    if (status != PRO_TK_NO_ERROR) return status;
    switch (type) {
    case PRODIMTYPE_ANGLE: match = &lookup->angle; break;
    case PRODIMTYPE_RADIUS: match = &lookup->radius; break;
    case PRODIMTYPE_LINEAR:
        status = ProDimensionValueGet(dimension, &value);
        if (status != PRO_TK_NO_ERROR || !DimensionValueMatches(value, lookup->expected_radius)) return status;
        match = &lookup->linear;
        break;
    default: return PRO_TK_NO_ERROR;
    }
    match->dimension = *dimension;
    ++match->count;
    return PRO_TK_NO_ERROR;
}

static ProError LabelBendDimension(BendDimensionMatch *match, int feature_id, double expected,
                                   const wchar_t *prefix)
{
    static char detail[200];
    ProName symbol;
    ProError status;
    double actual;

    if (match->count != 1) return PRO_TK_NO_ERROR;
    BridgeSetStage("read the regenerated bend dimension [ProDimensionValueGet]");
    status = ProDimensionValueGet(&match->dimension, &actual);
    if (status != PRO_TK_NO_ERROR) return status;
    if (!DimensionValueMatches(actual, expected)) {
        sprintf_s(detail, sizeof(detail), "verify bend dimension %d [expected %.9g, actual %.9g]",
                  match->dimension.id, expected, actual);
        BridgeSetStage(detail);
        return PRO_TK_GENERAL_ERROR;
    }
    BridgeSetStage("label the driving bend dimension [ProDimensionSymbolSet]");
    if (swprintf_s(symbol, PRO_NAME_SIZE, L"%ls_%d", prefix, feature_id) < 0) return PRO_TK_GENERAL_ERROR;
    status = ProDimensionSymbolSet(&match->dimension, symbol);
    return status == PRO_TK_NO_CHANGE ? PRO_TK_NO_ERROR : status;
}

static ProError LabelBendDimensions(ProFeature *feature, double angle, double radius)
{
    ProSection section = NULL;
    ProIntlist section_ids = NULL, solid_ids = NULL;
    BendDimensionLookup lookup = {0};
    BendDimensionMatch *radius_match;
    ProError status;

    BridgeSetStage("copy the attached section to distinguish bend dimensions [ProFeatureSectionCopy]");
    TRY(ProFeatureSectionCopy(feature, 0, &section));
    BridgeSetStage("identify all flange section dimensions [ProSectionDimensionIdsGet]");
    TRY(ProSectionDimensionIdsGet(section, &section_ids, &solid_ids, &lookup.section_count));
    lookup.section_ids = solid_ids;
    lookup.expected_radius = radius;
    BridgeSetStage("find driving bend dimensions outside the flange section [ProFeatureDimensionVisit]");
    status = ProFeatureDimensionVisit(feature, FindBendDimensions, NULL, &lookup);
    if (status == PRO_TK_E_NOT_FOUND) status = PRO_TK_NO_ERROR;
    if (status != PRO_TK_NO_ERROR) goto cleanup;
    TRY(LabelBendDimension(&lookup.angle, feature->id, angle, L"SHEET_BEND_ANGLE"));
    radius_match = lookup.radius.count ? &lookup.radius : &lookup.linear;
    TRY(LabelBendDimension(radius_match, feature->id, radius, L"SHEET_BEND_RADIUS"));
cleanup:
    if (section_ids != NULL) ProArrayFree((ProArray *)&section_ids);
    if (solid_ids != NULL) ProArrayFree((ProArray *)&solid_ids);
    if (section != NULL) ProSectionFree(&section);
    return status;
}

static ProError BuildFlangeTree(ProElement tree, ProReference edge, ProSection section,
                                double angle, double radius)
{
    const ProElemId relief_ids[] = {PRO_E_SMT_BEND_RELIEF_SIDE1, PRO_E_SMT_BEND_RELIEF_SIDE2};
    ProElement group, leaf;
    ProError status;
    int side;

    TRY(AddInteger(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_WALL));
    TRY(AddInteger(tree, PRO_E_SMT_WALL_TYPE, PRO_SMT_WALL_TYPE_FLAT));
    TRY(AddReference(tree, PRO_E_SMT_FLAT_WALL_ATT_EDGE, edge));
    TRY(AddCompound(tree, PRO_E_SMT_FLAT_WALL_ANGLE, &group));
    TRY(AddInteger(group, PRO_E_SMT_FLAT_WALL_ANGLE_TYPE, PRO_BND_ANGLE_VALUE));
    TRY(AddDouble(group, PRO_E_SMT_FLAT_WALL_ANGLE_VAL, angle));
    TRY(AddInteger(group, PRO_E_SMT_FLAT_WALL_ANGLE_FLIP, PRO_B_FALSE));
    TRY(AddCompound(tree, PRO_E_STD_SECTION, &group));
    TRY(AddCompound(group, PRO_E_SKETCHER, &leaf));
    TRY(ProElementSpecialvalueSet(leaf, section));
    TRY(AddCompound(tree, PRO_E_SMT_FILLETS, &group));
    TRY(AddInteger(group, PRO_E_SMT_FILLETS_USE_RAD, PRO_B_TRUE));
    TRY(AddInteger(group, PRO_E_SMT_FILLETS_SIDE, PRO_BEND_RAD_INSIDE));
    TRY(AddDouble(group, PRO_E_SMT_FILLETS_VALUE, radius));
    TRY(AddCompound(tree, PRO_E_SMT_WALL_HEIGHT, &group));
    TRY(AddInteger(group, PRO_E_SMT_WALL_HEIGHT_TYPE, PRO_SMT_WALL_HEIGHT_NONE));
    TRY(AddCompound(tree, PRO_E_SMT_BEND_RELIEF, &group));
    for (side = 0; side < 2; ++side) {
        TRY(AddCompound(group, relief_ids[side], &leaf));
        TRY(AddInteger(leaf, PRO_E_BEND_RELIEF_TYPE, PRO_BEND_RLF_RIP));
        TRY(AddInteger(leaf, PRO_E_BEND_RELIEF_DEPTH_TYPE, PRO_BEND_RLF_DEPTH_NOT_USED));
    }
    TRY(AddInteger(tree, PRO_E_SMT_WALL_THICKNESS_FLIP, PRO_B_FALSE));
    TRY(AddCompound(tree, PRO_E_SMT_DEV_LEN_CALCULATION, &group));
    TRY(AddInteger(group, PRO_E_SMT_DEV_LEN_SOURCE, PRO_DVL_SRC_PART_YF_ONLY));
cleanup:
    return status;
}

static ProError BuildFlatPatternTree(ProElement tree, ProReference face)
{
    ProElement fixed;
    ProError status;

    TRY(AddInteger(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_FLAT_PAT));
    TRY(AddInteger(tree, PRO_E_SMT_UNBEND_TYPE, PRO_SMT_FLAT_PATTERN));
    TRY(AddInteger(tree, PRO_E_SMT_UNBEND_SUB_TYPE, PRO_UNBEND_ALL));
    TRY(AddCompound(tree, PRO_E_SMT_PRIMARY_FIXED_GEOM, &fixed));
    TRY(AddReference(fixed, PRO_E_SMT_FIXED_REF, face));
    TRY(AddBoolean(tree, PRO_E_SMT_FLATTEN_ALL_FORMS, PRO_B_TRUE));
    TRY(AddBoolean(tree, PRO_E_SMT_MERGE_SAME_SIDES, PRO_B_TRUE));
cleanup:
    return status;
}

static ProError CreateSheetFeature(ProSolid solid, ProElement tree, ProFeattype expected_type,
                                   const char *create_stage, const FlangeDimensions *flange, int *feature_id)
{
    static char detail[200];
    ProModelitem item;
    ProSelection model = NULL;
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions delete_options[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProFeature feature = {0};
    ProErrorlist errors = {0};
    ProFeattype actual_type;
    ProFeatStatus feature_status;
    ProBoolean incomplete;
    unsigned int flags;
    ProError status, rollback;

    BridgeSetStage(create_stage);
    TRY(ProMdlToModelitem((ProMdl)solid, &item));
    TRY(ProSelectionAlloc(NULL, &item, &model));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    status = ProFeatureWithoptionsCreate(model, tree, options, PRO_REGEN_NO_FLAGS, &feature, &errors);
    if (status != PRO_TK_NO_ERROR) {
        if (errors.error_number > 0 && errors.error_list != NULL) {
            sprintf_s(detail, sizeof(detail), "%s [element %d, error %d]", create_stage,
                      errors.error_list[0].err_item_id, errors.error_list[0].error);
            BridgeSetStage(detail);
        }
        goto cleanup;
    }

    if (flange != NULL) {
        TRY(SetFlangeHeight(solid, &feature, flange->height));
        TRY(LabelBendDimensions(&feature, flange->angle, flange->radius));
    }

    BridgeSetStage("verify regenerated sheet metal feature");
    TRY(ProFeatureTypeGet(&feature, &actual_type));
    TRY(ProFeatureStatusGet(&feature, &feature_status));
    TRY(ProFeatureStatusflagsGet(&feature, &flags));
    TRY(ProFeatureIsIncomplete(&feature, &incomplete));
    if (actual_type != expected_type || feature_status != PRO_FEAT_ACTIVE || incomplete ||
        (flags & (PRO_FEAT_STAT_FAILED | PRO_FEAT_STAT_CHILD_OF_FAILED | PRO_FEAT_STAT_CHILD_OF_EXT_FAILED))) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    *feature_id = feature.id;

cleanup:
    if (status != PRO_TK_NO_ERROR && feature.id > 0) {
        rollback = ProFeatureDelete(solid, &feature.id, 1, delete_options, 1);
        if (rollback != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove failed sheet metal feature");
            status = rollback;
        }
    }
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (model != NULL) ProSelectionFree(&model);
    return status;
}

ProError BridgeSheetFlangeCreate(ProSolid solid, int edge_id, double height_mm,
                                 double angle_deg, double radius_mm, int *feature_id)
{
    ProGeomitem edge;
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProSection section = NULL;
    ProElement tree = NULL;
    FlangeDimensions flange;
    double scale;
    ProError status;

    BridgeSetStage("validate sheet metal flange inputs");
    if (solid == NULL || feature_id == NULL || edge_id <= 0 ||
        !_finite(height_mm) || height_mm <= 0.0 || !_finite(radius_mm) || radius_mm <= 0.0 ||
        !_finite(angle_deg) || angle_deg <= 0.0 || angle_deg >= 180.0) return PRO_TK_BAD_INPUTS;
    *feature_id = 0;
    TRY(CheckSheetPart(solid));
    TRY(MillimetreScale(solid, &scale));
    flange.height = height_mm * scale;
    flange.angle = angle_deg;
    flange.radius = radius_mm * scale;
    if (!_finite(flange.height) || !_finite(flange.radius)) return PRO_TK_OUT_OF_RANGE;

    BridgeSetStage("locate straight sheet metal attachment edge");
    TRY(AttachmentEdgeItem(solid, edge_id, &edge));
    TRY(ProSelectionAlloc(NULL, &edge, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    BridgeSetStage("load the native rectangular flange section");
    TRY(ReadRectangleSection(&section));
    BridgeSetStage("build the attached sheet metal wall definition");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(BuildFlangeTree(tree, reference, section, flange.angle, flange.radius));
    status = CreateSheetFeature(solid, tree, PRO_FEAT_WALL, "create native sheet metal flange",
                                &flange, feature_id);

cleanup:
    if (tree != NULL) ProElementFree(&tree);
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    if (section != NULL) ProMdlErase((ProMdl)section);
    return status;
}

ProError BridgeSheetFlatPatternCreate(ProSolid solid, int fixed_surface_id, int *feature_id)
{
    ProSurface surface;
    ProGeomitem face;
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProElement tree = NULL;
    ProError status;

    BridgeSetStage("validate flat pattern inputs");
    if (solid == NULL || feature_id == NULL || fixed_surface_id <= 0) return PRO_TK_BAD_INPUTS;
    *feature_id = 0;
    TRY(CheckSheetPart(solid));
    BridgeSetStage("locate the fixed planar sheet metal face");
    TRY(ProSurfaceInit(solid, fixed_surface_id, &surface));
    TRY(CheckPlanarSheetFace(solid, surface));
    TRY(ProSurfaceToGeomitem(solid, surface, &face));
    TRY(ProSelectionAlloc(NULL, &face, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    BridgeSetStage("build the sheet metal flat pattern definition");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(BuildFlatPatternTree(tree, reference));
    status = CreateSheetFeature(solid, tree, PRO_FEAT_FLAT_PAT, "create native flat pattern", NULL, feature_id);

cleanup:
    if (tree != NULL) ProElementFree(&tree);
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}
