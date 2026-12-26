#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "clearance.h"
#include "spatial_properties.h"

#define MAX_CANDIDATES 100000
#define MAX_MEASUREMENTS 512

typedef struct ScanPart {
    const BridgeBomOccurrence *instance;
    int first, second, next_second;
    ProError status;
    Pro3dPnt bounds[2];
    int bounded;
} ScanPart;

typedef struct Candidate {
    const ScanPart *first, *second;
    double lower_bound;
} Candidate;

typedef enum Verdict {
    INTERFERENCE, CONTACT_CANDIDATE, INSUFFICIENT, PASS, FAILED
} Verdict;

typedef struct Measurement {
    const Candidate *pair;
    BridgeClearance gap;
    Verdict verdict;
    ProError status;
    char stage[96];
} Measurement;

static int Under(const BridgeComponentPath *path, const BridgeComponentPath *parent)
{
    return path->length >= parent->length &&
        !memcmp(path->ids, parent->ids, (size_t)parent->length * sizeof(int));
}

static int Same(const BridgeComponentPath *first, const BridgeComponentPath *second)
{
    return first->length == second->length && Under(first, second);
}

static ProError FoundSurface(ProSurface surface, ProError status, ProAppData data)
{
    (void)surface;
    if (status == PRO_TK_NO_ERROR) *(int *)data = 1;
    return status == PRO_TK_NO_ERROR ? PRO_TK_USER_ABORT : status;
}

static void PreparePart(ProAssembly assembly, ScanPart *part, int screen)
{
    ProMdl model;
    ProMatrix frame;
    Pro3dPnt local[2];
    int found = 0;
    ProError status = BridgeComponentFrame(assembly, &part->instance->path, &model, frame);
    if (status == PRO_TK_NO_ERROR) {
        status = ProSolidSurfaceVisit((ProSolid)model, FoundSurface, NULL, &found);
        if (found && status == PRO_TK_USER_ABORT) status = PRO_TK_NO_ERROR;
        else if (status == PRO_TK_NO_ERROR) status = PRO_TK_E_NOT_FOUND;
    }
    part->status = status;
    part->bounded = status == PRO_TK_NO_ERROR && screen &&
        BridgeComputeBounds((ProSolid)model, frame, local, part->bounds) == PRO_TK_NO_ERROR;
}

static ProError SelectParts(ProAssembly assembly, const BridgeAssemblyBom *bom, const BridgeClearanceQuery *query,
                            ScanPart *parts, int *count)
{
    const BridgeComponentPath *first = &query->scope.first, *second = &query->scope.second;
    int index, found_first = !first->length, found_second = !second->length;
    *count = 0;
    for (index = 0; index < bom->occurrence_count; ++index) {
        const BridgeBomOccurrence *item = &bom->occurrences[index];
        int leaf = item->model_type == PRO_MDL_PART;
        ScanPart *part;
        if (item->feature_status != PRO_FEAT_ACTIVE || !item->available) continue;
        if (Same(&item->path, first) && (leaf || (!query->keepout && !query->single))) found_first = 1;
        if (Same(&item->path, second) && (leaf || !query->single)) found_second = 1;
        if (!leaf) continue;
        part = &parts[*count];
        part->first = Under(&item->path, first);
        part->second = Under(&item->path, second);
        if (!part->first && !part->second) continue;
        part->instance = item;
        ++(*count);
    }
    BridgeSetStage("require_active_clearance_scope_and_leaf_endpoints");
    if (!found_first || !found_second) return PRO_TK_E_NOT_FOUND;
    for (index = 0; index < *count; ++index) PreparePart(assembly, &parts[index], !query->single);
    return PRO_TK_NO_ERROR;
}

static double LowerBound(const ScanPart *first, const ScanPart *second)
{
    double squared = 0.0;
    int axis;
    if (!first->bounded || !second->bounded) return 0.0;
    for (axis = 0; axis < 3; ++axis) {
        double delta = first->bounds[0][axis] - second->bounds[1][axis];
        if (delta <= 0.0) delta = second->bounds[0][axis] - first->bounds[1][axis];
        if (delta > 0.0) squared += delta * delta;
    }
    return _finite(squared) ? sqrt(squared) : 0.0;
}

static int Excluded(const BridgeClearanceQuery *query, const BridgeComponentPath *first,
                    const BridgeComponentPath *second)
{
    int index;
    for (index = 0; index < query->excluded_count; ++index) {
        const BridgePathPair *pair = &query->excluded[index];
        if ((Same(&pair->first, first) && Same(&pair->second, second)) ||
            (Same(&pair->first, second) && Same(&pair->second, first))) return 1;
    }
    return 0;
}

static int ByBound(const void *left, const void *right)
{
    const Candidate *first = (const Candidate *)left, *second = (const Candidate *)right;
    if (first->lower_bound != second->lower_bound) return first->lower_bound < second->lower_bound ? -1 : 1;
    if (first->first != second->first) return first->first < second->first ? -1 : 1;
    return (first->second > second->second) - (first->second < second->second);
}

static ProError CollectCandidates(const BridgeClearanceQuery *query, ScanPart *parts, int count,
                                  Candidate **candidates, int *total)
{
    int left, right, excluded = 0, capacity = 0, start = -1;
    for (right = count - 1; right >= 0; --right) {
        if (!parts[right].second) continue;
        parts[right].next_second = start;
        start = right;
    }
    for (left = 0; left < count; ++left) {
        const ScanPart *first = &parts[left];
        if (!first->first) continue;
        for (right = start; right >= 0; right = parts[right].next_second) {
            const ScanPart *second = &parts[right];
            Candidate *pair;
            if (left == right || (left > right && first->second && second->first)) continue;
            if (Excluded(query, &first->instance->path, &second->instance->path)) {
                ++excluded;
                continue;
            }
            if (*total == MAX_CANDIDATES) {
                BridgeSetStage("more_than_100000_pairs_narrow_clearance_scope");
                return PRO_TK_MAX_LIMIT_REACHED;
            }
            if (*total == capacity) {
                Candidate *expanded;
                capacity = capacity ? capacity * 2 : 32;
                expanded = (Candidate *)realloc(*candidates, (size_t)capacity * sizeof(Candidate));
                if (!expanded) return PRO_TK_OUT_OF_MEMORY;
                *candidates = expanded;
            }
            pair = &(*candidates)[(*total)++];
            pair->first = first;
            pair->second = second;
            pair->lower_bound = LowerBound(first, second);
        }
    }
    if (excluded != query->excluded_count) {
        BridgeSetStage("require_unique_excluded_leaf_pairs_in_scope");
        return PRO_TK_BAD_INPUTS;
    }
    if (*total > 1) qsort(*candidates, (size_t)*total, sizeof(Candidate), ByBound);
    return PRO_TK_NO_ERROR;
}

static int BySeverity(const void *left, const void *right)
{
    const Measurement *first = (const Measurement *)left, *second = (const Measurement *)right;
    if (first->verdict != second->verdict) return (int)first->verdict - (int)second->verdict;
    if (first->verdict != FAILED && first->gap.distance_mm != second->gap.distance_mm)
        return first->gap.distance_mm < second->gap.distance_mm ? -1 : 1;
    return (first->pair > second->pair) - (first->pair < second->pair);
}

static void ReplyMeasurement(const Measurement *item)
{
    static const char *verdicts[] = {"interference", "contact_candidate", "insufficient", "pass", "failed"};
    const BridgeBomOccurrence *first = item->pair->first->instance, *second = item->pair->second->instance;
    ReplyAdd("{\"first\":");
    ReplyInterferenceComponent(&first->path, first->model_name);
    ReplyAdd(",\"second\":");
    ReplyInterferenceComponent(&second->path, second->model_name);
    ReplyAdd(",\"status\":\"%s\",\"distance_mm\":", verdicts[item->verdict]);
    if (item->status != PRO_TK_NO_ERROR)
        ReplyAdd("null,\"code\":%d,\"stage\":\"%s\"", (int)item->status, item->stage);
    else ReplyAdd("%.17g", item->gap.distance_mm);
    ReplyAdd(",\"points_mm\":");
    if (item->status == PRO_TK_NO_ERROR && item->gap.points_valid) {
        ReplyAdd("[");
        ReplyVector(item->gap.points[0]);
        ReplyAdd(",");
        ReplyVector(item->gap.points[1]);
        ReplyAdd("]");
    } else ReplyAdd("null");
    ReplyAdd(",\"volume_mm3\":");
    if (item->status == PRO_TK_NO_ERROR && item->gap.volume_valid) ReplyAdd("%.17g", item->gap.volume_mm3);
    else ReplyAdd("null");
    ReplyAdd("}");
}

static ProError ScanPairs(ProAssembly assembly, const BridgeAssemblyBom *bom, const BridgeClearanceQuery *query,
                          const Candidate *pairs, int count, Measurement *items, BridgeClearanceTarget *target)
{
    int index, measured = 0, totals[5] = {0};
    double minimum = DBL_MAX;
    for (index = 0; index < count; ++index) {
        const Candidate *pair = &pairs[index];
        Measurement *item;
        BridgeClearance *gap;
        if (pair->lower_bound > query->threshold + 1e-6 && pair->lower_bound > minimum + 1e-6) break;
        if (measured == MAX_MEASUREMENTS || (!measured && count > MAX_MEASUREMENTS &&
                pairs[MAX_MEASUREMENTS].lower_bound <= query->threshold + 1e-6)) {
            BridgeSetStage("more_than_512_measurements_narrow_clearance_scope");
            return PRO_TK_MAX_LIMIT_REACHED;
        }
        item = &items[measured++];
        item->pair = pair;
        gap = &item->gap;
        BridgeSetStage("require_metric_solid_clearance_instances");
        item->status = pair->first->status != PRO_TK_NO_ERROR ? pair->first->status : pair->second->status;
        if (item->status == PRO_TK_NO_ERROR)
            item->status = BridgeClearanceMeasure(assembly, bom, &pair->first->instance->path,
                                                  &pair->second->instance->path, gap);
        if (item->status != PRO_TK_NO_ERROR) {
            if (query->single) return item->status;
            strncpy_s(item->stage, sizeof(item->stage), BridgeCurrentStage(), _TRUNCATE);
            item->verdict = FAILED;
        } else {
            if (gap->distance_mm < minimum) minimum = gap->distance_mm;
            if (gap->interference) item->verdict = INTERFERENCE;
            else if (gap->distance_mm <= 1e-8) item->verdict = CONTACT_CANDIDATE;
            else if (gap->distance_mm + 1e-9 < query->threshold) item->verdict = INSUFFICIENT;
            else item->verdict = PASS;
        }
        ++totals[item->verdict];
    }
    if (measured > 1) qsort(items, (size_t)measured, sizeof(Measurement), BySeverity);
    if (measured && items[0].verdict != FAILED) {
        target->paths.first = items[0].pair->first->instance->path;
        target->paths.second = items[0].pair->second->instance->path;
        target->measurement = items[0].gap;
    }
    ReplyAdd(",\"threshold_mm\":%.17g,\"complete\":%s,\"pair_count\":%d,\"excluded_count\":%d,"
             "\"screened_count\":%d,\"measured_count\":%d,\"counts\":{\"interference\":%d,"
             "\"contact_candidate\":%d,\"insufficient\":%d,\"pass\":%d,\"failed\":%d},\"pairs\":[",
             query->threshold, totals[FAILED] ? "false" : "true", count, query->excluded_count,
             count - measured, measured, totals[INTERFERENCE], totals[CONTACT_CANDIDATE],
             totals[INSUFFICIENT], totals[PASS] + count - measured, totals[FAILED]);
    for (index = 0; index < measured; ++index) {
        if (index) ReplyAdd(",");
        ReplyMeasurement(&items[index]);
    }
    ReplyAdd("]");
    return PRO_TK_NO_ERROR;
}

ProError BridgeClearanceScan(ProAssembly assembly, const BridgeClearanceQuery *query, BridgeClearanceTarget *target)
{
    BridgeAssemblyBom bom;
    ScanPart *parts = NULL;
    Candidate *pairs = NULL;
    Measurement *items = NULL;
    int count = 0, total = 0;
    ProError status = BridgeClearanceBegin(assembly, &bom);
    if (status != PRO_TK_NO_ERROR) return status;
    if (bom.occurrence_count) {
        parts = (ScanPart *)calloc((size_t)bom.occurrence_count, sizeof(ScanPart));
        if (!parts) status = PRO_TK_OUT_OF_MEMORY;
    }
    if (status == PRO_TK_NO_ERROR) status = SelectParts(assembly, &bom, query, parts, &count);
    if (status == PRO_TK_NO_ERROR) status = CollectCandidates(query, parts, count, &pairs, &total);
    if (status == PRO_TK_NO_ERROR && total) {
        items = (Measurement *)calloc((size_t)(total > MAX_MEASUREMENTS ? MAX_MEASUREMENTS : total), sizeof(Measurement));
        if (!items) status = PRO_TK_OUT_OF_MEMORY;
    }
    if (status == PRO_TK_NO_ERROR) status = ScanPairs(assembly, &bom, query, pairs, total, items, target);
    free(items);
    free(pairs);
    free(parts);
    BridgeAssemblyBomFree(&bom);
    return status;
}
