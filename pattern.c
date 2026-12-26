#include <float.h>
#include <math.h>
#include <stdio.h>

#include <ProDimension.h>
#include <ProElement.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProMdl.h>
#include <ProMirror.h>
#include <ProModelitem.h>
#include <ProPattern.h>
#include <ProQuilt.h>
#include <ProReference.h>
#include <ProSelection.h>
#include <ProSurface.h>

#include "pattern_edit.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)
#define PATTERN_MIN_COUNT 2
#define PATTERN_MAX_COUNT 100
#define PATTERN_FULL_ANGLE 360.0
#define PATTERN_DIM_TOLERANCE 1.0e-7

typedef struct {
    ProFeature header;
    ProPattern handle;
    int count;
    int ids[PATTERN_MAX_COUNT];
} HolePattern;

typedef struct {
    ProDimension count_dimension;
    ProDimension increment_dimension;
    int expected_count;
    int count_matches;
    int increment_matches;
    int extent_matches;
} PatternDimensions;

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
    if (status == PRO_TK_NO_ERROR) status = ProElementDecimalsSet(child, 8);
    return status == PRO_TK_NO_ERROR ? ProElementDoubleSet(child, value) : status;
}

static ProError BuildAxisPattern(ProElement tree, ProModelitem *axis, int count)
{
    ProElement axis_tree, reference_element, directions;
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProError status;

    TRY(AddInteger(tree, PRO_E_GENPAT_TYPE, PRO_GENPAT_AXIS_DRIVEN));
    TRY(AddInteger(tree, PRO_E_GENPAT_REGEN_METHOD, PRO_PAT_IDENTICAL));
    TRY(AddElement(tree, PRO_E_GENPAT_AXIS, &axis_tree));
    TRY(ProSelectionAlloc(NULL, axis, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    TRY(AddElement(axis_tree, PRO_E_GENPAT_AXIS_REF, &reference_element));
    TRY(ProElementReferenceSet(reference_element, reference));
    TRY(AddDouble(axis_tree, PRO_E_GENPAT_AXIS1_INC, PATTERN_FULL_ANGLE / count));
    TRY(AddInteger(axis_tree, PRO_E_AXIS_PAT_DIR1_FLIP, 0));
    TRY(AddDouble(axis_tree, PRO_E_GENPAT_AXIS_ANG_WHOLE, PATTERN_FULL_ANGLE));
    TRY(AddElement(axis_tree, PRO_E_GENPAT_DIM_FIRST_DIR, &directions));
    TRY(AddInteger(axis_tree, PRO_E_GENPAT_DIM_FIRST_DIR_NUM_INST, count));
    TRY(AddInteger(axis_tree, PRO_E_GENPAT_DIM_SECOND_DIR_NUM_INST, 1));
cleanup:
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}

static ProError VerifyHole(ProFeature *feature)
{
    ProFeattype type;
    ProFeatStatus state;
    unsigned int flags;
    ProError status;

    TRY(ProFeatureTypeGet(feature, &type));
    TRY(ProFeatureStatusGet(feature, &state));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    if (type != PRO_FEAT_HOLE || state != PRO_FEAT_ACTIVE ||
        (flags & (PRO_FEAT_STAT_UNREGENERATED | PRO_FEAT_STAT_FAILED |
                  PRO_FEAT_STAT_CHILD_OF_FAILED | PRO_FEAT_STAT_CHILD_OF_EXT_FAILED))) {
        return PRO_TK_INVALID_ITEM;
    }
cleanup:
    return status;
}

static ProError CountPatternMember(ProFeature *feature, ProError status, ProAppData data)
{
    HolePattern *members = (HolePattern *)data;
    int index;

    if (status != PRO_TK_NO_ERROR) return status;
    if (feature->id == members->ids[0]) return PRO_TK_NO_ERROR;
    for (index = 1; index < members->count; ++index) {
        if (feature->id == members->ids[index]) return PRO_TK_GENERAL_ERROR;
    }
    if (feature->id <= 0 || members->count >= PATTERN_MAX_COUNT) return PRO_TK_INVALID_ITEM;
    TRY(VerifyHole(feature));
    members->ids[members->count++] = feature->id;
cleanup:
    return status;
}

static ProError ReadHolePattern(ProSolid solid, int seed_id, HolePattern *pattern)
{
    ProFeature seed, leader;
    ProFeattype header_type;
    ProError status;

    TRY(ProFeatureInit(solid, seed_id, &seed));
    TRY(VerifyHole(&seed));
    TRY(ProFeaturePatternGet(&seed, PRO_FEAT_PATTERN, &pattern->handle));
    TRY(ProPatternLeaderGet(&pattern->handle, &leader));
    if (leader.id != seed.id) return PRO_TK_INVALID_ITEM;
    TRY(ProPatternHeaderGet(&pattern->handle, &pattern->header));
    TRY(ProFeatureTypeGet(&pattern->header, &header_type));
    if (header_type != PRO_FEAT_PATTERN_HEAD || pattern->header.id <= 0 || pattern->header.id == seed_id)
        return PRO_TK_INVALID_ITEM;
    pattern->ids[0] = seed.id;
    pattern->count = 1;
    TRY(ProPatternMemberVisit(&pattern->handle, CountPatternMember, NULL, pattern));
    if (pattern->count < PATTERN_MIN_COUNT) return PRO_TK_INVALID_ITEM;
cleanup:
    return status;
}

static ProError FindPatternDimensions(ProDimension *dimension, ProError status, ProAppData data)
{
    PatternDimensions *dimensions = (PatternDimensions *)data;
    ProDimensiontype type;
    ProBoolean driving;
    double value;

    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProDimensionIsDriving(dimension, &driving));
    if (!driving) return PRO_TK_NO_ERROR;
    TRY(ProDimensionTypeGet(dimension, &type));
    TRY(ProDimensionValueGet(dimension, &value));
    if (type == PRODIMTYPE_ANGLE) {
        if (fabs(value - PATTERN_FULL_ANGLE) <= PATTERN_DIM_TOLERANCE) ++dimensions->extent_matches;
        if (fabs(value - PATTERN_FULL_ANGLE / dimensions->expected_count) <= PATTERN_DIM_TOLERANCE) {
            dimensions->increment_dimension = *dimension;
            ++dimensions->increment_matches;
        }
    } else if (fabs(value - dimensions->expected_count) <= PATTERN_DIM_TOLERANCE) {
        dimensions->count_dimension = *dimension;
        ++dimensions->count_matches;
    }
cleanup:
    return status;
}

ProError BridgeHolePatternGetCount(ProSolid solid, int seed_feature_id, int *count, int *pattern_id)
{
    HolePattern pattern = {0};
    ProError status;

    if (!solid || !count || !pattern_id || seed_feature_id <= 0) return PRO_TK_BAD_INPUTS;
    TRY(ReadHolePattern(solid, seed_feature_id, &pattern));
    *count = pattern.count;
    *pattern_id = pattern.header.id;
cleanup:
    return status;
}

static ProError GetDatumPlane(ProSolid solid, int id, ProGeomitem *item, ProVector normal)
{
    ProSurface surface;
    ProFeature owner;
    ProFeattype type;
    ProFeatStatus state;
    ProGeomitemdata *data = NULL;
    ProError status;
    int axis;

    TRY(ProSurfaceInit((ProMdl)solid, id, &surface));
    TRY(ProSurfaceToGeomitem(solid, surface, item));
    TRY(ProGeomitemFeatureGet(item, &owner));
    TRY(ProFeatureTypeGet(&owner, &type));
    TRY(ProFeatureStatusGet(&owner, &state));
    if (type != PRO_FEAT_DATUM || state != PRO_FEAT_ACTIVE) return PRO_TK_INVALID_TYPE;
    TRY(ProGeomitemdataGet(item, &data));
    if (!data || !data->data.p_surface_data || data->data.p_surface_data->type != PRO_SRF_PLANE)
        status = PRO_TK_INVALID_TYPE;
    else if (normal) {
        for (axis = 0; axis < 3; ++axis) normal[axis] = data->data.p_surface_data->srf_shape.plane.e3[axis];
    }
cleanup:
    if (data) ProGeomitemdataFree(&data);
    return status;
}

static ProError AddPatternReference(ProElement parent, ProElemId element_id, ProGeomitem *item)
{
    ProElement element;
    ProSelection selection = NULL;
    ProReference reference = NULL, *references = NULL;
    ProError status;

    TRY(ProSelectionAlloc(NULL, item, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    TRY(AddElement(parent, element_id, &element));
    if (element_id == PRO_E_MIRROR_REF_ITEMS) {
        TRY(ProArrayAlloc(1, sizeof(*references), 1, (ProArray *)&references));
        references[0] = reference;
        TRY(ProElementReferencesSet(element, references));
    } else TRY(ProElementReferenceSet(element, reference));
cleanup:
    if (references) ProArrayFree((ProArray *)&references);
    if (reference) ProReferenceFree(reference);
    if (selection) ProSelectionFree(&selection);
    return status;
}

static ProError AddPatternDirection(ProElement directions, int second, ProGeomitem *plane, double spacing)
{
    ProElement direction, compound;
    ProError status;

    TRY(AddInteger(directions, second ? PRO_E_DIR_PAT_DIR2_OPT : PRO_E_DIR_PAT_DIR1_OPT,
                   PRO_GENPAT_TRANSLATIONAL));
    TRY(AddElement(directions, second ? PRO_E_GENPAT_DIR2 : PRO_E_GENPAT_DIR1, &direction));
    TRY(AddElement(direction, PRO_E_DIRECTION_COMPOUND, &compound));
    TRY(AddPatternReference(compound, PRO_E_DIRECTION_REFERENCE, plane));
    TRY(AddInteger(compound, PRO_E_DIRECTION_FLIP, 0));
    TRY(AddInteger(directions, second ? PRO_E_DIR_PAT_DIR2_FLIP : PRO_E_DIR_PAT_DIR1_FLIP, spacing < 0.0));
    TRY(AddDouble(directions, second ? PRO_E_GENPAT_DIR2_INC : PRO_E_GENPAT_DIR1_INC, fabs(spacing)));
cleanup:
    return status;
}

typedef struct {
    ProSolid solid;
    int first_count;
    ProCylinderdata seed;
    ProVector steps[2];
    HolePattern *pattern;
    int matched[PATTERN_MAX_COUNT];
    int found;
} LinearPatternCheck;

static double Dot(const double *first, const double *second)
{
    return first[0] * second[0] + first[1] * second[1] + first[2] * second[2];
}

static ProError ReadSeedWall(ProGeomitem *item, ProError status, ProAppData data)
{
    ProGeomitemdata *geometry = NULL;
    ProCylinderdata *seed = (ProCylinderdata *)data;

    if (status != PRO_TK_NO_ERROR || seed->radius > 0.0) return status;
    TRY(ProGeomitemdataGet(item, &geometry));
    if (geometry && geometry->data.p_surface_data && geometry->data.p_surface_data->type == PRO_SRF_CYL)
        *seed = geometry->data.p_surface_data->srf_shape.cylinder;
cleanup:
    if (geometry) ProGeomitemdataFree(&geometry);
    return status;
}

static ProError CheckPatternWall(ProSurface surface, ProError status, ProAppData data)
{
    LinearPatternCheck *check = (LinearPatternCheck *)data;
    ProGeomitem item;
    ProFeature owner;
    ProSrftype type;
    ProCylinderdata wall = {0};
    int index, axis, member;
    ProVector offset;
    double axial;

    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProSurfaceTypeGet(surface, &type));
    if (type != PRO_SRF_CYL) return PRO_TK_NO_ERROR;
    TRY(ProSurfaceToGeomitem(check->solid, surface, &item));
    TRY(ProGeomitemFeatureGet(&item, &owner));
    for (member = 0; member < check->pattern->count; ++member) {
        if (check->pattern->ids[member] == owner.id) break;
    }
    if (member == check->pattern->count || owner.id <= 0) return PRO_TK_NO_ERROR;
    TRY(ReadSeedWall(&item, PRO_TK_NO_ERROR, &wall));
    if (fabs(wall.radius - check->seed.radius) > 1e-6 ||
        fabs(Dot(wall.e3, check->seed.e3)) < 1.0 - 1e-8) return PRO_TK_NO_ERROR;
    for (index = 0; index < check->pattern->count; ++index) {
        if (check->matched[index]) continue;
        for (axis = 0; axis < 3; ++axis) {
            offset[axis] = wall.origin[axis] - check->seed.origin[axis] -
                (index % check->first_count) * check->steps[0][axis] -
                (index / check->first_count) * check->steps[1][axis];
        }
        axial = Dot(offset, check->seed.e3);
        for (axis = 0; axis < 3; ++axis) offset[axis] -= axial * check->seed.e3[axis];
        if (Dot(offset, offset) <= 1e-10) {
            check->matched[index] = 1;
            check->pattern->ids[member] = 0;
            ++check->found;
            break;
        }
    }
cleanup:
    return status;
}

ProError BridgeLinearPatternCreate(ProSolid solid, int seed_feature_id, int datum_plane_id,
                                   double spacing_mm, int count, int second_datum_plane_id,
                                   double second_spacing_mm, int second_count, int *pattern_id)
{
    ProFeature seed;
    ProGeomitem first, second;
    ProVector normal1, normal2;
    ProPatternStatus pattern_status;
    HolePattern pattern = {0};
    LinearPatternCheck check = {0};
    ProElement tree = NULL, directions, list;
    ProError status, rollback;
    int attempted = 0, axis;

    BridgeSetStage("validate_linear_hole_pattern_arguments");
    if (!solid || !pattern_id || seed_feature_id <= 0 || datum_plane_id <= 0 ||
        count < PATTERN_MIN_COUNT || count > PATTERN_MAX_COUNT ||
        second_count < 1 || second_count > PATTERN_MAX_COUNT / count ||
        !_finite(spacing_mm) || fabs(spacing_mm) < 1e-6 || !_finite(second_spacing_mm) ||
        (second_count == 1 && (second_datum_plane_id || second_spacing_mm != 0.0)) ||
        (second_count > 1 && (second_datum_plane_id <= 0 || fabs(second_spacing_mm) < 1e-6)))
        return PRO_TK_BAD_INPUTS;
    *pattern_id = 0;
    BridgeSetStage("require_active_unpatterned_seed_hole");
    TRY(ProFeatureInit(solid, seed_feature_id, &seed));
    TRY(VerifyHole(&seed));
    TRY(ProFeaturePatternStatusGet(&seed, &pattern_status));
    if (pattern_status != PRO_PATTERN_NONE) return PRO_TK_E_FOUND;
    TRY(ProFeatureGeomitemVisit(&seed, PRO_SURFACE, ReadSeedWall, NULL, &check.seed));
    if (check.seed.radius <= 0.0) return PRO_TK_INVALID_TYPE;
    BridgeSetStage("validate_linear_pattern_datum_directions");
    TRY(GetDatumPlane(solid, datum_plane_id, &first, normal1));
    if (fabs(Dot(normal1, check.seed.e3)) > 1e-8) return PRO_TK_BAD_INPUTS;
    if (second_count > 1) {
        TRY(GetDatumPlane(solid, second_datum_plane_id, &second, normal2));
        if (fabs(Dot(normal2, check.seed.e3)) > 1e-8 || fabs(Dot(normal1, normal2)) > 1.0 - 1e-8)
            return PRO_TK_BAD_INPUTS;
    }
    for (axis = 0; axis < 3; ++axis) {
        check.steps[0][axis] = spacing_mm * normal1[axis];
        if (second_count > 1) check.steps[1][axis] = second_spacing_mm * normal2[axis];
    }
    BridgeSetStage("define_native_direction_pattern");
    TRY(ProElementAlloc(PRO_E_PATTERN_ROOT, &tree));
    TRY(AddInteger(tree, PRO_E_GENPAT_TYPE, PRO_GENPAT_DIR_DRIVEN));
    TRY(AddInteger(tree, PRO_E_GENPAT_REGEN_METHOD, PRO_PAT_GENERAL));
    TRY(AddElement(tree, PRO_E_GENPAT_DIR, &directions));
    TRY(AddPatternDirection(directions, 0, &first, spacing_mm));
    if (second_count > 1) TRY(AddPatternDirection(directions, 1, &second, second_spacing_mm));
    TRY(AddElement(directions, PRO_E_GENPAT_DIM_FIRST_DIR, &list));
    TRY(AddInteger(directions, PRO_E_GENPAT_DIM_FIRST_DIR_NUM_INST, count));
    if (second_count > 1) TRY(AddElement(directions, PRO_E_GENPAT_DIM_SECOND_DIR, &list));
    TRY(AddInteger(directions, PRO_E_GENPAT_DIM_SECOND_DIR_NUM_INST, second_count));
    BridgeSetStage("create_native_direction_pattern");
    attempted = 1;
    TRY(ProPatternCreate(&seed, PRO_FEAT_PATTERN, tree));
    BridgeSetStage("verify_linear_pattern_leader_and_active_members");
    TRY(ReadHolePattern(solid, seed_feature_id, &pattern));
    if (pattern.count != count * second_count) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    BridgeSetStage("verify_all_linear_holes_intersect_the_solid_at_requested_positions");
    check.solid = solid;
    check.pattern = &pattern;
    check.first_count = count;
    TRY(ProSolidSurfaceVisit(solid, CheckPatternWall, NULL, &check));
    if (check.found != pattern.count) {
        status = PRO_TK_E_NOT_FOUND;
        goto cleanup;
    }
    *pattern_id = pattern.header.id;
cleanup:
    if (tree) ProElementFree(&tree);
    if (status != PRO_TK_NO_ERROR && attempted &&
        ProFeaturePatternGet(&seed, PRO_FEAT_PATTERN, &pattern.handle) == PRO_TK_NO_ERROR) {
        rollback = ProPatternDelete(&pattern.handle);
        if (rollback != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove_failed_linear_pattern");
            return rollback;
        }
    }
    return status;
}

static ProError AddQuiltArea(ProSurface surface, ProError status, ProAppData data)
{
    double area;
    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProSurfaceAreaEval(surface, &area));
    if (!_finite(area) || area <= 0.0) return PRO_TK_INVALID_ITEM;
    *(double *)data += area;
cleanup:
    return status;
}

static ProError AddMirrorArea(ProGeomitem *item, ProError status, ProAppData data)
{
    ProSurface surface;
    ProQuilt quilt;
    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProGeomitemToSurface(item, &surface));
    status = ProSurfaceQuiltGet((ProSolid)item->owner, surface, &quilt);
    if (status == PRO_TK_E_NOT_FOUND) return PRO_TK_NO_ERROR;
    if (status != PRO_TK_NO_ERROR) return status;
    TRY(AddQuiltArea(surface, PRO_TK_NO_ERROR, data));
cleanup:
    return status;
}

ProError BridgeMirrorQuiltCreate(ProSolid solid, int quilt_id, int datum_plane_id, int *feature_id)
{
    ProQuilt quilt;
    ProGeomitem item, plane;
    ProModelitem owner;
    ProFeature feature = {0};
    ProFeattype type;
    ProBoolean incomplete;
    double source_area = 0.0, mirror_area = 0.0;
    ProFeatStatus state;
    ProElement tree = NULL;
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions undo[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProSelection placement = NULL;
    ProErrorlist errors = {0};
    ProError status, rollback;
    char detail[100];

    BridgeSetStage("validate_quilt_and_datum_for_mirror");
    if (!solid || quilt_id <= 0 || datum_plane_id <= 0 || !feature_id) return PRO_TK_BAD_INPUTS;
    *feature_id = 0;
    TRY(GetDatumPlane(solid, datum_plane_id, &plane, NULL));
    TRY(ProQuiltInit(solid, quilt_id, &quilt));
    TRY(ProQuiltToGeomitem(solid, quilt, &item));
    TRY(ProQuiltSurfaceVisit(quilt, AddQuiltArea, NULL, &source_area));
    if (source_area <= 0.0) return PRO_TK_INVALID_ITEM;
    BridgeSetStage("define_native_quilt_mirror");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(AddInteger(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_SRF_MDL));
    TRY(AddInteger(tree, PRO_E_SRF_TRANS_TYPE, PRO_SURF_TRANS_TYPE_MIRROR));
    TRY(AddPatternReference(tree, PRO_E_MIRROR_REF_ITEMS, &item));
    TRY(AddPatternReference(tree, PRO_E_MIRROR_REF_PLANE, &plane));
    TRY(AddInteger(tree, PRO_E_COPY_NO_COPY, PRO_MIRROR_KEEP_ORIGINAL));
    TRY(ProMdlToModelitem((ProMdl)solid, &owner));
    TRY(ProSelectionAlloc(NULL, &owner, &placement));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    BridgeSetStage("create_native_quilt_mirror");
    status = ProFeatureWithoptionsCreate(placement, tree, options, PRO_REGEN_NO_FLAGS, &feature, &errors);
    if (status != PRO_TK_NO_ERROR) {
        if (errors.error_number > 0 && errors.error_list) {
            sprintf_s(detail, sizeof(detail), "mirror_quilt_element_%d_error_%d",
                      errors.error_list[0].err_item_id, errors.error_list[0].error);
            BridgeSetStage(detail);
        }
        goto cleanup;
    }
    BridgeSetStage("verify_native_quilt_mirror");
    TRY(ProFeatureStatusGet(&feature, &state));
    TRY(ProFeatureTypeGet(&feature, &type));
    TRY(ProFeatureIsIncomplete(&feature, &incomplete));
    TRY(ProFeatureGeomitemVisit(&feature, PRO_SURFACE, AddMirrorArea, NULL, &mirror_area));
    if (type != PRO_FEAT_SRF_MDL || state != PRO_FEAT_ACTIVE || incomplete ||
        mirror_area <= 0.0 || fabs(mirror_area - source_area) > 1e-6 * (1.0 + source_area))
        status = PRO_TK_GENERAL_ERROR;
    else *feature_id = feature.id;
cleanup:
    if (status != PRO_TK_NO_ERROR && feature.id > 0) {
        rollback = ProFeatureDelete(solid, &feature.id, 1, undo, 1);
        if (rollback != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove_failed_quilt_mirror");
            status = rollback;
        }
    }
    if (options) ProArrayFree((ProArray *)&options);
    if (placement) ProSelectionFree(&placement);
    if (tree) ProElementFree(&tree);
    return status;
}

static ProError PatternDimensionAt(ProFeature *header, ProElemId id, double expected,
                                   ProDimension *dimension)
{
    ProElempath path = NULL;
    ProElempathItem path_items[2];
    ProBoolean driving;
    double value;
    int dim_id;
    ProError status;

    path_items[0].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    path_items[0].path_item.elem_id = PRO_E_GENPAT_AXIS;
    path_items[1].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    path_items[1].path_item.elem_id = id;
    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, path_items, 2));
    TRY(ProFeatureElemDimensionIdGet(header, path, &dim_id));
    TRY(ProModelitemInit(header->owner, dim_id, PRO_DIMENSION, dimension));
    TRY(ProDimensionIsDriving(dimension, &driving));
    TRY(ProDimensionValueGet(dimension, &value));
    if (!driving || !(fabs(value - expected) <= PATTERN_DIM_TOLERANCE)) status = PRO_TK_INVALID_ITEM;
cleanup:
    if (path != NULL) ProElempathFree(&path);
    return status;
}

static ProError ReadCircularDimensions(HolePattern *pattern, ProDimension *count_dimension,
                                      ProDimension *increment_dimension)
{
    PatternDimensions lookup = {0};
    ProDimension extent;
    ProError count_status, increment_status, extent_status, status;

    count_status = PatternDimensionAt(&pattern->header, PRO_E_GENPAT_DIM_FIRST_DIR_NUM_INST,
                                      (double)pattern->count, count_dimension);
    increment_status = PatternDimensionAt(&pattern->header, PRO_E_GENPAT_AXIS1_INC,
                                          PATTERN_FULL_ANGLE / pattern->count, increment_dimension);
    extent_status = PatternDimensionAt(&pattern->header, PRO_E_GENPAT_AXIS_ANG_WHOLE,
                                       PATTERN_FULL_ANGLE, &extent);
    if (count_status == PRO_TK_NO_ERROR && increment_status == PRO_TK_NO_ERROR &&
        extent_status == PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    lookup.expected_count = pattern->count;
    status = ProFeatureDimensionVisit(&pattern->header, FindPatternDimensions, NULL, &lookup);
    if (status != PRO_TK_NO_ERROR) return status;
    if (extent_status != PRO_TK_NO_ERROR && lookup.extent_matches != 1) return PRO_TK_E_NOT_FOUND;
    if (count_status != PRO_TK_NO_ERROR) {
        if (lookup.count_matches != 1) return PRO_TK_E_NOT_FOUND;
        *count_dimension = lookup.count_dimension;
    }
    if (increment_status != PRO_TK_NO_ERROR) {
        if (lookup.increment_matches != 1) return PRO_TK_E_NOT_FOUND;
        *increment_dimension = lookup.increment_dimension;
    }
    return PRO_TK_NO_ERROR;
}

static ProError RegeneratePattern(ProSolid solid)
{
    ProSolidRegenerationStatus regen;
    ProError status;

    TRY(ProSolidRegenerate(solid, PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL));
    TRY(ProSolidRegenerationstatusGet(solid, &regen));
    if (regen == PRO_SOLID_FAILED_REGENERATION || regen == PRO_SOLID_CONNECT_FAILED)
        return PRO_TK_GENERAL_ERROR;
cleanup:
    return status;
}

ProError BridgeCircularPatternCreate(ProSolid solid, int seed_feature_id, int axis_id,
                                     int count, int *pattern_id)
{
    ProFeature seed;
    ProModelitem axis;
    ProPatternStatus pattern_status;
    HolePattern pattern = {0};
    ProDimension count_dimension, increment_dimension;
    ProElement tree = NULL;
    ProError status, rollback_status;
    int attempted = 0;

    BridgeSetStage("validate the circular pattern seed and axis");
    if (solid == NULL || pattern_id == NULL || seed_feature_id <= 0 || axis_id <= 0 ||
        count < PATTERN_MIN_COUNT || count > PATTERN_MAX_COUNT) return PRO_TK_BAD_INPUTS;
    *pattern_id = 0;
    TRY(ProFeatureInit(solid, seed_feature_id, &seed));
    TRY(VerifyHole(&seed));
    TRY(ProFeaturePatternStatusGet(&seed, &pattern_status));
    if (pattern_status != PRO_PATTERN_NONE) return PRO_TK_E_FOUND;
    TRY(ProModelitemInit((ProMdl)solid, axis_id, PRO_AXIS, &axis));

    BridgeSetStage("define the native full-circle axis pattern");
    TRY(ProElementAlloc(PRO_E_PATTERN_ROOT, &tree));
    TRY(BuildAxisPattern(tree, &axis, count));
    BridgeSetStage("create the native circular hole pattern");
    attempted = 1;
    TRY(ProPatternCreate(&seed, PRO_FEAT_PATTERN, tree));
    BridgeSetStage("verify the native pattern head, leader and hole members");
    TRY(ReadHolePattern(solid, seed_feature_id, &pattern));
    if (pattern.count != count) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    BridgeSetStage("verify the native pattern count, angular spacing and full-circle extent");
    TRY(ReadCircularDimensions(&pattern, &count_dimension, &increment_dimension));
    *pattern_id = pattern.header.id;
cleanup:
    if (tree != NULL) ProElementFree(&tree);
    if (status != PRO_TK_NO_ERROR && attempted &&
        ProFeaturePatternGet(&seed, PRO_FEAT_PATTERN, &pattern.handle) == PRO_TK_NO_ERROR) {
        rollback_status = ProPatternDelete(&pattern.handle);
        if (rollback_status != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove the failed circular pattern");
            return rollback_status;
        }
    }
    return status;
}

ProError BridgeCircularPatternGetCount(ProSolid solid, int seed_feature_id, int *count, int *pattern_id)
{
    HolePattern pattern = {0};
    ProDimension count_dimension, increment_dimension;
    ProError status;

    if (solid == NULL || count == NULL || pattern_id == NULL || seed_feature_id <= 0)
        return PRO_TK_BAD_INPUTS;
    BridgeSetStage("inspect the native circular hole pattern");
    TRY(ReadHolePattern(solid, seed_feature_id, &pattern));
    TRY(ReadCircularDimensions(&pattern, &count_dimension, &increment_dimension));
    *count = pattern.count;
    *pattern_id = pattern.header.id;
cleanup:
    return status;
}

ProError BridgeCircularPatternSetCount(ProSolid solid, int seed_feature_id, int count, int *pattern_id)
{
    HolePattern before = {0}, after = {0};
    ProDimension count_dimension, increment_dimension, verified_count, verified_increment;
    ProError status, rollback_status, increment_status;
    double previous_increment = 0.0;
    int edited = 0;

    BridgeSetStage("validate the circular pattern count edit");
    if (solid == NULL || pattern_id == NULL || seed_feature_id <= 0 ||
        count < PATTERN_MIN_COUNT || count > PATTERN_MAX_COUNT) return PRO_TK_BAD_INPUTS;
    *pattern_id = 0;
    TRY(ReadHolePattern(solid, seed_feature_id, &before));
    BridgeSetStage("find the native pattern count, angular spacing and full-circle extent");
    TRY(ReadCircularDimensions(&before, &count_dimension, &increment_dimension));
    if (before.count == count) {
        *pattern_id = before.header.id;
        return PRO_TK_NO_ERROR;
    }

    TRY(ProDimensionValueGet(&increment_dimension, &previous_increment));
    BridgeSetStage("set the angular spacing for the new circular pattern count");
    TRY(ProDimensionValueSet(&increment_dimension, PATTERN_FULL_ANGLE / count));
    edited = 1;
    BridgeSetStage("set the native circular pattern count");
    TRY(ProDimensionValueSet(&count_dimension, (double)count));
    BridgeSetStage("regenerate the circular pattern after the count edit");
    TRY(RegeneratePattern(solid));
    BridgeSetStage("verify the edited pattern retained its head and seed");
    TRY(ReadHolePattern(solid, seed_feature_id, &after));
    if (after.count != count || after.header.id != before.header.id) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    BridgeSetStage("verify the edited native pattern count, angular spacing and full-circle extent");
    TRY(ReadCircularDimensions(&after, &verified_count, &verified_increment));
    if (verified_count.id != count_dimension.id || verified_increment.id != increment_dimension.id) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    *pattern_id = after.header.id;
cleanup:
    if (status != PRO_TK_NO_ERROR && edited) {
        increment_status = ProDimensionValueSet(&increment_dimension, previous_increment);
        rollback_status = ProDimensionValueSet(&count_dimension, (double)before.count);
        if (increment_status != PRO_TK_NO_ERROR) rollback_status = increment_status;
        if (rollback_status == PRO_TK_NO_ERROR) rollback_status = RegeneratePattern(solid);
        if (rollback_status == PRO_TK_NO_ERROR) rollback_status = ReadHolePattern(solid, seed_feature_id, &after);
        if (rollback_status == PRO_TK_NO_ERROR && after.count == before.count && after.header.id == before.header.id)
            rollback_status = ReadCircularDimensions(&after, &verified_count, &verified_increment);
        if (rollback_status != PRO_TK_NO_ERROR || after.count != before.count || after.header.id != before.header.id) {
            BridgeSetStage("restore the previous circular pattern count");
            return rollback_status == PRO_TK_NO_ERROR ? PRO_TK_GENERAL_ERROR : rollback_status;
        }
    }
    return status;
}
