#define WIN32_LEAN_AND_MEAN
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <ProArray.h>
#include <ProAsmcomp.h>
#include <ProAsmcomppath.h>
#include <ProAssembly.h>
#include <ProFeatType.h>
#include <ProFeature.h>
#include <ProFit.h>
#include <ProSimprep.h>
#include "clearance.h"

struct BomContext {
    BridgeAssemblyBom *bom;
    BridgeComponentPath parent_path;
    int occurrence_capacity;
    int item_capacity;
};

static int BomModelKnown(const BridgeBomOccurrence *occurrence)
{
    return occurrence->model_name[0] != L'\0' &&
        (occurrence->model_type == PRO_MDL_PART || occurrence->model_type == PRO_MDL_ASSEMBLY);
}

static int BomOccurrenceActive(const BridgeBomOccurrence *occurrence)
{
    return occurrence->feature_status == PRO_FEAT_ACTIVE ||
        occurrence->feature_status == PRO_FEAT_UNREGENERATED;
}

static ProError BomAppendOccurrence(struct BomContext *context, const BridgeBomOccurrence *occurrence)
{
    BridgeAssemblyBom *bom = context->bom;
    if (bom->occurrence_count == context->occurrence_capacity) {
        int capacity;
        BridgeBomOccurrence *expanded;
        if (context->occurrence_capacity > INT_MAX / 2) return PRO_TK_MAX_LIMIT_REACHED;
        capacity = context->occurrence_capacity ? context->occurrence_capacity * 2 : 16;
        expanded = (BridgeBomOccurrence *)realloc(bom->occurrences, (size_t)capacity * sizeof(*expanded));
        if (expanded == NULL) return PRO_TK_OUT_OF_MEMORY;
        bom->occurrences = expanded;
        context->occurrence_capacity = capacity;
    }
    bom->occurrences[bom->occurrence_count++] = *occurrence;
    return PRO_TK_NO_ERROR;
}

static ProError BomCountOccurrence(struct BomContext *context, const BridgeBomOccurrence *occurrence)
{
    BridgeAssemblyBom *bom = context->bom;
    BridgeBomItem *item = NULL;
    int index;

    for (index = 0; index < bom->item_count; ++index) {
        BridgeBomItem *candidate = &bom->items[index];
        if (candidate->model_type == occurrence->model_type &&
            !_wcsicmp(candidate->model_name, occurrence->model_name)) {
            item = candidate;
            break;
        }
    }
    if (item == NULL) {
        if (bom->item_count == context->item_capacity) {
            int capacity;
            BridgeBomItem *expanded;
            if (context->item_capacity > INT_MAX / 2) return PRO_TK_MAX_LIMIT_REACHED;
            capacity = context->item_capacity ? context->item_capacity * 2 : 16;
            expanded = (BridgeBomItem *)realloc(bom->items, (size_t)capacity * sizeof(*expanded));
            if (expanded == NULL) return PRO_TK_OUT_OF_MEMORY;
            bom->items = expanded;
            context->item_capacity = capacity;
        }
        item = &bom->items[bom->item_count++];
        memset(item, 0, sizeof(*item));
        item->model_type = occurrence->model_type;
        wcscpy_s(item->model_name, PRO_FAMILY_NAME_SIZE, occurrence->model_name);
    }
    ++item->quantity;
    if (occurrence->available) ++item->available_quantity;
    return PRO_TK_NO_ERROR;
}

static ProError VisitBomAssembly(ProSolid solid, struct BomContext *context);

static ProError VisitBomComponent(ProFeature *feature, ProError status, ProAppData data)
{
    struct BomContext *context = (struct BomContext *)data;
    BridgeBomOccurrence occurrence;
    BridgeComponentPath previous_path;
    ProFeattype feature_type;
    ProMdl model = NULL;
    ProMdlType model_type;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProFeatureTypeGet(feature, &feature_type);
    if (status != PRO_TK_NO_ERROR) {
        context->bom->complete = PRO_B_FALSE;
        return PRO_TK_NO_ERROR;
    }
    if (feature_type != PRO_FEAT_COMPONENT) return PRO_TK_NO_ERROR;
    if (context->parent_path.length >= PRO_MAX_ASSEM_LEVEL) return PRO_TK_MAX_LIMIT_REACHED;

    memset(&occurrence, 0, sizeof(occurrence));
    occurrence.path = context->parent_path;
    occurrence.path.ids[occurrence.path.length++] = feature->id;
    if (ProFeatureStatusGet(feature, &occurrence.feature_status) != PRO_TK_NO_ERROR ||
        occurrence.feature_status == PRO_FEAT_INVALID) {
        occurrence.feature_status = PRO_FEAT_INVALID;
        context->bom->complete = PRO_B_FALSE;
    }
    if (ProAsmcompMdlNameGet((ProAsmcomp *)feature, &occurrence.model_type, occurrence.model_name) != PRO_TK_NO_ERROR) {
        occurrence.model_type = PRO_MDL_UNUSED;
        occurrence.model_name[0] = L'\0';
    }

    if (occurrence.feature_status == PRO_FEAT_ACTIVE &&
        ProAsmcompMdlGet((ProAsmcomp *)feature, &model) == PRO_TK_NO_ERROR && model != NULL &&
        ProMdlTypeGet(model, &model_type) == PRO_TK_NO_ERROR &&
        (model_type == PRO_MDL_PART || model_type == PRO_MDL_ASSEMBLY)) {
        occurrence.available = PRO_B_TRUE;
        if (!BomModelKnown(&occurrence) || occurrence.model_type != model_type) {
            occurrence.model_type = model_type;
            if (ProMdlNameGet(model, occurrence.model_name) != PRO_TK_NO_ERROR)
                occurrence.model_name[0] = L'\0';
        }
    }

    status = BomAppendOccurrence(context, &occurrence);
    if (status != PRO_TK_NO_ERROR || !BomOccurrenceActive(&occurrence)) return status;
    if (!occurrence.available || !BomModelKnown(&occurrence)) context->bom->complete = PRO_B_FALSE;
    if (BomModelKnown(&occurrence)) {
        status = BomCountOccurrence(context, &occurrence);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    if (occurrence.available && occurrence.model_type == PRO_MDL_ASSEMBLY) {
        previous_path = context->parent_path;
        context->parent_path = occurrence.path;
        status = VisitBomAssembly((ProSolid)model, context);
        context->parent_path = previous_path;
        return status;
    }
    return PRO_TK_NO_ERROR;
}

static ProError VisitBomAssembly(ProSolid solid, struct BomContext *context)
{
    ProError status = ProSolidFeatVisit(solid, VisitBomComponent, NULL, context);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

ProError BridgeAssemblyBomGet(ProAssembly assembly, BridgeAssemblyBom *bom)
{
    struct BomContext context;
    ProError status;

    if (assembly == NULL || bom == NULL) return PRO_TK_BAD_INPUTS;
    memset(bom, 0, sizeof(*bom));
    bom->complete = PRO_B_TRUE;
    memset(&context, 0, sizeof(context));
    context.bom = bom;
    BridgeSetStage("collect_recursive_assembly_bom");
    status = VisitBomAssembly((ProSolid)assembly, &context);
    if (status != PRO_TK_NO_ERROR) BridgeAssemblyBomFree(bom);
    return status;
}

void BridgeAssemblyBomFree(BridgeAssemblyBom *bom)
{
    if (bom != NULL) {
        free(bom->occurrences);
        free(bom->items);
        memset(bom, 0, sizeof(*bom));
    }
}

static ProError CheckCollisionSolid(ProSolid solid, ProMdlType type, int require_regenerated)
{
    ProSolidRegenerationStatus regeneration;
    ProError status;
    ProSimprep representation;
    ProSimprepType representation_type;

    BridgeSetStage("verify_regeneration_for_interference");
    status = ProSolidRegenerationstatusGet(solid, &regeneration);
    if (status != PRO_TK_NO_ERROR) return status;
    if (regeneration == PRO_SOLID_FAILED_REGENERATION || regeneration == PRO_SOLID_CONNECT_FAILED)
        return PRO_TK_BAD_CONTEXT;
    if (require_regenerated && regeneration != PRO_SOLID_REGENERATED) {
        BridgeSetStage("regenerate_assembly_and_components_before_clearance");
        return PRO_TK_BAD_CONTEXT;
    }
    if (type != PRO_MDL_ASSEMBLY) return PRO_TK_NO_ERROR;

    BridgeSetStage("require_master_representation_for_interference");
    status = ProSimprepActiveGet(solid, &representation);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSimprepTypeGet(&representation, &representation_type);
    if (status != PRO_TK_NO_ERROR) return status;
    if (representation_type != PRO_SIMPREP_MASTER_REP) return PRO_TK_BAD_CONTEXT;
    return PRO_TK_NO_ERROR;
}

static ProError CheckCollisionContext(ProAssembly assembly, const BridgeAssemblyBom *bom, int *part_count,
                                      int require_regenerated)
{
    ProBoolean state;
    ProError status;
    int index;

    BridgeSetStage("require_unexploded_assembly_for_interference");
    status = ProAssemblyIsExploded(assembly, &state);
    if (status != PRO_TK_NO_ERROR) return status;
    if (state) return PRO_TK_BAD_CONTEXT;
    BridgeSetStage("require_static_assembly_for_interference");
    status = ProAssemblyDynPosGet(assembly, &state);
    if (status != PRO_TK_NO_ERROR) return status;
    if (state) return PRO_TK_BAD_CONTEXT;
    BridgeSetStage("require_complete_bom_for_interference");
    if (!bom->complete) return PRO_TK_BAD_CONTEXT;

    status = CheckCollisionSolid((ProSolid)assembly, PRO_MDL_ASSEMBLY, require_regenerated);
    if (status != PRO_TK_NO_ERROR) return status;
    *part_count = 0;
    for (index = 0; index < bom->occurrence_count; ++index) {
        const BridgeBomOccurrence *occurrence = &bom->occurrences[index];
        ProAsmcomppath path;
        ProMdl model;
        ProMdlsubtype subtype;
        ProMatrix transform;

        if (!BomOccurrenceActive(occurrence)) continue;
        status = BridgeAssemblyResolvePath(assembly, &occurrence->path, &path, &model);
        if (status != PRO_TK_NO_ERROR) return status;
        status = CheckCollisionSolid((ProSolid)model, occurrence->model_type, require_regenerated);
        if (status != PRO_TK_NO_ERROR) return status;
        if (occurrence->model_type == PRO_MDL_PART) {
            status = ProMdlSubtypeGet(model, &subtype);
            if (status != PRO_TK_NO_ERROR) return status;
            if (subtype == PROMDLSTYPE_BULK) continue;
            ++(*part_count);
        }
        BridgeSetStage("require_component_positions_for_interference");
        status = ProAsmcomppathTrfGet(&path, PRO_B_TRUE, transform);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    return PRO_TK_NO_ERROR;
}

static const BridgeBomOccurrence *FindPartOccurrence(const BridgeAssemblyBom *bom, const BridgeComponentPath *path)
{
    int index;
    for (index = 0; index < bom->occurrence_count; ++index) {
        const BridgeBomOccurrence *occurrence = &bom->occurrences[index];
        if (occurrence->model_type == PRO_MDL_PART && occurrence->available &&
            occurrence->path.length == path->length &&
            !memcmp(occurrence->path.ids, path->ids, (size_t)path->length * sizeof(path->ids[0])))
            return occurrence;
    }
    return NULL;
}

ProError BridgeClearanceBegin(ProAssembly assembly, BridgeAssemblyBom *bom)
{
    int part_count;
    ProError status = BridgeAssemblyBomGet(assembly, bom);
    if (status != PRO_TK_NO_ERROR) return status;
    status = CheckCollisionContext(assembly, bom, &part_count, 1);
    if (status != PRO_TK_NO_ERROR) BridgeAssemblyBomFree(bom);
    return status;
}

static ProError ClearanceSelection(ProAssembly assembly, const BridgeComponentPath *path, ProSelection *selection)
{
    ProAsmcomppath native_path;
    ProMdl model;
    ProMdlsubtype subtype;
    ProModelitem item;
    ProError status = BridgeAssemblyResolvePath(assembly, path, &native_path, &model);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("select_clearance_part_occurrence");
    status = ProMdlSubtypeGet(model, &subtype);
    if (status != PRO_TK_NO_ERROR) return status;
    if (subtype == PROMDLSTYPE_BULK) return PRO_TK_INVALID_TYPE;
    status = ProMdlToModelitem(model, &item);
    if (status != PRO_TK_NO_ERROR) return status;
    return ProSelectionAlloc(&native_path, &item, selection);
}

static int ClearancePointsValid(const BridgeClearance *result)
{
    double squared = 0.0;
    int axis;
    for (axis = 0; axis < 3; ++axis) {
        double first = result->points[0][axis], second = result->points[1][axis];
        if (!_finite(first) || !_finite(second) || first == DBL_MAX || second == DBL_MAX) return 0;
        squared += (first - second) * (first - second);
    }
    return _finite(squared) && fabs(sqrt(squared) - result->distance_mm) <= 1e-6 * (1.0 + result->distance_mm);
}

static ProError MeasurePartSelections(ProSelection first, ProSelection second, BridgeClearance *result)
{
    ProInterferenceData overlap = NULL;
    ProBoolean interference = PRO_B_FALSE;
    ProError status;
    int axis;

    BridgeSetStage("compute_exact_pair_interference");
    status = ProFitInterferenceCompute(first, second, PRO_B_FALSE, PRO_B_FALSE, &overlap);
    if (overlap != NULL) {
        if (status == PRO_TK_NO_ERROR) {
            BridgeSetStage("compute_pair_interference_volume");
            status = ProFitInterferencevolumeCompute(overlap, &result->volume_mm3);
        }
        ProInterferenceDataFree(overlap);
        if (status != PRO_TK_NO_ERROR) return status;
        if (!_finite(result->volume_mm3) || result->volume_mm3 < 0.0) return PRO_TK_NOT_VALID;
        result->volume_valid = 1;
        if (result->volume_mm3 > 0.0) {
            result->interference = 1;
            return PRO_TK_NO_ERROR;
        }
    }
    if (status != PRO_TK_NO_ERROR) return status;

    BridgeSetStage("compute_native_part_clearance");
    result->distance_mm = -1.0;
    for (axis = 0; axis < 3; ++axis) result->points[0][axis] = result->points[1][axis] = DBL_MAX;
    status = ProFitClearanceCompute(first, PRO_FIT_INCLUDE_NONE, second, PRO_FIT_INCLUDE_NONE,
                                    PRO_FIT_WHOLE_SURFACE, NULL, PRO_B_FALSE,
                                    &result->distance_mm, NULL, &interference, result->points);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("validate_native_part_clearance");
    if (!_finite(result->distance_mm) || result->distance_mm < 0.0) return PRO_TK_NOT_VALID;
    result->points_valid = ClearancePointsValid(result);
    if (result->distance_mm > 0.0 && (interference || result->volume_valid || !result->points_valid))
        return PRO_TK_NOT_VALID;
    return PRO_TK_NO_ERROR;
}

ProError BridgeClearanceMeasure(ProAssembly assembly, const BridgeAssemblyBom *bom,
                                const BridgeComponentPath *first, const BridgeComponentPath *second,
                                BridgeClearance *result)
{
    const BridgeBomOccurrence *first_part, *second_part;
    ProSelection first_selection = NULL, second_selection = NULL;
    ProError status;

    BridgeSetStage("require_two_distinct_clearance_parts");
    if (!assembly || !bom || !first || !second || !result ||
        first->length < 1 || first->length > PRO_MAX_ASSEM_LEVEL ||
        second->length < 1 || second->length > PRO_MAX_ASSEM_LEVEL) return PRO_TK_BAD_INPUTS;
    memset(result, 0, sizeof(*result));
    first_part = FindPartOccurrence(bom, first);
    second_part = FindPartOccurrence(bom, second);
    if (!first_part || !second_part) return PRO_TK_E_NOT_FOUND;
    if (first_part == second_part) return PRO_TK_BAD_INPUTS;

    status = ClearanceSelection(assembly, first, &first_selection);
    if (status == PRO_TK_NO_ERROR) status = ClearanceSelection(assembly, second, &second_selection);
    if (status == PRO_TK_NO_ERROR) status = MeasurePartSelections(first_selection, second_selection, result);
    if (second_selection != NULL) ProSelectionFree(&second_selection);
    if (first_selection != NULL) ProSelectionFree(&first_selection);
    return status;
}

static ProError ReadInterferenceSelection(ProAssembly assembly, const BridgeAssemblyBom *bom,
                                         ProSelection selection, BridgeComponentPath *component_path,
                                         ProFamilyName model_name)
{
    ProAsmcomppath path;
    ProError status;
    const BridgeBomOccurrence *occurrence;

    status = ProSelectionAsmcomppathGet(selection, &path);
    if (status != PRO_TK_NO_ERROR) return status;
    if (path.owner != (ProSolid)assembly || path.table_num < 0 || path.table_num > PRO_MAX_ASSEM_LEVEL)
        return PRO_TK_BAD_CONTEXT;
    component_path->length = path.table_num;
    memcpy(component_path->ids, path.comp_id_table, (size_t)path.table_num * sizeof(path.comp_id_table[0]));
    occurrence = FindPartOccurrence(bom, component_path);
    if (occurrence == NULL && component_path->length < PRO_MAX_ASSEM_LEVEL) {
        ProModelitem item;
        status = ProSelectionModelitemGet(selection, &item);
        if (status == PRO_TK_NO_ERROR && item.type == PRO_FEATURE) {
            component_path->ids[component_path->length++] = item.id;
            occurrence = FindPartOccurrence(bom, component_path);
        }
    }
    if (occurrence == NULL) return PRO_TK_E_NOT_FOUND;
    wcscpy_s(model_name, PRO_FAMILY_NAME_SIZE, occurrence->model_name);
    return PRO_TK_NO_ERROR;
}

static ProError ReadInterferencePairs(ProAssembly assembly, const BridgeAssemblyBom *bom,
                                     ProInterferenceInfo *native_pairs, BridgeInterferencePair **pairs,
                                     int *count)
{
    BridgeInterferencePair *results;
    ProError status;
    int native_count, index;

    if (native_pairs == NULL) return PRO_TK_NO_ERROR;
    status = ProArraySizeGet((ProArray)native_pairs, &native_count);
    if (status != PRO_TK_NO_ERROR) return status;
    if (native_count < 0) return PRO_TK_GENERAL_ERROR;
    if (native_count == 0) return PRO_TK_NO_ERROR;
    results = (BridgeInterferencePair *)calloc((size_t)native_count, sizeof(*results));
    if (results == NULL) return PRO_TK_OUT_OF_MEMORY;

    BridgeSetStage("map_native_interference_component_paths");
    for (index = 0; index < native_count; ++index) {
        BridgeInterferencePair *pair = &results[index];
        status = ReadInterferenceSelection(assembly, bom, native_pairs[index].part_1, &pair->first_path, pair->first_name);
        if (status == PRO_TK_NO_ERROR)
            status = ReadInterferenceSelection(assembly, bom, native_pairs[index].part_2, &pair->second_path, pair->second_name);
        if (status != PRO_TK_NO_ERROR) {
            free(results);
            return status;
        }
        if (native_pairs[index].interf_data != NULL &&
            ProFitInterferencevolumeCompute(native_pairs[index].interf_data, &pair->volume_mm3) == PRO_TK_NO_ERROR &&
            _finite(pair->volume_mm3) && pair->volume_mm3 >= 0.0)
            pair->volume_valid = PRO_B_TRUE;
    }
    *pairs = results;
    *count = native_count;
    return PRO_TK_NO_ERROR;
}

ProError BridgeAssemblyInterference(ProAssembly assembly, BridgeInterferencePair **pairs, int *count)
{
    BridgeAssemblyBom bom;
    ProInterferenceInfo *native_pairs = NULL;
    ProError status;
    int part_count;

    if (assembly == NULL || pairs == NULL || count == NULL) return PRO_TK_BAD_INPUTS;
    *pairs = NULL;
    *count = 0;
    status = BridgeAssemblyBomGet(assembly, &bom);
    if (status != PRO_TK_NO_ERROR) return status;
    status = CheckCollisionContext(assembly, &bom, &part_count, 0);
    if (status == PRO_TK_NO_ERROR && part_count > 1) {
        BridgeSetStage("compute_exact_solid_interference");
        status = ProFitGlobalinterferenceCompute(assembly, PRO_FIT_PART_DETAILED, PRO_B_FALSE,
                                                 PRO_B_FALSE, PRO_B_FALSE, &native_pairs);
        if (status == PRO_TK_NO_ERROR) status = ReadInterferencePairs(assembly, &bom, native_pairs, pairs, count);
    }
    if (native_pairs != NULL) ProInterferenceInfoProarrayFree(native_pairs);
    BridgeAssemblyBomFree(&bom);
    return status;
}

void BridgeAssemblyInterferenceFree(BridgeInterferencePair **pairs)
{
    if (pairs != NULL) {
        free(*pairs);
        *pairs = NULL;
    }
}
