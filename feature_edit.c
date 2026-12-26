#include <float.h>
#include <math.h>
#include <string.h>
#include <wchar.h>
#include <ProArray.h>
#include <ProDimension.h>
#include <ProFeatType.h>
#include <ProMaterial.h>
#include <ProMdl.h>
#include <ProModelitem.h>
#include <ProRelSet.h>
#include <ProSection.h>
#include <ProSheetmetal.h>
#include <ProUtil.h>
#include "feature_edit.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)
#define EDIT_FLAGS (PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL)

ProError BridgeRegenVerified(ProSolid solid)
{
    ProSolidRegenerationStatus state;
    ProError status = ProSolidRegenerate(solid, EDIT_FLAGS);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSolidRegenerationstatusGet(solid, &state);
    if (status != PRO_TK_NO_ERROR) return status;
    return state == PRO_SOLID_REGENERATED ? PRO_TK_NO_ERROR : PRO_TK_BAD_CONTEXT;
}

static ProError Transition(ProSolid solid, int *ids, int resume)
{
    ProFeatureDeleteOptions *suppress_options = NULL;
    ProFeatureResumeOptions *resume_options = NULL;
    ProError status;
    if (resume) {
        TRY(ProArrayAlloc(1, sizeof(*resume_options), 1, (ProArray *)&resume_options));
        resume_options[0] = PRO_FEAT_RESUME_INCLUDE_PARENTS;
        TRY(ProFeatureWithoptionsResume(solid, ids, resume_options, PRO_REGEN_NO_RESOLVE_MODE));
    } else {
        TRY(ProArrayAlloc(1, sizeof(*suppress_options), 1, (ProArray *)&suppress_options));
        suppress_options[0] = PRO_FEAT_DELETE_NO_OPTS;
        TRY(ProFeatureWithoptionsSuppress(solid, ids, suppress_options, EDIT_FLAGS));
    }
    BridgeSetStage("verify_regeneration_after_feature_state_change");
    status = BridgeRegenVerified(solid);
cleanup:
    if (resume_options) ProArrayFree((ProArray *)&resume_options);
    if (suppress_options) ProArrayFree((ProArray *)&suppress_options);
    return status;
}

static ProError FeatureStatus(ProSolid solid, int id, ProFeatStatus *state)
{
    ProFeature feature;
    ProError status = ProFeatureInit(solid, id, &feature);
    return status == PRO_TK_NO_ERROR ? ProFeatureStatusGet(&feature, state) : status;
}

ProError BridgeFeatureState(ProSolid solid, int id, int resume, int preview)
{
    ProFeature feature;
    ProFeatStatus current, other, actual, target = resume ? PRO_FEAT_ACTIVE : PRO_FEAT_SUPPRESSED;
    ProFeattype type;
    ProPatternStatus pattern;
    ProGroupStatus group;
    ProBoolean embedded, readonly, visible;
    ProError status;
    int *references = NULL, *ids = NULL;
    int count = 0, index, blocked = 0, changed;
    BridgeSetStage("check_editable_standalone_feature");
    TRY(ProFeatureInit(solid, id, &feature));
    TRY(ProFeatureStatusGet(&feature, &current));
    TRY(ProFeatureTypeGet(&feature, &type));
    if (current != PRO_FEAT_ACTIVE && current != PRO_FEAT_SUPPRESSED) return PRO_TK_BAD_CONTEXT;
    if (type != PRO_FEAT_CURVE && type != PRO_FEAT_HOLE && type != PRO_FEAT_CUT && type != PRO_FEAT_PROTRUSION &&
        type != PRO_FEAT_CHAMFER && type != PRO_FEAT_ROUND && type != PRO_FEAT_DATUM_SURF && type != PRO_FEAT_WALL &&
        type != PRO_FEAT_UNBEND && type != PRO_FEAT_FLAT_PAT && type != PRO_FEAT_SRF_MDL && type != PRO_FEAT_THICKEN)
        return PRO_TK_INVALID_TYPE;
    TRY(ProFeaturePatternStatusGet(&feature, &pattern));
    TRY(ProFeatureGroupStatusGet(&feature, &group));
    TRY(ProFeatureIsEmbedded(&feature, &embedded));
    TRY(ProFeatureIsReadonly(&feature, &readonly));
    TRY(ProFeatureVisibilityGet(&feature, &visible));
    if (pattern != PRO_PATTERN_NONE || group != PRO_GROUP_NONE || embedded || readonly || !visible) return PRO_TK_BAD_CONTEXT;
    changed = current != target;
    BridgeSetStage(resume ? "resume_suppressed_parents_first" : "suppress_active_children_first");
    if (changed && resume) TRY(ProFeatureParentsGet(&feature, &references, &count));
    if (changed && !resume) TRY(ProFeatureChildrenGet(&feature, &references, &count));
    ReplyAdd(",\"feature_id\":%d,\"previous_status\":%d,\"blocking_ids\":[", id, current);
    for (index = 0; index < count; ++index) {
        TRY(FeatureStatus(solid, references[index], &other));
        if (resume ? other != PRO_FEAT_ACTIVE : other != PRO_FEAT_SUPPRESSED)
            ReplyAdd("%s%d", blocked++ ? "," : "", references[index]);
    }
    ReplyAdd("],\"preview\":%s,\"target_status\":%d", preview ? "true" : "false", target);
    if (blocked && !preview) { status = PRO_TK_BAD_CONTEXT; goto cleanup; }
    if (changed && !preview) {
        BridgeSetStage(resume ? "resume_native_feature" : "suppress_native_feature");
        TRY(ProArrayAlloc(1, sizeof(*ids), 1, (ProArray *)&ids));
        ids[0] = id;
        status = Transition(solid, ids, resume);
        if (FeatureStatus(solid, id, &actual) != PRO_TK_NO_ERROR) {
            BridgeSetStage("feature_state_unknown_after_edit");
            status = PRO_TK_BAD_CONTEXT;
            goto cleanup;
        }
        if (status != PRO_TK_NO_ERROR || actual != target) {
            if (actual != current && (Transition(solid, ids, !resume) != PRO_TK_NO_ERROR ||
                FeatureStatus(solid, id, &actual) != PRO_TK_NO_ERROR || actual != current)) {
                BridgeSetStage("feature_state_rollback_failed");
                status = PRO_TK_GENERAL_ERROR;
            } else if (status == PRO_TK_NO_ERROR) status = PRO_TK_NO_CHANGE;
            goto cleanup;
        }
    }
    ReplyAdd(",\"status\":%d,\"changed\":%s", preview ? current : target, changed && !preview ? "true" : "false");
    status = PRO_TK_NO_ERROR;
cleanup:
    if (ids) ProArrayFree((ProArray *)&ids);
    if (references) ProArrayFree((ProArray *)&references);
    return status;
}

static const char *ConstraintName(ProConstraintType type)
{
    switch (type) {
    case PRO_CONSTRAINT_SAME_POINT: return "coincident";
    case PRO_CONSTRAINT_HORIZONTAL_ENT: return "horizontal";
    case PRO_CONSTRAINT_VERTICAL_ENT: return "vertical";
    case PRO_CONSTRAINT_PNT_ON_ENT: return "point_on_entity";
    case PRO_CONSTRAINT_TANGENT_ENTS: return "tangent";
    case PRO_CONSTRAINT_ORTHOG_ENTS: return "perpendicular";
    case PRO_CONSTRAINT_EQUAL_RADII: return "equal_radii";
    case PRO_CONSTRAINT_PARALLEL_ENTS: return "parallel";
    case PRO_CONSTRAINT_EQUAL_SEGMENTS: return "equal_length";
    case PRO_CONSTRAINT_COLLINEAR_LINES: return "collinear";
    case PRO_CONSTRAINT_SYMMETRY: return "symmetric";
    case PRO_CONSTRAINT_SAME_COORD: return "same_coordinate";
    case PRO_CONSTRAINT_SAME_Y_COORD: return "same_y";
    case PRO_CONSTRAINT_SAME_X_COORD: return "same_x";
    case PRO_CONSTRAINT_MIDDLE_POINT: return "midpoint";
    case PRO_CONSTRAINT_EQUAL_CURVATURE: return "equal_curvature";
    default: return "other";
    }
}

ProError BridgeSketchConstraints(ProSolid solid, int id)
{
    ProFeature feature;
    ProFeattype type;
    ProSection section = NULL;
    ProSectionShape shape;
    ProIntlist ids = NULL, section_ids = NULL, dimension_ids = NULL;
    ProConstraintType kind;
    ProConstraintStatus state;
    ProSectionPointType *senses = NULL;
    int *entities = NULL;
    ProRelset relations;
    ProWstring *lines = NULL;
    int count, index, ref, refs;
    ProError status;
    BridgeSetStage("read_native_sketch_constraints");
    TRY(ProFeatureInit(solid, id, &feature));
    TRY(ProFeatureTypeGet(&feature, &type));
    if (type != PRO_FEAT_CURVE) return PRO_TK_INVALID_TYPE;
    TRY(ProFeatureSectionCopy(&feature, 0, &section));
    TRY(ProSectionShapeGet(section, &shape));
    TRY(ProSectionConstraintsIdsGet(section, &ids, &count));
    ReplyAdd(",\"feature_id\":%d,\"shape_code\":%d,\"constraints\":[", id, shape);
    for (index = 0; index < count; ++index) {
        TRY(ProSectionConstraintsGet(section, ids[index], &kind, &state, &refs, &entities, &senses));
        ReplyAdd("%s{\"id\":%d,\"type\":\"%s\",\"type_code\":%d,\"enabled\":%s,\"references\":[",
                 index ? "," : "", ids[index], ConstraintName(kind), kind, state == PRO_TK_CONSTRAINT_ENABLED ? "true" : "false");
        for (ref = 0; ref < refs; ++ref)
            ReplyAdd("%s{\"entity_id\":%d,\"point_type\":%d}", ref ? "," : "", entities[ref], senses[ref]);
        ReplyAdd("]}");
        if (entities) ProArrayFree((ProArray *)&entities);
        if (senses) ProArrayFree((ProArray *)&senses);
    }
    ReplyAdd("],\"dimension_map\":[");
    TRY(ProSectionDimensionIdsGet(section, &section_ids, &dimension_ids, &count));
    for (index = 0; index < count; ++index)
        ReplyAdd("%s{\"section_id\":%d,\"dimension_id\":%d}", index ? "," : "", section_ids[index], dimension_ids[index]);
    ReplyAdd("],\"relations\":[");
    if (ProModelitemToRelset(&feature, &relations) == PRO_TK_NO_ERROR) {
        TRY(ProArrayAlloc(0, sizeof(*lines), 1, (ProArray *)&lines));
        TRY(ProRelsetRelationsGet(&relations, &lines));
        TRY(ProArraySizeGet((ProArray)lines, &count));
        for (index = 0; index < count; ++index) {
            if (index) ReplyAdd(",");
            ReplyWideString(lines[index]);
        }
    }
    ReplyAdd("]");
cleanup:
    if (lines) ProWstringproarrayFree(lines);
    if (entities) ProArrayFree((ProArray *)&entities);
    if (senses) ProArrayFree((ProArray *)&senses);
    if (ids) ProArrayFree((ProArray *)&ids);
    if (section_ids) ProArrayFree((ProArray *)&section_ids);
    if (dimension_ids) ProArrayFree((ProArray *)&dimension_ids);
    if (section) ProSectionFree(&section);
    return status;
}

static ProError ListSheetFeature(ProFeature *feature, ProError status, ProAppData data)
{
    int *count = (int *)data, number = 0, index;
    ProFeattype type;
    ProFeatStatus state;
    ProDimension *developed = NULL;
    ProGeomitem *faces = NULL;
    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProFeatureTypeGet(feature, &type));
    if (type != PRO_FEAT_WALL && type != PRO_FEAT_BEND && type != PRO_FEAT_DATUM_SURF &&
        type != PRO_FEAT_UNBEND && type != PRO_FEAT_FLAT_PAT && type != PRO_FEAT_BEND_BACK) return PRO_TK_NO_ERROR;
    TRY(ProFeatureStatusGet(feature, &state));
    ReplyAdd("%s{\"feature_id\":%d,\"type_code\":%d,\"status\":%d,\"developed_lengths\":[",
             (*count)++ ? "," : "", feature->id, type, state);
    if (state == PRO_FEAT_ACTIVE && (type == PRO_FEAT_BEND || type == PRO_FEAT_WALL)) {
        status = ProSmtFeatureDevldimsGet(feature, &developed, &faces);
        if (status == PRO_TK_NO_ERROR && developed && faces) {
            int face_count = 0;
            TRY(ProArraySizeGet((ProArray)developed, &number));
            TRY(ProArraySizeGet((ProArray)faces, &face_count));
            if (number != face_count) { status = PRO_TK_BAD_CONTEXT; goto cleanup; }
            for (index = 0; index < number; ++index) {
                double value;
                ProBoolean driven;
                TRY(ProDimensionValueGet(&developed[index], &value));
                if (!_finite(value)) { status = PRO_TK_NOT_VALID; goto cleanup; }
                TRY(ProSmtDevldimIsDriven(&developed[index], &driven));
                ReplyAdd("%s{\"dimension_id\":%d,\"surface_id\":%d,\"value_mm\":%.17g,\"driven\":%s}",
                         index ? "," : "", developed[index].id, faces[index].id, value, driven ? "true" : "false");
            }
        }
    }
    ReplyAdd("]");
    if (status != PRO_TK_NO_ERROR) ReplyAdd(",\"developed_length_error\":%d", status);
    ReplyAdd("}");
    status = PRO_TK_NO_ERROR;
cleanup:
    if (developed) ProArrayFree((ProArray *)&developed);
    if (faces) ProArrayFree((ProArray *)&faces);
    return status;
}

ProError BridgeSheetInfo(ProSolid solid)
{
    ProMdlsubtype subtype;
    ProMaterial material;
    ProDimension thickness;
    Pro3dPnt outline[2], size;
    int count = 0, axis;
    double value;
    ProError status;
    BridgeSetStage("read_sheet_metal_thickness_and_developed_lengths");
    TRY(ProMdlSubtypeGet((ProMdl)solid, &subtype));
    if (subtype != PROMDLSTYPE_PART_SHEETMETAL) return PRO_TK_INVALID_TYPE;
    TRY(ProSmtPartThicknessGet((ProPart)solid, &thickness));
    TRY(ProDimensionValueGet(&thickness, &value));
    if (!_finite(value) || value <= 0) return PRO_TK_NOT_VALID;
    ReplyAdd(",\"thickness_mm\":%.17g,\"thickness_dimension_id\":%d,\"material\":", value, thickness.id);
    if (ProMaterialCurrentGet(solid, &material) == PRO_TK_NO_ERROR) ReplyWideString(material.matl_name);
    else ReplyAdd("null");
    TRY(ProSolidOutlineGet(solid, outline));
    for (axis = 0; axis < 3; ++axis) size[axis] = outline[1][axis] - outline[0][axis];
    ReplyAdd(",\"current_size_mm\":");
    ReplyVector(size);
    ReplyAdd(",\"sheet_features\":[");
    status = ProSolidFeatVisit(solid, ListSheetFeature, NULL, &count);
    ReplyAdd("]");
cleanup:
    return status;
}
