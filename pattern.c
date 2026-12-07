#include <math.h>

#include <ProDimension.h>
#include <ProElement.h>
#include <ProFeatType.h>
#include <ProMdl.h>
#include <ProModelitem.h>
#include <ProPattern.h>
#include <ProReference.h>
#include <ProSelection.h>

#include "bridge.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)
#define PATTERN_MIN_COUNT 2
#define PATTERN_MAX_COUNT 100
#define PATTERN_FULL_ANGLE 360.0
#define PATTERN_DIM_TOLERANCE 1.0e-7

typedef struct {
    int count;
    int ids[PATTERN_MAX_COUNT];
} PatternMembers;

typedef struct {
    ProFeature header;
    ProPattern handle;
    int count;
} CircularPattern;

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
    PatternMembers *members = (PatternMembers *)data;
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

static ProError ReadHolePattern(ProSolid solid, int seed_id, CircularPattern *pattern)
{
    ProFeature seed, leader;
    ProFeattype header_type;
    PatternMembers members = {0};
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
    members.ids[0] = seed.id;
    members.count = 1;
    TRY(ProPatternMemberVisit(&pattern->handle, CountPatternMember, NULL, &members));
    if (members.count < PATTERN_MIN_COUNT) return PRO_TK_INVALID_ITEM;
    pattern->count = members.count;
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

static ProError ReadCircularDimensions(CircularPattern *pattern, ProDimension *count_dimension,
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
    CircularPattern pattern = {0};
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
    CircularPattern pattern = {0};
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
    CircularPattern before = {0}, after = {0};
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
