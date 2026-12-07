#define WIN32_LEAN_AND_MEAN
#include <stdlib.h>
#include <string.h>
#include <ProArray.h>
#include <ProAsmcomp.h>
#include <ProAsmcomppath.h>
#include <ProFeatType.h>
#include <ProFeature.h>
#include <ProModelitem.h>
#include <ProSolid.h>
#include "bridge.h"

struct AssemblyInspectContext {
    ProAssembly assembly;
    BridgeAssemblyComponentInfo *components;
    int count;
    int capacity;
    ProError error;
};

static ProError AssemblyInspectVisit(ProFeature *feature, ProError status, ProAppData data)
{
    struct AssemblyInspectContext *context = (struct AssemblyInspectContext *)data;
    ProFeattype feature_type;
    ProAsmcomp *component;
    ProAsmcomppath component_path;
    BridgeAssemblyComponentInfo *info;
    ProAsmcompconstraint *constraints = NULL;
    ProAsmcompConstrType constraint_type;
    ProError constraint_status;
    int constraint_count = 0, constraint_index;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProFeatureTypeGet(feature, &feature_type) != PRO_TK_NO_ERROR ||
        feature_type != PRO_FEAT_COMPONENT) return PRO_TK_NO_ERROR;
    if (context->count == context->capacity) {
        int new_capacity = context->capacity ? context->capacity * 2 : 8;
        BridgeAssemblyComponentInfo *expanded = (BridgeAssemblyComponentInfo *)realloc(
            context->components, (size_t)new_capacity * sizeof(*expanded));
        if (expanded == NULL) {
            context->error = PRO_TK_OUT_OF_MEMORY;
            return context->error;
        }
        context->components = expanded;
        context->capacity = new_capacity;
    }
    info = &context->components[context->count];
    memset(info, 0, sizeof(*info));
    info->id = feature->id;
    info->type_code = (int)feature_type;
    component = (ProAsmcomp *)feature;
    if (ProAsmcompMdlNameGet(component, &info->model_type, info->model_name) != PRO_TK_NO_ERROR) {
        info->model_type = PRO_MDL_UNUSED;
        info->model_name[0] = L'\0';
    }
    if (ProAsmcompIsPlaced(component, &info->placed) != PRO_TK_NO_ERROR)
        info->placed = PRO_B_FALSE;
    if (ProAsmcompIsUnderconstrained(component, &info->underconstrained) != PRO_TK_NO_ERROR)
        info->underconstrained = PRO_B_FALSE;
    if (ProAsmcompIsFrozen(component, &info->frozen) != PRO_TK_NO_ERROR)
        info->frozen = PRO_B_FALSE;
    if (ProAsmcomppathInit((ProSolid)context->assembly, &feature->id, 1, &component_path) == PRO_TK_NO_ERROR &&
        ProAsmcomppathTrfGet(&component_path, PRO_B_TRUE, info->position) == PRO_TK_NO_ERROR)
        info->position_valid = PRO_B_TRUE;
    else
        info->position_valid = PRO_B_FALSE;
    constraint_status = ProAsmcompConstraintsGet(component, &constraints);
    if (constraint_status == PRO_TK_NO_ERROR) {
        if (ProArraySizeGet((ProArray)constraints, &constraint_count) != PRO_TK_NO_ERROR)
            constraint_count = 0;
        for (constraint_index = 0; constraint_index < constraint_count; ++constraint_index) {
            if (ProAsmcompconstraintTypeGet(constraints[constraint_index], &constraint_type) == PRO_TK_NO_ERROR &&
                constraint_type == PRO_ASM_FIX) {
                info->fixed = PRO_B_TRUE;
                break;
            }
        }
        ProAsmcompconstraintArrayFree(constraints);
    } else if (constraint_status != PRO_TK_E_NOT_FOUND) {
        constraint_count = 0;
    }
    info->constraint_count = constraint_count;
    ++context->count;
    return PRO_TK_NO_ERROR;
}

ProError BridgeAssemblyInspect(ProAssembly assembly,
                               BridgeAssemblyComponentInfo **components,
                               int *count)
{
    struct AssemblyInspectContext context;
    ProError status;

    if (assembly == NULL || components == NULL || count == NULL) return PRO_TK_BAD_INPUTS;
    *components = NULL;
    *count = 0;
    memset(&context, 0, sizeof(context));
    context.assembly = assembly;
    status = ProSolidFeatVisit((ProSolid)assembly, AssemblyInspectVisit, NULL, &context);
    if (status == PRO_TK_E_NOT_FOUND) status = PRO_TK_NO_ERROR;
    if (status == PRO_TK_NO_ERROR && context.error != PRO_TK_NO_ERROR) status = context.error;
    if (status != PRO_TK_NO_ERROR) {
        free(context.components);
        return status;
    }
    *components = context.components;
    *count = context.count;
    return PRO_TK_NO_ERROR;
}

void BridgeAssemblyInspectFree(BridgeAssemblyComponentInfo **components)
{
    if (components != NULL && *components != NULL) {
        free(*components);
        *components = NULL;
    }
}
