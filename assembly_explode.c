#define WIN32_LEAN_AND_MEAN
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <ProArray.h>
#include <ProAssembly.h>
#include <ProExpldstate.h>
#include <ProWindows.h>
#include "bridge.h"

struct ExplodeLookup {
    const wchar_t *name;
    int id;
    ProExpldstate state;
};

struct ExplodeDisplay {
    ProBoolean exploded;
    int active_valid;
    ProExpldstate active;
};

static ProError FindExplodeView(ProGeomitem *item, ProError status, ProAppData data)
{
    struct ExplodeLookup *lookup = (struct ExplodeLookup *)data;
    ProName name;

    if (status != PRO_TK_NO_ERROR) return status;
    if (lookup->name != NULL) {
        status = ProExpldstateNameGet(item, name);
        if (status != PRO_TK_NO_ERROR) return status;
        if (_wcsicmp(name, lookup->name)) return PRO_TK_NO_ERROR;
    } else if (item->id != lookup->id) return PRO_TK_NO_ERROR;
    lookup->state = *item;
    return PRO_TK_E_FOUND;
}

static ProError LookupExplodeView(ProAssembly assembly, const wchar_t *name, int id, ProExpldstate *view)
{
    struct ExplodeLookup lookup = {0};
    ProError status;

    lookup.name = name;
    lookup.id = id;
    status = ProSolidExpldstateVisit((ProSolid)assembly, FindExplodeView, NULL, &lookup);
    if (status == PRO_TK_E_FOUND) {
        *view = lookup.state;
        return PRO_TK_NO_ERROR;
    }
    return status == PRO_TK_NO_ERROR ? PRO_TK_E_NOT_FOUND : status;
}

static ProError ReadExplodeDisplay(ProAssembly assembly, struct ExplodeDisplay *display)
{
    ProError status;

    memset(display, 0, sizeof(*display));
    status = ProAssemblyIsExploded(assembly, &display->exploded);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProExpldstateActiveGet((ProSolid)assembly, &display->active);
    display->active_valid = status == PRO_TK_NO_ERROR;
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static void RepaintExplodeAssembly(ProAssembly assembly)
{
    int window;
    if (ProMdlWindowGet((ProMdl)assembly, &window) == PRO_TK_NO_ERROR) ProWindowRepaint(window);
}

static ProError SetExploded(ProAssembly assembly, ProBoolean exploded)
{
    ProError status = exploded ? ProAssemblyExplode(assembly) : ProAssemblyUnexplode(assembly);
    return status == PRO_TK_NO_CHANGE ? PRO_TK_NO_ERROR : status;
}

static ProError ActivateExplodeView(ProAssembly assembly, ProExpldstate *state, int refresh)
{
    struct ExplodeDisplay display;
    ProError status;

    if (refresh) {
        status = SetExploded(assembly, PRO_B_FALSE);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    status = ProExpldstateActivate((ProSolid)assembly, state);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_NO_CHANGE) return status;
    status = ReadExplodeDisplay(assembly, &display);
    if (status != PRO_TK_NO_ERROR) return status;
    if (!display.exploded) {
        status = SetExploded(assembly, PRO_B_TRUE);
        if (status != PRO_TK_NO_ERROR) return status;
        status = ProExpldstateActivate((ProSolid)assembly, state);
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_NO_CHANGE) return status;
        status = ReadExplodeDisplay(assembly, &display);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    if (!display.exploded || !display.active_valid || display.active.id != state->id)
        return PRO_TK_GENERAL_ERROR;
    RepaintExplodeAssembly(assembly);
    return PRO_TK_NO_ERROR;
}

static ProError RestoreExplodeDisplay(ProAssembly assembly, const struct ExplodeDisplay *previous, int refresh)
{
    struct ExplodeDisplay current;
    ProExpldstate named;
    ProError status;

    status = ReadExplodeDisplay(assembly, &current);
    if (status != PRO_TK_NO_ERROR) return status;
    if (!refresh && current.exploded == previous->exploded &&
        current.active_valid == previous->active_valid &&
        (!previous->active_valid || current.active.id == previous->active.id)) return PRO_TK_NO_ERROR;
    status = previous->active_valid ? LookupExplodeView(assembly, NULL, previous->active.id, &named) : PRO_TK_E_NOT_FOUND;
    if (status == PRO_TK_NO_ERROR) {
        if (previous->exploded) return ActivateExplodeView(assembly, &named, 1);
        status = ProExpldstateActivate((ProSolid)assembly, &named);
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_NO_CHANGE) return status;
    } else if (status != PRO_TK_E_NOT_FOUND) return status;
    if (previous->exploded) {
        status = SetExploded(assembly, PRO_B_FALSE);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    status = SetExploded(assembly, previous->exploded);
    if (status == PRO_TK_NO_ERROR) RepaintExplodeAssembly(assembly);
    return status;
}

static ProError BuildExplodeMoves(ProAssembly assembly, const BridgeExplodeTranslation *moves,
                                  int count, ProExpldAnimMoveData **native)
{
    ProError status;
    int index;

    status = ProArrayAlloc(0, sizeof(**native), count, (ProArray *)native);
    if (status != PRO_TK_NO_ERROR) return status;
    for (index = 0; index < count; ++index) {
        ProAsmcomppath path, *component_set = NULL;
        ProMdl model;
        ProVector translation;
        double length;
        ProExpldAnimMoveData move = {0};

        memcpy(translation, moves[index].translation, sizeof(translation));
        length = _hypot(_hypot(translation[0], translation[1]), translation[2]);
        if (!_finite(translation[0]) || !_finite(translation[1]) || !_finite(translation[2]) ||
            !_finite(length) || length == 0.0 || moves[index].path.length < 1) return PRO_TK_BAD_INPUTS;
        status = BridgeAssemblyResolvePath(assembly, &moves[index].path, &path, &model);
        if (status != PRO_TK_NO_ERROR) return status;
        status = ProArrayAlloc(1, sizeof(*component_set), 1, (ProArray *)&component_set);
        if (status != PRO_TK_NO_ERROR) return status;
        component_set[0] = path;
        status = ProExpldAnimDataTranslatemoveInit(translation, component_set, &move);
        if (component_set != move.comp_set) ProArrayFree((ProArray *)&component_set);
        if (status == PRO_TK_NO_ERROR)
            status = ProArrayObjectAdd((ProArray *)native, -1, 1, &move);
        if (status != PRO_TK_NO_ERROR) {
            if (move.comp_set != NULL) ProArrayFree((ProArray *)&move.comp_set);
            return status;
        }
    }
    return PRO_TK_NO_ERROR;
}

ProError BridgeAssemblyExplodeCreate(ProAssembly assembly, ProName name,
                                     const BridgeExplodeTranslation *moves, int count, int replace, int activate)
{
    ProExpldAnimMoveData *native = NULL, *previous_moves = NULL;
    ProExpldstate state;
    struct ExplodeDisplay previous_display;
    ProError status, recovery, display_recovery;
    int existing, refresh;

    if (assembly == NULL || name == NULL || !name[0] || moves == NULL || count < 1 ||
        count > BRIDGE_MAX_EXPLODE_MOVES || (replace != 0 && replace != 1) ||
        (activate != 0 && activate != 1)) return PRO_TK_BAD_INPUTS;
    BridgeSetStage("lookup_native_exploded_view");
    status = LookupExplodeView(assembly, name, 0, &state);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
    existing = status == PRO_TK_NO_ERROR;
    if (existing && !replace) return PRO_TK_E_FOUND;

    BridgeSetStage("validate_exploded_view_moves");
    status = BuildExplodeMoves(assembly, moves, count, &native);
    if (status != PRO_TK_NO_ERROR) goto cleanup;
    BridgeSetStage("capture_exploded_view_display");
    status = ReadExplodeDisplay(assembly, &previous_display);
    if (status != PRO_TK_NO_ERROR) goto cleanup;
    refresh = existing && previous_display.exploded && previous_display.active_valid &&
              previous_display.active.id == state.id;

    if (existing) {
        BridgeSetStage("read_previous_exploded_view_moves");
        status = ProExpldstateMovesGet(&state, &previous_moves);
        if (status != PRO_TK_NO_ERROR) goto cleanup;
        BridgeSetStage("update_native_exploded_view");
        status = ProExpldstateMovesSet(&state, native);
    } else {
        BridgeSetStage("create_native_exploded_view");
        status = ProExpldstateCreate((ProSolid)assembly, name, native, &state);
        if (status != PRO_TK_NO_ERROR) goto cleanup;
    }
    if (status == PRO_TK_NO_ERROR || status == PRO_TK_NO_CHANGE) {
        BridgeSetStage("display_native_exploded_view");
        status = activate || refresh ? ActivateExplodeView(assembly, &state, refresh) :
                                      RestoreExplodeDisplay(assembly, &previous_display, 0);
    }
    if (status == PRO_TK_NO_ERROR) {
        if (activate || refresh) BridgeRefitCurrentView((ProMdl)assembly);
        goto cleanup;
    }

    recovery = existing ? ProExpldstateMovesSet(&state, previous_moves) : ProExpldstateDelete(&state);
    display_recovery = RestoreExplodeDisplay(assembly, &previous_display, refresh);
    if ((recovery != PRO_TK_NO_ERROR && recovery != PRO_TK_NO_CHANGE) || display_recovery != PRO_TK_NO_ERROR) {
        BridgeSetStage("exploded_view_rollback_failed");
        status = display_recovery != PRO_TK_NO_ERROR ? display_recovery : recovery;
    }

cleanup:
    if (previous_moves != NULL) ProExpldanimmovedataProarrayFree(previous_moves);
    if (native != NULL) ProExpldanimmovedataProarrayFree(native);
    return status;
}

ProError BridgeAssemblyExplodeShow(ProAssembly assembly, ProName name)
{
    struct ExplodeDisplay previous;
    ProExpldstate state;
    ProError status, recovery;

    if (assembly == NULL || name == NULL || !name[0]) return PRO_TK_BAD_INPUTS;
    BridgeSetStage("lookup_native_exploded_view");
    status = LookupExplodeView(assembly, name, 0, &state);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("capture_exploded_view_display");
    status = ReadExplodeDisplay(assembly, &previous);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("activate_native_exploded_view");
    status = ActivateExplodeView(assembly, &state, 0);
    if (status == PRO_TK_NO_ERROR) {
        BridgeRefitCurrentView((ProMdl)assembly);
        return status;
    }
    recovery = RestoreExplodeDisplay(assembly, &previous, 0);
    if (recovery == PRO_TK_NO_ERROR) return status;
    BridgeSetStage("exploded_view_rollback_failed");
    return recovery;
}

ProError BridgeAssemblyUnexplode(ProAssembly assembly)
{
    ProError status;

    if (assembly == NULL) return PRO_TK_BAD_INPUTS;
    BridgeSetStage("restore_native_assembled_view");
    status = SetExploded(assembly, PRO_B_FALSE);
    if (status == PRO_TK_NO_ERROR) {
        RepaintExplodeAssembly(assembly);
        BridgeRefitCurrentView((ProMdl)assembly);
    }
    return status;
}

static ProError CollectExplodeView(ProGeomitem *item, ProError status, ProAppData data)
{
    if (status != PRO_TK_NO_ERROR) return status;
    return ProArrayObjectAdd((ProArray *)data, -1, 1, item);
}

static ProError ReadExplodeMove(const ProExpldAnimMoveData *native, BridgeExplodeMoveInfo *move)
{
    int path_count, index;
    ProError status;

    move->type = native->move.move_type;
    move->value = native->move.value;
    memcpy(move->origin, native->move.direction.start_point, sizeof(move->origin));
    memcpy(move->direction, native->move.direction.dir_vector, sizeof(move->direction));
    if (native->comp_set == NULL) return PRO_TK_NO_ERROR;
    status = ProArraySizeGet((ProArray)native->comp_set, &path_count);
    if (status != PRO_TK_NO_ERROR || !path_count) return status;
    move->paths = (BridgeComponentPath *)calloc((size_t)path_count, sizeof(*move->paths));
    if (move->paths == NULL) return PRO_TK_OUT_OF_MEMORY;
    move->path_count = path_count;
    for (index = 0; index < path_count; ++index) {
        const ProAsmcomppath *source = &native->comp_set[index];
        BridgeComponentPath *path = &move->paths[index];
        if (source->table_num < 1 || source->table_num > PRO_MAX_ASSEM_LEVEL) return PRO_TK_BAD_INPUTS;
        path->length = source->table_num;
        memcpy(path->ids, source->comp_id_table, (size_t)path->length * sizeof(path->ids[0]));
    }
    return PRO_TK_NO_ERROR;
}

static ProError ReadExplodeView(ProExpldstate *state, BridgeExplodeView *view)
{
    ProExpldAnimMoveData *moves = NULL;
    ProError status;
    int count = 0, index;

    view->id = state->id;
    status = ProExpldstateNameGet(state, view->name);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProExpldstateMovesGet(state, &moves);
    if (status == PRO_TK_NO_ERROR && moves != NULL) status = ProArraySizeGet((ProArray)moves, &count);
    if (status == PRO_TK_NO_ERROR && count > 0) {
        view->moves = (BridgeExplodeMoveInfo *)calloc((size_t)count, sizeof(*view->moves));
        if (view->moves == NULL) status = PRO_TK_OUT_OF_MEMORY;
        else {
            view->move_count = count;
            for (index = 0; index < count && status == PRO_TK_NO_ERROR; ++index)
                status = ReadExplodeMove(&moves[index], &view->moves[index]);
        }
    }
    if (moves != NULL) ProExpldanimmovedataProarrayFree(moves);
    return status;
}

ProError BridgeAssemblyExplodeViewsGet(ProAssembly assembly, BridgeExplodeViews *views)
{
    struct ExplodeDisplay display;
    ProExpldstate *states = NULL;
    ProError status;
    int count = 0, index;

    if (assembly == NULL || views == NULL) return PRO_TK_BAD_INPUTS;
    memset(views, 0, sizeof(*views));
    BridgeSetStage("inspect_native_exploded_views");
    status = ReadExplodeDisplay(assembly, &display);
    if (status != PRO_TK_NO_ERROR) return status;
    views->exploded = display.exploded;
    status = ProArrayAlloc(0, sizeof(*states), 4, (ProArray *)&states);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSolidExpldstateVisit((ProSolid)assembly, CollectExplodeView, NULL, &states);
    if (status == PRO_TK_NO_ERROR || status == PRO_TK_E_NOT_FOUND)
        status = ProArraySizeGet((ProArray)states, &count);
    if (status == PRO_TK_NO_ERROR && count > 0) {
        views->views = (BridgeExplodeView *)calloc((size_t)count, sizeof(*views->views));
        if (views->views == NULL) status = PRO_TK_OUT_OF_MEMORY;
        else {
            views->view_count = count;
            for (index = 0; index < count && status == PRO_TK_NO_ERROR; ++index) {
                BridgeExplodeView *view = &views->views[index];
                status = ReadExplodeView(&states[index], view);
                if (status == PRO_TK_NO_ERROR && display.active_valid && display.active.id == view->id)
                    wcscpy_s(views->active_name, PRO_NAME_SIZE, view->name);
            }
        }
    }
    ProArrayFree((ProArray *)&states);
    if (status != PRO_TK_NO_ERROR) BridgeAssemblyExplodeViewsFree(views);
    return status;
}

void BridgeAssemblyExplodeViewsFree(BridgeExplodeViews *views)
{
    int view_index, move_index;

    if (views == NULL) return;
    for (view_index = 0; view_index < views->view_count; ++view_index) {
        BridgeExplodeView *view = &views->views[view_index];
        for (move_index = 0; move_index < view->move_count; ++move_index)
            free(view->moves[move_index].paths);
        free(view->moves);
    }
    free(views->views);
    memset(views, 0, sizeof(*views));
}
