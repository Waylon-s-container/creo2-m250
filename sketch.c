#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "feature_edit.h"

#include <ProArray.h>
#include <ProContour.h>
#include <ProCurve.h>
#include <ProDimension.h>
#include <ProDtmCrv.h>
#include <ProEdge.h>
#include <ProElemId.h>
#include <ProElement.h>
#include <ProElempath.h>
#include <ProExtrude.h>
#include <ProFeatForm.h>
#include <ProFeatType.h>
#include <ProGeomitemdata.h>
#include <ProMdl.h>
#include <ProModelitem.h>
#include <ProReference.h>
#include <ProRelSet.h>
#include <ProSecdim.h>
#include <ProSection.h>
#include <ProSolid.h>
#include <ProStdSection.h>
#include <ProUtil.h>

#define TRY(call) if ((status = (call)) != PRO_TK_NO_ERROR) goto cleanup
#define SKETCH_PI 3.14159265358979323846

typedef struct OriginDatums {
    ProModelitem planes[3];
} OriginDatums;

typedef struct SketchSupport {
    ProSolid solid;
    ProPlanedata frame;
    ProGeomitem plane;
    ProGeomitem orientation;
    ProGeomitem references[2];
    Pro2dPnt first_normal;
    double orientation_score;
    double separation;
    int parent_id;
} SketchSupport;

enum RectangleEdge { RECT_BOTTOM, RECT_RIGHT, RECT_TOP, RECT_LEFT, RECT_EDGE_COUNT };
enum RectangleDimension { RECT_WIDTH, RECT_HEIGHT, RECT_X_OFFSET, RECT_Y_OFFSET, RECT_DIMENSION_COUNT };

typedef struct RectangleSection {
    int edges[RECT_EDGE_COUNT];
    int dimensions[RECT_DIMENSION_COUNT];
} RectangleSection;

static ProError add_compound(ProElement parent, ProElemId id, ProElement *child)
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
    ProError status;
    ProElement child = NULL;

    TRY(ProElementAlloc(id, &child));
    TRY(ProElementIntegerSet(child, value));
    TRY(ProElemtreeElementAdd(parent, NULL, child));
    return PRO_TK_NO_ERROR;

cleanup:
    if (child != NULL) ProElementFree(&child);
    return status;
}

static ProError add_reference(ProElement parent, ProElemId id, ProSelection selection)
{
    ProError status;
    ProElement child = NULL;
    ProReference reference = NULL;

    TRY(ProSelectionToReference(selection, &reference));
    TRY(ProElementAlloc(id, &child));
    TRY(ProElementReferenceSet(child, reference));
    TRY(ProElemtreeElementAdd(parent, NULL, child));
    child = NULL;

cleanup:
    if (child != NULL) ProElementFree(&child);
    if (reference != NULL) ProReferenceFree(reference);
    return status;
}

static ProError make_placement(ProSolid solid, ProSelection *selection)
{
    ProModelitem model_item;
    ProError status = ProMdlToModelitem((ProMdl)solid, &model_item);
    if (status != PRO_TK_NO_ERROR) return status;
    return ProSelectionAlloc(NULL, &model_item, selection);
}

static ProError check_active(ProFeature *feature)
{
    ProBoolean incomplete;
    ProFeatStatus feature_status;
    unsigned int flags;
    ProError status;

    TRY(ProFeatureIsIncomplete(feature, &incomplete));
    TRY(ProFeatureStatusGet(feature, &feature_status));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    if (incomplete == PRO_B_TRUE || feature_status != PRO_FEAT_ACTIVE ||
        (flags & (PRO_FEAT_STAT_FAILED | PRO_FEAT_STAT_UNREGENERATED |
                  PRO_FEAT_STAT_CHILD_OF_FAILED | PRO_FEAT_STAT_CHILD_OF_EXT_FAILED))) {
        return PRO_TK_GENERAL_ERROR;
    }

cleanup:
    return status;
}

static ProError remove_failed_feature(ProSolid solid, int id)
{
    ProFeatureDeleteOptions options[] = { PRO_FEAT_DELETE_NO_OPTS };
    return ProFeatureDelete(solid, &id, 1, options, 1);
}

static ProError set_dimension_label(ProDimension *dimension, const char *prefix, int feature_id)
{
    ProCharName ascii;
    ProName symbol;

    if (sprintf_s(ascii, sizeof(ascii), "%s_%d", prefix, feature_id) < 0) return PRO_TK_BAD_INPUTS;
    ProStringToWstring(symbol, ascii);
    return ProDimensionSymbolSet(dimension, symbol);
}

static ProError plane_get(ProGeomitem *item, ProPlanedata *plane)
{
    ProGeomitemdata *data = NULL;
    ProError status = ProGeomitemdataGet(item, &data);

    if (status == PRO_TK_NO_ERROR) {
        if (data != NULL && data->data.p_surface_data != NULL &&
            data->data.p_surface_data->type == PRO_SRF_PLANE) {
            *plane = data->data.p_surface_data->srf_shape.plane;
        } else {
            status = PRO_TK_INVALID_TYPE;
        }
    }
    if (data != NULL) ProGeomitemdataFree(&data);
    return status;
}

static ProError find_datum_plane(ProGeomitem *item, ProError status, ProAppData data)
{
    OriginDatums *datums = (OriginDatums *)data;
    ProPlanedata plane;
    double distance;
    int axis;

    if (status != PRO_TK_NO_ERROR || plane_get(item, &plane) != PRO_TK_NO_ERROR) {
        return PRO_TK_NO_ERROR;
    }
    distance = plane.origin[0] * plane.e3[0] + plane.origin[1] * plane.e3[1] +
               plane.origin[2] * plane.e3[2];
    if (fabs(distance) > 1e-6) return PRO_TK_NO_ERROR;

    for (axis = 0; axis < 3; ++axis) {
        if (fabs(plane.e3[axis]) > 1.0 - 1e-9 && datums->planes[axis].owner == NULL) {
            datums->planes[axis] = *item;
        }
    }
    return PRO_TK_NO_ERROR;
}

static ProError find_datum_feature(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeattype type;
    ProFeatStatus feature_status;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProFeatureTypeGet(feature, &type) != PRO_TK_NO_ERROR || type != PRO_FEAT_DATUM ||
        ProFeatureStatusGet(feature, &feature_status) != PRO_TK_NO_ERROR ||
        feature_status != PRO_FEAT_ACTIVE) {
        return PRO_TK_NO_ERROR;
    }
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, find_datum_plane, NULL, data);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static double dot(const double *first, const double *second)
{
    return first[0] * second[0] + first[1] * second[1] + first[2] * second[2];
}

static void consider_orientation(SketchSupport *support, ProGeomitem *item, double score)
{
    if (support->orientation.owner == NULL || score > support->orientation_score) {
        support->orientation = *item;
        support->orientation_score = score;
    }
}

static void consider_reference(SketchSupport *support, ProGeomitem *item, double normal_u, double normal_v)
{
    double length = _hypot(normal_u, normal_v);
    double separation;

    if (length <= 1e-6) return;
    normal_u /= length;
    normal_v /= length;
    if (support->references[0].owner == NULL) {
        support->references[0] = *item;
        support->first_normal[0] = normal_u;
        support->first_normal[1] = normal_v;
    } else {
        separation = fabs(support->first_normal[0] * normal_v - support->first_normal[1] * normal_u);
        if (separation > 1e-5 && separation > support->separation + 1e-8) {
            support->references[1] = *item;
            support->separation = separation;
        }
    }
}

static ProError visit_support_datum_plane(ProGeomitem *item, ProError status, ProAppData data)
{
    SketchSupport *support = (SketchSupport *)data;
    ProPlanedata datum;
    double normal_u, normal_v, in_plane;

    if (status != PRO_TK_NO_ERROR) return status;
    if (item->id == support->plane.id || plane_get(item, &datum) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    normal_u = dot(datum.e3, support->frame.e1);
    normal_v = dot(datum.e3, support->frame.e2);
    in_plane = _hypot(normal_u, normal_v);
    if (in_plane <= 1e-6) return PRO_TK_NO_ERROR;
    if (fabs(dot(datum.e3, support->frame.e3)) <= 1e-8) {
        consider_orientation(support, item, 3.0);
        consider_reference(support, item, normal_u, normal_v);
    } else {
        consider_orientation(support, item, in_plane);
    }
    return PRO_TK_NO_ERROR;
}

static ProError visit_support_datum(ProFeature *feature, ProError status, ProAppData data)
{
    ProFeattype type;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProFeatureTypeGet(feature, &type) != PRO_TK_NO_ERROR || type != PRO_FEAT_DATUM ||
        check_active(feature) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, visit_support_datum_plane, NULL, data);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static ProError visit_support_edge(ProEdge edge, ProError status, ProAppData data)
{
    SketchSupport *support = (SketchSupport *)data;
    ProGeomitem item;
    ProEnttype type;
    ProPoint3d first, last;
    ProVector direction;
    int axis;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProEdgeTypeGet(edge, &type) != PRO_TK_NO_ERROR || type != PRO_ENT_LINE) return PRO_TK_NO_ERROR;
    TRY(ProEdgeXyzdataEval(edge, 0.0, first, NULL, NULL, NULL));
    TRY(ProEdgeXyzdataEval(edge, 1.0, last, NULL, NULL, NULL));
    for (axis = 0; axis < 3; ++axis) direction[axis] = last[axis] - first[axis];
    TRY(ProEdgeToGeomitem(support->solid, edge, &item));
    consider_orientation(support, &item, 2.0);
    consider_reference(support, &item, -dot(direction, support->frame.e2), dot(direction, support->frame.e1));

cleanup:
    return status;
}

static ProError visit_support_boundary(ProContour contour, ProError status, ProAppData data)
{
    SketchSupport *support = (SketchSupport *)data;
    ProContourTraversal traversal;
    ProSurface surface;

    if (status != PRO_TK_NO_ERROR) return status;
    TRY(ProContourTraversalGet(contour, &traversal));
    if (traversal != PRO_CONTOUR_TRAV_EXTERNAL) return PRO_TK_NO_ERROR;
    TRY(ProGeomitemToSurface(&support->plane, &surface));
    status = ProContourEdgeVisit(surface, contour, visit_support_edge, NULL, data);

cleanup:
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static ProError find_solid_face(ProSurface surface, ProError status, ProAppData data)
{
    int *found = (int *)data;
    int id;

    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSurfaceIdGet(surface, &id);
    if (status != PRO_TK_NO_ERROR) return status;
    return id == *found ? PRO_TK_E_FOUND : PRO_TK_NO_ERROR;
}

static ProError locate_sketch_support(SketchSupport *support, const BridgeSketchPlacement *placement)
{
    OriginDatums datums = {0};
    ProSurface surface;
    ProFeature owner;
    ProFeattype type;
    ProError status;
    int id;

    if (placement == NULL || placement->surface_id < 0 || placement->datum_plane_id < 0 ||
        (placement->surface_id > 0 && placement->datum_plane_id > 0)) return PRO_TK_BAD_INPUTS;
    if (placement->surface_id == 0 && placement->datum_plane_id == 0) {
        BridgeSetStage("find the three origin datum planes");
        TRY(ProSolidFeatVisit(support->solid, find_datum_feature, NULL, &datums));
        if (datums.planes[0].owner == NULL || datums.planes[1].owner == NULL ||
            datums.planes[2].owner == NULL) return PRO_TK_E_NOT_FOUND;
        support->frame.e1[0] = support->frame.e2[1] = support->frame.e3[2] = 1.0;
        support->references[0] = datums.planes[0];
        support->references[1] = datums.planes[1];
        support->plane = datums.planes[2];
        support->orientation = datums.planes[1];
        return PRO_TK_NO_ERROR;
    }

    BridgeSetStage(placement->surface_id > 0 ? "find the planar solid sketch face" : "find the active sketch datum plane");
    id = placement->surface_id > 0 ? placement->surface_id : placement->datum_plane_id;
    TRY(ProSurfaceInit((ProMdl)support->solid, id, &surface));
    TRY(ProSurfaceToGeomitem(support->solid, surface, &support->plane));
    TRY(plane_get(&support->plane, &support->frame));
    if (placement->surface_id > 0) {
        status = ProSolidSurfaceVisit(support->solid, find_solid_face, NULL, &id);
        if (status != PRO_TK_E_FOUND) return status == PRO_TK_NO_ERROR ? PRO_TK_INVALID_TYPE : status;
    }
    TRY(ProGeomitemFeatureGet(&support->plane, &owner));
    TRY(check_active(&owner));
    TRY(ProFeatureTypeGet(&owner, &type));
    if (placement->datum_plane_id > 0 && type != PRO_FEAT_DATUM) return PRO_TK_INVALID_TYPE;
    support->parent_id = owner.id;

    BridgeSetStage("find native sketch orientation and placement references");
    status = ProSolidFeatVisit(support->solid, visit_support_datum, NULL, support);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
    if (placement->surface_id > 0 && (support->orientation_score < 2.0 || support->separation < 0.99)) {
        status = ProSurfaceContourVisit(surface, visit_support_boundary, NULL, support);
        if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
    }
    return PRO_TK_NO_ERROR;

cleanup:
    return status;
}

static ProError get_sketcher(ProElement tree, ProSection *section)
{
    ProElempath path = NULL;
    ProElempathItem items[2];
    ProElement sketcher;
    ProAppData value = NULL;
    ProError status;

    items[0].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[0].path_item.elem_id = PRO_E_STD_SECTION;
    items[1].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[1].path_item.elem_id = PRO_E_SKETCHER;
    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, items, 2));
    TRY(ProElemtreeElementGet(tree, path, &sketcher));
    TRY(ProElementSpecialvalueGet(sketcher, NULL, &value));
    if (value == NULL) status = PRO_TK_GENERAL_ERROR;
    *section = (ProSection)value;

cleanup:
    if (path != NULL) ProElempathFree(&path);
    return status;
}

static void model_point(const ProPlanedata *frame, double u, double v, ProPoint3d point)
{
    int axis;

    for (axis = 0; axis < 3; ++axis) point[axis] = frame->origin[axis] + u * frame->e1[axis] + v * frame->e2[axis];
}

static void to_sketch(ProMatrix location, const ProPlanedata *frame, double u, double v, Pro2dPnt point)
{
    ProPoint3d delta;
    int axis;

    model_point(frame, u, v, delta);
    for (axis = 0; axis < 3; ++axis) delta[axis] -= location[3][axis];
    point[0] = dot(delta, location[0]);
    point[1] = dot(delta, location[1]);
}

static ProError sketch_location(ProSection section, const ProPlanedata *frame, ProMatrix location)
{
    ProVector delta;
    ProError status = ProSectionLocationGet(section, location);
    int axis;

    if (status != PRO_TK_NO_ERROR) return status;
    for (axis = 0; axis < 3; ++axis) delta[axis] = location[3][axis] - frame->origin[axis];
    if (!(fabs(dot(location[2], frame->e3)) >= 1.0 - 1e-8 && fabs(dot(delta, frame->e3)) <= 1e-5)) {
        BridgeSetStage("verify that Creo placed the sketch on the requested plane");
        return PRO_TK_GENERAL_ERROR;
    }
    return PRO_TK_NO_ERROR;
}

static int near_point(const double *first, const double *second, double tolerance)
{
    return fabs(first[0] - second[0]) <= tolerance && fabs(first[1] - second[1]) <= tolerance;
}

static int near_model_point(const double *first, const double *second, double tolerance)
{
    return near_point(first, second, tolerance) && fabs(first[2] - second[2]) <= tolerance;
}

static void report_section_error(ProWSecerror *errors, const char *stage)
{
    static char detail[PRO_PATH_SIZE * 4];
    ProMsg message;
    char text[PRO_PATH_SIZE * 3];
    int count, entity;

    BridgeSetStage(stage);
    if (ProSecerrorCount(errors, &count) != PRO_TK_NO_ERROR || count <= 0 ||
        ProSecerrorMsgGet(*errors, 0, message) != PRO_TK_NO_ERROR) return;
    message[PRO_PATH_SIZE - 1] = L'\0';
    if (!WideCharToMultiByte(CP_UTF8, 0, message, -1, text, sizeof(text), NULL, NULL)) return;
    if (ProSecerrorItemGet(*errors, 0, &entity) == PRO_TK_NO_ERROR) {
        sprintf_s(detail, sizeof(detail), "%s [entity %d: %s]", stage, entity, text);
    } else {
        sprintf_s(detail, sizeof(detail), "%s [%s]", stage, text);
    }
    BridgeSetStage(detail);
}

static ProError project_references(ProSection section, ProSelection *references, int *projections)
{
    ProError status = PRO_TK_NO_ERROR;
    int axis;

    BridgeSetStage("project native placement references into the sketch");
    for (axis = 0; axis < 2; ++axis) {
        projections[axis] = -1;
        if (references[axis] != NULL) TRY(ProSectionEntityFromProjection(section, references[axis], &projections[axis]));
    }

cleanup:
    return status;
}

static ProError dimension_center(ProSection section, int *projections, int entity, const double *center,
                                 double scale, int *offsets, double *distances)
{
    ProSectionPointType senses[] = { PRO_ENT_WHOLE, PRO_ENT_CENTER };
    Pro2dPnt label;
    Pro2dLinedef *line;
    Pro2dEntdef *reference;
    ProError status = PRO_TK_NO_ERROR;
    double dx, dy, length, normal_x, normal_y, distance;
    int axis, references[2];

    BridgeSetStage("anchor the profile center to native references");
    references[1] = entity;
    for (axis = 0; axis < 2; ++axis) {
        offsets[axis] = -1;
        if (projections[axis] < 0) continue;
        TRY(ProSectionEntityGet(section, projections[axis], &reference));
        if (reference == NULL || (reference->type != PRO_2D_LINE && reference->type != PRO_2D_CENTER_LINE))
            return PRO_TK_INVALID_TYPE;
        line = (Pro2dLinedef *)reference;
        dx = line->end2[0] - line->end1[0];
        dy = line->end2[1] - line->end1[1];
        length = _hypot(dx, dy);
        if (!(length > 1e-9)) return PRO_TK_GENERAL_ERROR;
        normal_x = -dy / length;
        normal_y = dx / length;
        distance = (center[0] - line->end1[0]) * normal_x + (center[1] - line->end1[1]) * normal_y;
        distances[axis] = fabs(distance);
        if (distances[axis] <= 1e-8) continue;
        references[0] = projections[axis];
        label[0] = center[0] - distance * normal_x / 2.0 + scale * dx / length;
        label[1] = center[1] - distance * normal_y / 2.0 + scale * dy / length;
        TRY(ProSecdimCreate(section, references, senses, 2, PRO_TK_DIM_LINE_POINT, label, &offsets[axis]));
    }

cleanup:
    return status;
}

static void rectangle_corners(ProMatrix location, const ProPlanedata *frame, const double *center,
                              double width, double height, Pro2dPnt *corners)
{
    to_sketch(location, frame, center[0] - width / 2.0, center[1] - height / 2.0, corners[0]);
    to_sketch(location, frame, center[0] + width / 2.0, center[1] - height / 2.0, corners[1]);
    to_sketch(location, frame, center[0] + width / 2.0, center[1] + height / 2.0, corners[2]);
    to_sketch(location, frame, center[0] - width / 2.0, center[1] + height / 2.0, corners[3]);
}

static ProError verify_rectangle(ProSection section, const RectangleSection *rectangle,
                                 const ProPlanedata *frame, const double *center,
                                 double width, double height)
{
    ProSectionShape shape;
    ProMatrix location;
    Pro2dPnt corners[RECT_EDGE_COUNT];
    Pro2dEntdef *entity;
    Pro2dLinedef *edge;
    double tolerance = (width > height ? width : height) * 1e-8 + 1e-5;
    ProError status;
    int edge_index, next;

    TRY(ProSectionShapeGet(section, &shape));
    if (shape != PRO_SECSHAPE_1_CLOSED_LOOP) return PRO_TK_INVALID_TYPE;
    TRY(sketch_location(section, frame, location));
    rectangle_corners(location, frame, center, width, height, corners);
    for (edge_index = 0; edge_index < RECT_EDGE_COUNT; ++edge_index) {
        next = (edge_index + 1) % RECT_EDGE_COUNT;
        TRY(ProSectionEntityGet(section, rectangle->edges[edge_index], &entity));
        if (entity->type != PRO_2D_LINE) return PRO_TK_INVALID_TYPE;
        edge = (Pro2dLinedef *)entity;
        if (!(near_point(edge->end1, corners[edge_index], tolerance) &&
              near_point(edge->end2, corners[next], tolerance)) &&
            !(near_point(edge->end2, corners[edge_index], tolerance) &&
              near_point(edge->end1, corners[next], tolerance))) return PRO_TK_GENERAL_ERROR;
    }

cleanup:
    return status;
}

static ProError constrain_entities(ProSection section, int first, ProSectionPointType first_sense,
                                   int second, ProSectionPointType second_sense, Pro2dPnt point,
                                   ProConstraintType type)
{
    ProSelection *selections = NULL;
    ProError status;
    int constraint_id;

    TRY(ProArrayAlloc(2, sizeof(*selections), 1, (ProArray *)&selections));
    selections[0] = selections[1] = NULL;
    TRY(ProSectionEntityGetSelected(section, first, first_sense, point, PRO_VALUE_UNUSED, &selections[0]));
    TRY(ProSectionEntityGetSelected(section, second, second_sense, point, PRO_VALUE_UNUSED, &selections[1]));
    status = ProSectionConstraintCreate(section, selections, 2, type, &constraint_id);
    if (status == PRO_TK_E_FOUND) status = PRO_TK_NO_ERROR;

cleanup:
    if (selections != NULL) {
        if (selections[0] != NULL) ProSelectionFree(&selections[0]);
        if (selections[1] != NULL) ProSelectionFree(&selections[1]);
        ProArrayFree((ProArray *)&selections);
    }
    return status;
}

static ProError constrain_rotated_rectangle(ProSection section, int *edges, Pro2dPnt *corners)
{
    ProError status;
    int edge_index, next;

    BridgeSetStage("constrain the rotated rectangle edges");
    for (edge_index = 0; edge_index < RECT_EDGE_COUNT; ++edge_index) {
        next = (edge_index + 1) % RECT_EDGE_COUNT;
        TRY(constrain_entities(section, edges[edge_index], PRO_ENT_END, edges[next], PRO_ENT_START,
                               corners[next], PRO_CONSTRAINT_SAME_POINT));
    }
    TRY(constrain_entities(section, edges[RECT_BOTTOM], PRO_ENT_WHOLE, edges[RECT_TOP], PRO_ENT_WHOLE,
                           NULL, PRO_CONSTRAINT_PARALLEL_ENTS));
    TRY(constrain_entities(section, edges[RECT_LEFT], PRO_ENT_WHOLE, edges[RECT_RIGHT], PRO_ENT_WHOLE,
                           NULL, PRO_CONSTRAINT_PARALLEL_ENTS));
    TRY(constrain_entities(section, edges[RECT_BOTTOM], PRO_ENT_WHOLE, edges[RECT_RIGHT], PRO_ENT_WHOLE,
                           NULL, PRO_CONSTRAINT_ORTHOG_ENTS));

cleanup:
    return status;
}

static ProError build_rectangle(ProSection section, ProSelection *axes, const ProPlanedata *frame,
                                const double *center, int positioned, double width, double height,
                                RectangleSection *rectangle)
{
    ProError status;
    ProWSecerror errors = NULL;
    ProMatrix location;
    Pro2dLinedef edge;
    Pro2dCircledef anchor;
    Pro2dPnt corners[RECT_EDGE_COUNT], label;
    ProSectionPointType whole[] = { PRO_ENT_WHOLE, PRO_ENT_WHOLE };
    ProSecdimType centering_type = PRO_TK_DIM_LINE_LINE;
    double distances[2];
    int references[2], projections[2], offsets[2], anchor_id = -1, edge_index, next, rotated, axis;

    TRY(sketch_location(section, frame, location));
    TRY(ProSectionEpsilonSet(section, 1e-9));
    TRY(project_references(section, axes, projections));
    rectangle_corners(location, frame, center, width, height, corners);
    rotated = fabs(corners[0][0] - corners[1][0]) > width * 1e-8 &&
              fabs(corners[0][1] - corners[1][1]) > width * 1e-8;
    if (rotated) TRY(ProSectionIntentManagerModeSet(section, PRO_B_TRUE));
    if (positioned) {
        BridgeSetStage("add a native construction circle at the rectangle center");
        anchor.type = PRO_2D_CONSTR_CIRCLE;
        anchor.radius = (width < height ? width : height) / 8.0;
        to_sketch(location, frame, center[0], center[1], anchor.center);
        TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&anchor, &anchor_id));
        TRY(dimension_center(section, projections, anchor_id, anchor.center, width * 0.7, offsets, distances));
        centering_type = PRO_TK_DIM_LINE_POINT;
    }

    BridgeSetStage("draw the four rectangle edges");
    edge.type = PRO_2D_LINE;
    for (edge_index = 0; edge_index < RECT_EDGE_COUNT; ++edge_index) {
        next = (edge_index + 1) % RECT_EDGE_COUNT;
        edge.end1[0] = corners[edge_index][0];
        edge.end1[1] = corners[edge_index][1];
        edge.end2[0] = corners[next][0];
        edge.end2[1] = corners[next][1];
        TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&edge, &rectangle->edges[edge_index]));
    }
    if (rotated) TRY(constrain_rotated_rectangle(section, rectangle->edges, corners));

    BridgeSetStage("create the rectangle width and height dimensions");
    to_sketch(location, frame, center[0], center[1] - height * 0.7, label);
    TRY(ProSecdimCreate(section, &rectangle->edges[RECT_BOTTOM], whole, 1,
                        PRO_TK_DIM_LINE, label, &rectangle->dimensions[RECT_WIDTH]));
    to_sketch(location, frame, center[0] + width * 0.7, center[1], label);
    TRY(ProSecdimCreate(section, &rectangle->edges[RECT_RIGHT], whole, 1,
                        PRO_TK_DIM_LINE, label, &rectangle->dimensions[RECT_HEIGHT]));

    BridgeSetStage("dimension the left and bottom edges from the rectangle center");
    whole[1] = positioned ? PRO_ENT_CENTER : PRO_ENT_WHOLE;
    references[0] = positioned ? rectangle->edges[RECT_LEFT] : projections[0];
    references[1] = positioned ? anchor_id : rectangle->edges[RECT_LEFT];
    to_sketch(location, frame, center[0] - width / 4.0, center[1] + height * 0.7, label);
    TRY(ProSecdimCreate(section, references, whole, 2, centering_type,
                        label, &rectangle->dimensions[RECT_X_OFFSET]));
    references[0] = positioned ? rectangle->edges[RECT_BOTTOM] : projections[1];
    references[1] = positioned ? anchor_id : rectangle->edges[RECT_BOTTOM];
    to_sketch(location, frame, center[0] - width * 0.7, center[1] - height / 4.0, label);
    TRY(ProSecdimCreate(section, references, whole, 2, centering_type,
                        label, &rectangle->dimensions[RECT_Y_OFFSET]));
    if (rotated) TRY(ProSectionIntentManagerModeSet(section, PRO_B_FALSE));

    BridgeSetStage("solve the dimensioned rectangle section");
    TRY(ProSecerrorAlloc(&errors));
    status = ProSectionAutodim(section, &errors);
    if (status != PRO_TK_NO_ERROR) {
        report_section_error(&errors, "solve the dimensioned rectangle section");
        goto cleanup;
    }

    BridgeSetStage("set the exact rectangle width and height");
    TRY(ProSecdimValueSet(section, rectangle->dimensions[RECT_WIDTH], width));
    TRY(ProSecdimValueSet(section, rectangle->dimensions[RECT_HEIGHT], height));
    if (positioned) {
        TRY(ProSecdimValueSet(section, rectangle->dimensions[RECT_X_OFFSET], width / 2.0));
        TRY(ProSecdimValueSet(section, rectangle->dimensions[RECT_Y_OFFSET], height / 2.0));
        for (axis = 0; axis < 2; ++axis) {
            if (offsets[axis] >= 0) TRY(ProSecdimValueSet(section, offsets[axis], distances[axis]));
        }
    }

    BridgeSetStage("regenerate the dimensioned rectangle section");
    status = ProSectionRegenerate(section, &errors);
    if (status != PRO_TK_NO_ERROR) {
        report_section_error(&errors, "regenerate the dimensioned rectangle section");
        goto cleanup;
    }

cleanup:
    if (errors != NULL) ProSecerrorFree(&errors);
    return status;
}

static ProError label_rectangle_dimensions(ProSolid solid, ProFeature *feature, ProSection section,
                                           const RectangleSection *rectangle, ProName *symbols)
{
    const char *prefixes[] = { "RECT_WIDTH", "RECT_HEIGHT", "RECT_X_OFFSET", "RECT_Y_OFFSET" };
    ProIntlist section_ids = NULL;
    ProIntlist solid_ids = NULL;
    ProDimension dimension;
    ProError status;
    int count, dimension_index, mapping_index;

    TRY(ProSectionDimensionIdsGet(section, &section_ids, &solid_ids, &count));
    for (dimension_index = 0; dimension_index < RECT_DIMENSION_COUNT; ++dimension_index) {
        for (mapping_index = 0; mapping_index < count; ++mapping_index) {
            if (section_ids[mapping_index] == rectangle->dimensions[dimension_index]) break;
        }
        if (mapping_index == count) {
            status = PRO_TK_E_NOT_FOUND;
            goto cleanup;
        }
        TRY(ProModelitemInit((ProMdl)solid, solid_ids[mapping_index], PRO_DIMENSION, &dimension));
        TRY(set_dimension_label(&dimension, prefixes[dimension_index], feature->id));
        TRY(ProDimensionSymbolGet(&dimension, symbols[dimension_index]));
    }

cleanup:
    if (section_ids != NULL) ProArrayFree((ProArray *)&section_ids);
    if (solid_ids != NULL) ProArrayFree((ProArray *)&solid_ids);
    return status;
}

static ProError link_rectangle_offsets(ProFeature *feature, ProName *symbols)
{
    ProLine x_relation, y_relation;
    ProWstring *relations = NULL;
    ProRelset relation_set;
    ProError status;

    BridgeSetStage("create the rectangle feature relation set");
    status = ProRelsetCreate(feature, &relation_set);
    if (status == PRO_TK_E_FOUND) status = ProModelitemToRelset(feature, &relation_set);
    if (status != PRO_TK_NO_ERROR) return status;

    BridgeSetStage("link each rectangle datum offset to half its size");
    if (swprintf_s(x_relation, _countof(x_relation), L"%ls = %ls / 2.0",
                   symbols[RECT_X_OFFSET], symbols[RECT_WIDTH]) < 0 ||
        swprintf_s(y_relation, _countof(y_relation), L"%ls = %ls / 2.0",
                   symbols[RECT_Y_OFFSET], symbols[RECT_HEIGHT]) < 0) return PRO_TK_BAD_INPUTS;
    TRY(ProArrayAlloc(2, sizeof(*relations), 1, (ProArray *)&relations));
    relations[0] = x_relation;
    relations[1] = y_relation;
    TRY(ProRelsetRelationsSet(&relation_set, relations, 2));

    BridgeSetStage("evaluate the rectangle feature relations");
    status = ProRelsetRegenerate(&relation_set);

cleanup:
    if (relations != NULL) ProArrayFree((ProArray *)&relations);
    return status;
}

static ProError create_sketch(ProSolid solid, const BridgeSketchPlacement *requested, SketchSupport *support,
                              ProSelection *references, ProFeatureCreateOptions **options, ProFeature *created)
{
    ProError status;
    ProElement tree = NULL, section_tree, setup;
    ProSelection placement = NULL, plane = NULL, orientation = NULL;
    ProErrorlist errors = { 0 };
    int axis;

    support->solid = solid;
    TRY(locate_sketch_support(support, requested));
    TRY(ProSelectionAlloc(NULL, &support->plane, &plane));
    if (support->orientation.owner != NULL) TRY(ProSelectionAlloc(NULL, &support->orientation, &orientation));
    for (axis = 0; axis < 2; ++axis) {
        if (support->references[axis].owner != NULL) {
            TRY(ProSelectionAlloc(NULL, &support->references[axis], &references[axis]));
        }
    }

    BridgeSetStage("define the native sketch plane");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(add_integer(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_CURVE));
    TRY(add_integer(tree, PRO_E_CURVE_TYPE, PRO_CURVE_TYPE_SKETCHED));
    TRY(add_compound(tree, PRO_E_STD_SECTION, &section_tree));
    TRY(add_compound(section_tree, PRO_E_STD_SEC_SETUP_PLANE, &setup));
    TRY(add_reference(setup, PRO_E_STD_SEC_PLANE, plane));
    TRY(add_integer(setup, PRO_E_STD_SEC_PLANE_VIEW_DIR, PRO_SEC_VIEW_DIR_SIDE_ONE));
    TRY(add_integer(setup, PRO_E_STD_SEC_PLANE_ORIENT_DIR,
                    orientation != NULL ? PRO_SEC_ORIENT_DIR_UP : PRO_SEC_ORIENT_DIR_NONE));
    if (orientation != NULL) TRY(add_reference(setup, PRO_E_STD_SEC_PLANE_ORIENT_REF, orientation));
    TRY(make_placement(solid, &placement));
    TRY(ProArrayAlloc(1, sizeof(**options), 1, (ProArray *)options));

    BridgeSetStage("create the standalone sketch feature");
    (*options)[0] = PRO_FEAT_CR_INCOMPLETE_FEAT;
    status = ProFeatureWithoptionsCreate(placement, tree, *options, PRO_REGEN_NO_FLAGS, created, &errors);

cleanup:
    if (tree != NULL) ProElementFree(&tree);
    if (placement != NULL) ProSelectionFree(&placement);
    if (plane != NULL) ProSelectionFree(&plane);
    if (orientation != NULL) ProSelectionFree(&orientation);
    return status;
}

static ProError check_support_parent(ProFeature *feature, const SketchSupport *support)
{
    int *parents = NULL;
    int count, index;
    ProError status;

    if (support->parent_id == 0) return PRO_TK_NO_ERROR;
    BridgeSetStage("verify the sketch retains its native plane reference");
    TRY(ProFeatureParentsGet(feature, &parents, &count));
    status = PRO_TK_E_NOT_FOUND;
    for (index = 0; index < count; ++index) {
        if (parents[index] == support->parent_id) {
            status = PRO_TK_NO_ERROR;
            break;
        }
    }

cleanup:
    if (parents != NULL) ProArrayFree((ProArray *)&parents);
    return status;
}

ProError BridgeSketchCreate(ProSolid solid, double width_mm, double height_mm,
                            double center_x, double center_y, const BridgeSketchPlacement *placement,
                            ProFeature *feature)
{
    ProFeature created = { 0 };
    ProError status, rollback_status;
    ProElement extracted = NULL;
    ProSelection references[2] = { NULL, NULL };
    ProFeatureCreateOptions *options = NULL;
    ProErrorlist errors = { 0 };
    ProSection section = NULL, saved_section = NULL;
    RectangleSection rectangle;
    ProName symbols[RECT_DIMENSION_COUNT];
    SketchSupport support = {0};
    Pro2dPnt center;
    int axis, positioned;

    if (solid == NULL || feature == NULL || !_finite(width_mm) || !_finite(height_mm) ||
        !_finite(center_x) || !_finite(center_y) || width_mm <= 0.0 || height_mm <= 0.0) return PRO_TK_BAD_INPUTS;
    center[0] = center_x;
    center[1] = center_y;

    TRY(create_sketch(solid, placement, &support, references, &options, &created));
    positioned = support.parent_id > 0 || center_x != 0.0 || center_y != 0.0;
    TRY(ProFeatureElemtreeExtract(&created, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &extracted));
    TRY(get_sketcher(extracted, &section));

    TRY(build_rectangle(section, references, &support.frame, center, positioned, width_mm, height_mm, &rectangle));
    BridgeSetStage("verify the solved rectangle is a closed centered profile");
    TRY(verify_rectangle(section, &rectangle, &support.frame, center, width_mm, height_mm));

    BridgeSetStage("regenerate the standalone sketch feature");
    options[0] = PRO_FEAT_CR_NO_OPTS;
    TRY(ProFeatureWithoptionsRedefine(NULL, &created, extracted, options, PRO_REGEN_NO_FLAGS, &errors));
    TRY(check_active(&created));

    BridgeSetStage("name the four native rectangle dimensions");
    TRY(ProFeatureSectionCopy(&created, 0, &saved_section));
    TRY(label_rectangle_dimensions(solid, &created, saved_section, &rectangle, symbols));
    TRY(ProSectionFree(&saved_section));
    saved_section = NULL;

    TRY(link_rectangle_offsets(&created, symbols));
    BridgeSetStage("regenerate the model with the centered rectangle relations");
    TRY(ProSolidRegenerate(solid, PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL));
    TRY(check_active(&created));
    TRY(check_support_parent(&created, &support));

    BridgeSetStage("verify the regenerated native rectangle is closed and centered");
    TRY(ProFeatureSectionCopy(&created, 0, &saved_section));
    TRY(verify_rectangle(saved_section, &rectangle, &support.frame, center, width_mm, height_mm));
    *feature = created;

cleanup:
    if (saved_section != NULL) ProSectionFree(&saved_section);
    if (extracted != NULL) ProFeatureElemtreeFree(&created, extracted);
    for (axis = 0; axis < 2; ++axis) {
        if (references[axis] != NULL) ProSelectionFree(&references[axis]);
    }
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback_status = remove_failed_feature(solid, created.id);
        if (rollback_status != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove the failed rectangle sketch");
            return rollback_status;
        }
    }
    return status;
}

static ProError find_line_curve(ProGeomitem *item, ProError status, ProAppData data)
{
    ProGeomitem *found = (ProGeomitem *)data;
    ProCurve curve;
    ProEnttype type;

    if (status != PRO_TK_NO_ERROR) return status;
    if (ProGeomitemToCurve(item, &curve) != PRO_TK_NO_ERROR ||
        ProCurveTypeGet(curve, &type) != PRO_TK_NO_ERROR || type != PRO_ENT_LINE) return PRO_TK_NO_ERROR;
    if (found->owner != NULL) return PRO_TK_GENERAL_ERROR;
    *found = *item;
    return PRO_TK_NO_ERROR;
}

ProError BridgeLineSketchCreate(ProSolid solid, double start_x, double start_y,
                                double end_x, double end_y, const BridgeSketchPlacement *placement,
                                ProFeature *feature, int *curve_id)
{
    static char detail[384];
    ProName precision_options[] = { L"default_dec_places", L"default_ang_dec_places" };
    ProLine saved_precision[_countof(precision_options)];
    ProPath precise = L"8";
    size_t precision_count = 0;
    ProFeature created = { 0 };
    ProElement extracted = NULL;
    ProSelection references[2] = { NULL, NULL };
    ProFeatureCreateOptions *options = NULL;
    ProSection section = NULL, saved_section = NULL;
    ProErrorlist errors = { 0 };
    ProWSecerror section_errors = NULL;
    ProIntlist section_ids = NULL, solid_ids = NULL;
    ProDimension dimension;
    ProMatrix location;
    Pro2dLinedef line;
    Pro2dEntdef *profile = NULL;
    Pro2dLinedef *solved;
    Pro2dPnt label;
    ProSectionPointType whole = PRO_ENT_WHOLE;
    ProGeomitem item = { 0 };
    ProCurve curve;
    ProPoint3d start, end, expected_start, expected_end;
    SketchSupport support = {0};
    double length, tolerance;
    int axis, entity_id, length_id, count, index, projections[2];
    ProError status, rollback_status, restore_status;

    if (solid == NULL || feature == NULL || curve_id == NULL || !_finite(start_x) ||
        !_finite(start_y) || !_finite(end_x) || !_finite(end_y)) return PRO_TK_BAD_INPUTS;
    length = _hypot(end_x - start_x, end_y - start_y);
    if (!_finite(length) || length <= 1e-6) return PRO_TK_BAD_INPUTS;

    BridgeSetStage("set precise linear and angular dimensions for the line sketch");
    while (precision_count < _countof(precision_options)) {
        TRY(ProConfigoptGet(precision_options[precision_count], saved_precision[precision_count]));
        ++precision_count;
        TRY(ProConfigoptSet(precision_options[precision_count - 1], precise));
    }
    TRY(create_sketch(solid, placement, &support, references, &options, &created));
    BridgeSetStage("draw the native trajectory and dimension its length");
    TRY(ProFeatureElemtreeExtract(&created, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &extracted));
    TRY(get_sketcher(extracted, &section));
    TRY(sketch_location(section, &support.frame, location));
    TRY(ProSectionEpsilonSet(section, 1e-9));
    TRY(project_references(section, references, projections));
    line.type = PRO_2D_LINE;
    to_sketch(location, &support.frame, start_x, start_y, line.end1);
    to_sketch(location, &support.frame, end_x, end_y, line.end2);
    to_sketch(location, &support.frame, (start_x + end_x) / 2.0 - (end_y - start_y) / 5.0,
              (start_y + end_y) / 2.0 + (end_x - start_x) / 5.0, label);
    TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&line, &entity_id));
    TRY(ProSecdimCreate(section, &entity_id, &whole, 1, PRO_TK_DIM_LINE, label, &length_id));

    BridgeSetStage("solve the dimensioned line trajectory");
    TRY(ProSecerrorAlloc(&section_errors));
    status = ProSectionAutodim(section, &section_errors);
    if (status == PRO_TK_NO_ERROR) status = ProSecdimValueSet(section, length_id, length);
    if (status == PRO_TK_NO_ERROR) status = ProSectionRegenerate(section, &section_errors);
    if (status != PRO_TK_NO_ERROR) {
        report_section_error(&section_errors, "solve the dimensioned line trajectory");
        goto cleanup;
    }

    BridgeSetStage("verify the solved line section in sketch coordinates");
    TRY(ProSectionEntityGet(section, entity_id, &profile));
    if (profile == NULL || profile->type != PRO_2D_LINE) {
        status = PRO_TK_INVALID_TYPE;
        goto cleanup;
    }
    solved = (Pro2dLinedef *)profile;
    tolerance = length * 1e-8 + 1e-5;
    if (!(near_point(solved->end1, line.end1, tolerance) && near_point(solved->end2, line.end2, tolerance)) &&
        !(near_point(solved->end2, line.end1, tolerance) && near_point(solved->end1, line.end2, tolerance))) {
        sprintf_s(detail, sizeof(detail),
                  "line sketch solve moved endpoints: (%.12g, %.12g) to (%.12g, %.12g), expected (%.12g, %.12g) to (%.12g, %.12g)",
                  solved->end1[0], solved->end1[1], solved->end2[0], solved->end2[1],
                  line.end1[0], line.end1[1], line.end2[0], line.end2[1]);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }

    BridgeSetStage("regenerate the native line sketch feature");
    options[0] = PRO_FEAT_CR_NO_OPTS;
    TRY(ProFeatureWithoptionsRedefine(NULL, &created, extracted, options, PRO_REGEN_NO_FLAGS, &errors));
    TRY(check_active(&created));
    TRY(check_support_parent(&created, &support));

    BridgeSetStage("name the native trajectory length dimension");
    TRY(ProFeatureSectionCopy(&created, 0, &saved_section));
    TRY(ProSectionDimensionIdsGet(saved_section, &section_ids, &solid_ids, &count));
    for (index = 0; index < count; ++index) if (section_ids[index] == length_id) break;
    if (index == count) {
        status = PRO_TK_E_NOT_FOUND;
        goto cleanup;
    }
    TRY(ProModelitemInit((ProMdl)solid, solid_ids[index], PRO_DIMENSION, &dimension));
    TRY(set_dimension_label(&dimension, "LINE_LENGTH", created.id));

    BridgeSetStage("verify the native line curve and its endpoints");
    TRY(ProFeatureGeomitemVisit(&created, PRO_CURVE, find_line_curve, NULL, &item));
    if (item.owner == NULL) {
        status = PRO_TK_E_NOT_FOUND;
        goto cleanup;
    }
    TRY(ProGeomitemToCurve(&item, &curve));
    TRY(ProCurveXyzdataEval(curve, 0.0, start, NULL, NULL));
    TRY(ProCurveXyzdataEval(curve, 1.0, end, NULL, NULL));
    model_point(&support.frame, start_x, start_y, expected_start);
    model_point(&support.frame, end_x, end_y, expected_end);
    if (!(near_model_point(start, expected_start, tolerance) && near_model_point(end, expected_end, tolerance)) &&
        !(near_model_point(start, expected_end, tolerance) && near_model_point(end, expected_start, tolerance))) {
        sprintf_s(detail, sizeof(detail),
                  "regenerated line endpoints: (%.12g, %.12g, %.12g) to (%.12g, %.12g, %.12g), expected (%.12g, %.12g, %.12g) to (%.12g, %.12g, %.12g)",
                  start[0], start[1], start[2], end[0], end[1], end[2],
                  expected_start[0], expected_start[1], expected_start[2], expected_end[0], expected_end[1], expected_end[2]);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }

cleanup:
    if (section_ids != NULL) ProArrayFree((ProArray *)&section_ids);
    if (solid_ids != NULL) ProArrayFree((ProArray *)&solid_ids);
    if (saved_section != NULL) ProSectionFree(&saved_section);
    if (section_errors != NULL) ProSecerrorFree(&section_errors);
    if (extracted != NULL) ProFeatureElemtreeFree(&created, extracted);
    for (axis = 0; axis < 2; ++axis) {
        if (references[axis] != NULL) ProSelectionFree(&references[axis]);
    }
    if (options != NULL) ProArrayFree((ProArray *)&options);
    while (precision_count > 0) {
        --precision_count;
        restore_status = ProConfigoptSet(precision_options[precision_count], saved_precision[precision_count]);
        if (restore_status != PRO_TK_NO_ERROR && status == PRO_TK_NO_ERROR) {
            BridgeSetStage("restore the Creo line sketch dimension precision");
            status = restore_status;
        }
    }
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback_status = remove_failed_feature(solid, created.id);
        if (rollback_status != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove the failed line sketch");
            return rollback_status;
        }
    }
    if (status == PRO_TK_NO_ERROR) {
        *feature = created;
        *curve_id = item.id;
    }
    return status;
}

typedef struct CircularProfile {
    ProPoint3d center;
    double radius;
    double start;
    double sweep;
    double inner_radius;
} CircularProfile;

typedef struct CircularDimension {
    int section_id;
    const char *symbol;
    ProDimensiontype type;
    double value;
} CircularDimension;

typedef struct CircularCurveCheck {
    const CircularProfile *profile;
    const ProPlanedata *frame;
    ProGeomitem first;
    double total_length;
} CircularCurveCheck;

static double positive_angle(double radians)
{
    double angle = fmod(radians, 2.0 * SKETCH_PI);
    if (angle < 0.0) angle += 2.0 * SKETCH_PI;
    return angle >= 2.0 * SKETCH_PI ? 0.0 : angle;
}

static ProError build_circular_section(ProSection section, ProSelection *planes, const ProPlanedata *frame,
                                       const CircularProfile *profile, CircularDimension *dimensions)
{
    ProMatrix location;
    Pro2dCircledef circle;
    Pro2dArcdef arc;
    Pro2dPnt center, label, u, v;
    ProSectionPointType whole = PRO_ENT_WHOLE;
    ProWSecerror errors = NULL;
    ProError status;
    int projections[2], offsets[2];
    int axis, entity, inner;
    double distances[2], start, cosine, sine, mid, value;

    TRY(sketch_location(section, frame, location));
    TRY(ProSectionEpsilonSet(section, 1e-9));
    TRY(project_references(section, planes, projections));
    to_sketch(location, frame, profile->center[0], profile->center[1], center);

    if (profile->sweep == 0.0) {
        if (profile->inner_radius > 0.0) TRY(ProSectionIntentManagerModeSet(section, PRO_B_TRUE));
        BridgeSetStage("draw the circle and create its diameter dimension");
        circle.type = PRO_2D_CIRCLE;
        circle.radius = profile->radius;
        circle.center[0] = center[0];
        circle.center[1] = center[1];
        TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&circle, &entity));
        to_sketch(location, frame, profile->center[0] + profile->radius * 1.3,
                  profile->center[1] + profile->radius * 0.8, label);
        TRY(ProSecdimCreate(section, &entity, &whole, 1, PRO_TK_DIM_DIA, label, &dimensions[0].section_id));
        if (profile->inner_radius > 0.0) {
            BridgeSetStage("constrain_concentric_ring_profile");
            circle.radius = profile->inner_radius;
            TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&circle, &inner));
            TRY(constrain_entities(section, entity, PRO_ENT_CENTER, inner, PRO_ENT_CENTER, center, PRO_CONSTRAINT_SAME_POINT));
            label[0] = center[0] - 1.2 * profile->radius;
            label[1] = center[1] - 0.7 * profile->radius;
            TRY(ProSecdimCreate(section, &inner, &whole, 1, PRO_TK_DIM_DIA, label, &dimensions[1].section_id));
        }
    } else {
        BridgeSetStage("draw the arc and create its radius dimension");
        start = profile->start;
        for (axis = 0; axis < 2; ++axis) {
            u[axis] = dot(frame->e1, location[axis]);
            v[axis] = dot(frame->e2, location[axis]);
        }
        if (u[0] * v[1] < u[1] * v[0]) start += profile->sweep;
        cosine = cos(start);
        sine = sin(start);
        arc.type = PRO_2D_ARC;
        arc.radius = profile->radius;
        arc.start_angle = positive_angle(atan2(cosine * u[1] + sine * v[1], cosine * u[0] + sine * v[0]));
        arc.end_angle = positive_angle(arc.start_angle + profile->sweep);
        arc.center[0] = center[0];
        arc.center[1] = center[1];
        TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&arc, &entity));
        mid = arc.start_angle + profile->sweep / 3.0;
        label[0] = arc.center[0] + 1.3 * arc.radius * cos(mid);
        label[1] = arc.center[1] + 1.3 * arc.radius * sin(mid);
        TRY(ProSecdimCreate(section, &entity, &whole, 1, PRO_TK_DIM_RAD, label, &dimensions[0].section_id));

        BridgeSetStage("create the native arc sweep dimension");
        mid = arc.start_angle + profile->sweep / 2.0;
        label[0] = arc.center[0] + 1.6 * arc.radius * cos(mid);
        label[1] = arc.center[1] + 1.6 * arc.radius * sin(mid);
        TRY(ProSecdimCreate(section, &entity, &whole, 1, PRO_TK_DIM_ARC_ANGLE, label, &dimensions[1].section_id));
    }

    TRY(dimension_center(section, projections, entity, center, profile->radius * 1.4, offsets, distances));

    if (profile->inner_radius > 0.0) TRY(ProSectionIntentManagerModeSet(section, PRO_B_FALSE));
    BridgeSetStage("solve the dimensioned circular sketch");
    TRY(ProSecerrorAlloc(&errors));
    status = ProSectionAutodim(section, &errors);
    if (status != PRO_TK_NO_ERROR) {
        report_section_error(&errors, "solve the dimensioned circular sketch");
        goto cleanup;
    }

    BridgeSetStage("set the exact circular sketch dimensions");
    TRY(ProSecdimValueSet(section, dimensions[0].section_id, dimensions[0].value));
    if (profile->inner_radius > 0.0) TRY(ProSecdimValueSet(section, dimensions[1].section_id, dimensions[1].value));
    if (profile->sweep > 0.0) {
        TRY(ProSecdimValueGet(section, dimensions[1].section_id, &value));
        value = fabs(value - dimensions[1].value) < fabs(value - profile->sweep) ? dimensions[1].value : profile->sweep;
        TRY(ProSecdimValueSet(section, dimensions[1].section_id, value));
    }
    for (axis = 0; axis < 2; ++axis) {
        if (offsets[axis] >= 0) TRY(ProSecdimValueSet(section, offsets[axis], distances[axis]));
    }

    status = ProSectionRegenerate(section, &errors);
    if (status != PRO_TK_NO_ERROR) report_section_error(&errors, "regenerate the dimensioned circular sketch");

cleanup:
    if (errors != NULL) ProSecerrorFree(&errors);
    return status;
}

static ProError name_circular_dimensions(ProSolid solid, ProFeature *feature, ProSection section,
                                         const CircularDimension *dimensions, int dimension_count)
{
    ProIntlist section_ids = NULL, solid_ids = NULL;
    ProDimension dimension;
    ProDimensiontype type;
    ProBoolean driving;
    ProError status;
    int count, index, mapping;
    double actual;
    char detail[256];

    BridgeSetStage("map the circular sketch to its native driving dimensions");
    TRY(ProSectionDimensionIdsGet(section, &section_ids, &solid_ids, &count));
    for (index = 0; index < dimension_count; ++index) {
        for (mapping = 0; mapping < count; ++mapping) {
            if (section_ids[mapping] == dimensions[index].section_id) break;
        }
        if (mapping == count) {
            status = PRO_TK_E_NOT_FOUND;
            goto cleanup;
        }
        TRY(ProModelitemInit((ProMdl)solid, solid_ids[mapping], PRO_DIMENSION, &dimension));
        TRY(ProDimensionIsDriving(&dimension, &driving));
        TRY(ProDimensionTypeGet(&dimension, &type));
        TRY(ProDimensionValueGet(&dimension, &actual));
        if (driving != PRO_B_TRUE || type != dimensions[index].type ||
            !(fabs(actual - dimensions[index].value) <= dimensions[index].value * 1e-8 + 1e-6)) {
            sprintf_s(detail, sizeof(detail), "verify %s: expected %.12g, got %.12g (dimension type %d, driving %d)",
                      dimensions[index].symbol, dimensions[index].value, actual, (int)type, (int)driving);
            BridgeSetStage(detail);
            status = PRO_TK_GENERAL_ERROR;
            goto cleanup;
        }
        TRY(set_dimension_label(&dimension, dimensions[index].symbol, feature->id));
    }

cleanup:
    if (section_ids != NULL) ProArrayFree((ProArray *)&section_ids);
    if (solid_ids != NULL) ProArrayFree((ProArray *)&solid_ids);
    return status;
}

static void circular_point(const ProPlanedata *frame, const CircularProfile *profile, double angle, ProPoint3d point)
{
    model_point(frame, profile->center[0] + profile->radius * cos(angle),
                profile->center[1] + profile->radius * sin(angle), point);
}

static ProError verify_circular_curve(ProGeomitem *item, ProError status, ProAppData app_data)
{
    CircularCurveCheck *check = (CircularCurveCheck *)app_data;
    const CircularProfile *profile = check->profile;
    ProCurve curve;
    ProGeomitemdata *data = NULL;
    ProCurvedata *geometry;
    ProEnttype type;
    ProPoint3d first, middle, last, expected_center, expected_first, expected_middle, expected_last;
    const double *center;
    double radius, length, tolerance;
    char detail[384];

    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("verify each native circular curve segment");
    tolerance = profile->radius * 1e-8 + 1e-5;
    TRY(ProGeomitemToCurve(item, &curve));
    TRY(ProCurveTypeGet(curve, &type));
    if (type != PRO_ENT_ARC && type != PRO_ENT_CIRCLE) return PRO_TK_NO_ERROR;
    TRY(ProCurveDataGet(curve, &data));
    geometry = PRO_CURVE_DATA(data);
    TRY(ProCurvedataTypeGet(geometry, &type));
    if (type == PRO_ENT_ARC) {
        center = geometry->arc.origin;
        radius = geometry->arc.radius;
    } else if (type == PRO_ENT_CIRCLE && profile->sweep == 0.0) {
        center = geometry->circle.center;
        radius = geometry->circle.radius;
    } else {
        status = PRO_TK_INVALID_TYPE;
        goto cleanup;
    }
    TRY(ProCurveLengthEval(curve, &length));
    model_point(check->frame, profile->center[0], profile->center[1], expected_center);
    if (!near_model_point(center, expected_center, tolerance) ||
        (fabs(radius - profile->radius) > tolerance &&
         (profile->inner_radius <= 0.0 || fabs(radius - profile->inner_radius) > tolerance)) || !_finite(radius) || !_finite(length) || length <= 0.0) {
        sprintf_s(detail, sizeof(detail), "verify circular geometry: center (%.12g, %.12g, %.12g), radius %.12g; expected center (%.12g, %.12g, %.12g), radius %.12g",
                  center[0], center[1], center[2], radius,
                  expected_center[0], expected_center[1], expected_center[2], profile->radius);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    if (check->first.owner == NULL) check->first = *item;
    check->total_length += length;
    if (profile->sweep == 0.0) goto cleanup;

    BridgeSetStage("verify the native arc endpoints and included midpoint");
    circular_point(check->frame, profile, profile->start, expected_first);
    circular_point(check->frame, profile, profile->start + profile->sweep / 2.0, expected_middle);
    circular_point(check->frame, profile, profile->start + profile->sweep, expected_last);
    TRY(ProCurveXyzdataEval(curve, 0.0, first, NULL, NULL));
    TRY(ProCurveXyzdataEval(curve, 0.5, middle, NULL, NULL));
    TRY(ProCurveXyzdataEval(curve, 1.0, last, NULL, NULL));
    if (!(near_model_point(middle, expected_middle, tolerance) &&
          ((near_model_point(first, expected_first, tolerance) && near_model_point(last, expected_last, tolerance)) ||
           (near_model_point(first, expected_last, tolerance) && near_model_point(last, expected_first, tolerance))))) {
        sprintf_s(detail, sizeof(detail), "verify arc endpoints and midpoint: (%.12g, %.12g) via (%.12g, %.12g) to (%.12g, %.12g); expected (%.12g, %.12g) via (%.12g, %.12g) to (%.12g, %.12g)",
                  first[0], first[1], middle[0], middle[1], last[0], last[1], expected_first[0], expected_first[1],
                  expected_middle[0], expected_middle[1], expected_last[0], expected_last[1]);
        BridgeSetStage(detail);
        status = PRO_TK_GENERAL_ERROR;
    }

cleanup:
    if (data != NULL) ProGeomitemdataFree(&data);
    return status;
}

static ProError create_circular_sketch(ProSolid solid, const CircularProfile *profile,
                                      CircularDimension *dimensions, int dimension_count,
                                      const BridgeSketchPlacement *placement, ProFeature *feature, int *curve_id)
{
    ProName precision_options[] = { L"default_dec_places", L"default_ang_dec_places" };
    ProLine saved_precision[_countof(precision_options)];
    ProPath precise = L"8";
    size_t precision_count = 0;
    ProFeature created = { 0 };
    CircularCurveCheck curve_check = { 0 };
    ProFeattype feature_type;
    ProElement extracted = NULL;
    ProSelection references[2] = { NULL, NULL };
    ProFeatureCreateOptions *options = NULL;
    ProSection section = NULL, saved_section = NULL;
    ProSectionShape shape;
    SketchSupport support = {0};
    ProErrorlist errors = { 0 };
    ProError status, restore_status, rollback_status;
    double expected_length;
    int axis;

    if (solid == NULL || feature == NULL || curve_id == NULL || !_finite(profile->center[0]) ||
        !_finite(profile->center[1]) || !_finite(profile->radius) || profile->radius <= 0.0) return PRO_TK_BAD_INPUTS;

    BridgeSetStage("set precise linear and angular dimensions for the circular sketch");
    while (precision_count < _countof(precision_options)) {
        TRY(ProConfigoptGet(precision_options[precision_count], saved_precision[precision_count]));
        ++precision_count;
        TRY(ProConfigoptSet(precision_options[precision_count - 1], precise));
    }
    TRY(create_sketch(solid, placement, &support, references, &options, &created));
    TRY(ProFeatureElemtreeExtract(&created, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &extracted));
    TRY(get_sketcher(extracted, &section));
    TRY(build_circular_section(section, references, &support.frame, profile, dimensions));

    BridgeSetStage("regenerate the native circular sketch feature");
    options[0] = PRO_FEAT_CR_NO_OPTS;
    TRY(ProFeatureWithoptionsRedefine(NULL, &created, extracted, options, PRO_REGEN_NO_FLAGS, &errors));
    TRY(check_active(&created));
    TRY(check_support_parent(&created, &support));

    BridgeSetStage("verify the native feature and sketch profile type");
    TRY(ProFeatureTypeGet(&created, &feature_type));
    TRY(ProFeatureSectionCopy(&created, 0, &saved_section));
    TRY(ProSectionShapeGet(saved_section, &shape));
    if (feature_type != PRO_FEAT_CURVE ||
        shape != (profile->sweep > 0.0 ? PRO_SECSHAPE_1_OPEN_LOOP :
                  profile->inner_radius > 0.0 ? PRO_SECSHAPE_MULTI_CLOSED_LOOPS : PRO_SECSHAPE_1_CLOSED_LOOP)) {
        status = PRO_TK_INVALID_TYPE;
        goto cleanup;
    }
    TRY(name_circular_dimensions(solid, &created, saved_section, dimensions, dimension_count));

    curve_check.profile = profile;
    curve_check.frame = &support.frame;
    TRY(ProFeatureGeomitemVisit(&created, PRO_CURVE, verify_circular_curve, NULL, &curve_check));
    expected_length = (profile->radius + profile->inner_radius) * (profile->sweep > 0.0 ? profile->sweep : 2.0 * SKETCH_PI);
    if (curve_check.first.owner == NULL ||
        fabs(curve_check.total_length - expected_length) > expected_length * 1e-8 + 1e-5) {
        BridgeSetStage("verify the completed circular profile length");
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }

cleanup:
    if (saved_section != NULL) ProSectionFree(&saved_section);
    if (extracted != NULL) ProFeatureElemtreeFree(&created, extracted);
    for (axis = 0; axis < 2; ++axis) {
        if (references[axis] != NULL) ProSelectionFree(&references[axis]);
    }
    if (options != NULL) ProArrayFree((ProArray *)&options);
    while (precision_count > 0) {
        --precision_count;
        restore_status = ProConfigoptSet(precision_options[precision_count], saved_precision[precision_count]);
        if (restore_status != PRO_TK_NO_ERROR && status == PRO_TK_NO_ERROR) {
            BridgeSetStage("restore the Creo circular sketch dimension precision");
            status = restore_status;
        }
    }
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback_status = remove_failed_feature(solid, created.id);
        if (rollback_status != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove the failed circular sketch");
            return rollback_status;
        }
    }
    if (status == PRO_TK_NO_ERROR) {
        *feature = created;
        *curve_id = curve_check.first.id;
    }
    return status;
}

ProError BridgeCircleSketchCreate(ProSolid solid, double center_x, double center_y, double diameter_mm,
                                   const BridgeSketchPlacement *placement, ProFeature *feature, int *curve_id)
{
    CircularProfile profile = { 0 };
    CircularDimension dimension = { -1, "CIRCLE_DIAMETER", PRODIMTYPE_DIAMETER, 0.0 };

    profile.center[0] = center_x;
    profile.center[1] = center_y;
    profile.radius = diameter_mm / 2.0;
    dimension.value = diameter_mm;
    return create_circular_sketch(solid, &profile, &dimension, 1, placement, feature, curve_id);
}

ProError BridgeRingSketchCreate(ProSolid solid, double center_x, double center_y, double outer, double inner,
                                 const BridgeSketchPlacement *placement, ProFeature *feature)
{
    CircularProfile profile = { 0 };
    CircularDimension dimensions[] = { { -1, "OUTER_DIAMETER", PRODIMTYPE_DIAMETER, 0.0 },
                                       { -1, "INNER_DIAMETER", PRODIMTYPE_DIAMETER, 0.0 } };
    int curve;
    if (!_finite(inner) || inner <= 0 || inner >= outer) return PRO_TK_BAD_INPUTS;
    profile.center[0] = center_x;
    profile.center[1] = center_y;
    profile.radius = outer / 2.0;
    profile.inner_radius = inner / 2.0;
    dimensions[0].value = outer;
    dimensions[1].value = inner;
    return create_circular_sketch(solid, &profile, dimensions, 2, placement, feature, &curve);
}

ProError BridgeArcSketchCreate(ProSolid solid, double center_x, double center_y, double radius_mm,
                                double start_deg, double sweep_deg, const BridgeSketchPlacement *placement,
                                ProFeature *feature, int *curve_id)
{
    CircularProfile profile = { 0 };
    CircularDimension dimensions[] = { { -1, "ARC_RADIUS", PRODIMTYPE_RADIUS, 0.0 },
                                       { -1, "ARC_SWEEP", PRODIMTYPE_ANGLE, 0.0 } };

    if (!_finite(start_deg) || !_finite(sweep_deg) || fabs(start_deg) > 360.0 ||
        sweep_deg <= 0.0 || sweep_deg >= 360.0) return PRO_TK_BAD_INPUTS;
    profile.center[0] = center_x;
    profile.center[1] = center_y;
    profile.radius = radius_mm;
    profile.start = start_deg * (SKETCH_PI / 180.0);
    profile.sweep = sweep_deg * (SKETCH_PI / 180.0);
    if (profile.sweep <= 0.0) return PRO_TK_BAD_INPUTS;
    dimensions[0].value = radius_mm;
    dimensions[1].value = sweep_deg;
    return create_circular_sketch(solid, &profile, dimensions, _countof(dimensions), placement, feature, curve_id);
}

#define EXTRUDE_REGEN_FLAGS (PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL)

typedef struct ExtrudeCap {
    const double *origin;
    ProVector direction;
    double depth;
    int requested;
    int opposite;
} ExtrudeCap;

ProError BridgeResolveExtrudeDirection(ProMatrix location, BridgeExtrudeDirection direction, int *normal_sign)
{
    double normal_length_squared = 0.0;
    int component, parallel_xy;

    if (location == NULL || normal_sign == NULL) return PRO_TK_BAD_INPUTS;
    for (component = 0; component < 3; ++component) {
        if (!_finite(location[2][component]) || !_finite(location[3][component])) return PRO_TK_BAD_INPUTS;
        normal_length_squared += location[2][component] * location[2][component];
    }
    if (fabs(normal_length_squared - 1.0) > 1e-8) return PRO_TK_BAD_INPUTS;
    parallel_xy = fabs(location[2][2]) > 1.0 - 1e-9;
    switch (direction) {
        case BRIDGE_EXTRUDE_DEFAULT:
            *normal_sign = parallel_xy && location[2][2] < 0.0 ? -1 : 1;
            break;
        case BRIDGE_EXTRUDE_POSITIVE_Z:
        case BRIDGE_EXTRUDE_NEGATIVE_Z:
            if (!parallel_xy) {
                BridgeSetStage("+z and -z directions require a sketch plane parallel to XY");
                return PRO_TK_BAD_INPUTS;
            }
            *normal_sign = (location[2][2] > 0.0) == (direction == BRIDGE_EXTRUDE_POSITIVE_Z) ? 1 : -1;
            break;
        case BRIDGE_EXTRUDE_POSITIVE_NORMAL:
            *normal_sign = 1;
            break;
        case BRIDGE_EXTRUDE_NEGATIVE_NORMAL:
            *normal_sign = -1;
            break;
        default:
            return PRO_TK_BAD_INPUTS;
    }
    return PRO_TK_NO_ERROR;
}

static ProError visit_cap(ProGeomitem *item, ProError status, ProAppData data)
{
    ExtrudeCap *cap = (ExtrudeCap *)data;
    ProPlanedata plane;
    double alignment = 0.0, offset = 0.0;
    double tolerance = cap->depth * 1e-6 + 1e-6;
    int component;

    if (status != PRO_TK_NO_ERROR) return status;
    if (plane_get(item, &plane) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    for (component = 0; component < 3; ++component) {
        alignment += plane.e3[component] * cap->direction[component];
        offset += (plane.origin[component] - cap->origin[component]) * cap->direction[component];
    }
    if (fabs(alignment) > 1.0 - 1e-9) {
        if (offset > 0.0 && fabs(offset - cap->depth) <= tolerance) cap->requested = 1;
        if (offset < 0.0 && fabs(offset + cap->depth) <= tolerance) cap->opposite = 1;
    }
    return PRO_TK_NO_ERROR;
}

static void label_depth_dimension(ProSolid solid, ProFeature *feature)
{
    ProElempath path = NULL;
    ProElempathItem items[3];
    ProDimension dimension;
    int id;

    items[0].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[0].path_item.elem_id = PRO_E_STD_EXT_DEPTH;
    items[1].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[1].path_item.elem_id = PRO_E_EXT_DEPTH_TO;
    items[2].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[2].path_item.elem_id = PRO_E_EXT_DEPTH_TO_VALUE;
    if (ProElempathAlloc(&path) != PRO_TK_NO_ERROR) return;
    if (ProElempathDataSet(path, items, 3) == PRO_TK_NO_ERROR &&
        ProFeatureElemDimensionIdGet(feature, path, &id) == PRO_TK_NO_ERROR &&
        ProModelitemInit((ProMdl)solid, id, PRO_DIMENSION, &dimension) == PRO_TK_NO_ERROR) {
        set_dimension_label(&dimension, "EXTRUDE_DEPTH", feature->id);
    }
    ProElempathFree(&path);
}

static ProError reverse_extrusion(ProFeature *feature, ProFeatureCreateOptions *options)
{
    ProElement tree = NULL, direction;
    ProElempath path = NULL;
    ProElempathItem item;
    ProErrorlist errors = { 0 };
    ProError status;
    int side;

    item.type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    item.path_item.elem_id = PRO_E_STD_DIRECTION;
    TRY(ProFeatureElemtreeExtract(feature, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &tree));
    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, &item, 1));
    TRY(ProElemtreeElementGet(tree, path, &direction));
    TRY(ProElementIntegerGet(direction, NULL, &side));
    if (side != PRO_EXT_CR_IN_SIDE_ONE && side != PRO_EXT_CR_IN_SIDE_TWO) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    TRY(ProElementIntegerSet(direction, -side));
    TRY(ProFeatureWithoptionsRedefine(NULL, feature, tree, options, EXTRUDE_REGEN_FLAGS, &errors));
    TRY(check_active(feature));

cleanup:
    if (path != NULL) ProElempathFree(&path);
    if (tree != NULL) ProFeatureElemtreeFree(feature, tree);
    return status;
}

static ProError extrusion_side(ProFeature *feature, int *side)
{
    ProElement tree = NULL, element;
    ProElempath path = NULL;
    ProElempathItem item;
    ProError status;
    int value;
    BridgeSetStage("read_extrusion_feature_form");
    TRY(ProFeatureElemtreeExtract(feature, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &tree));
    TRY(ProElempathAlloc(&path));
    item.type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    item.path_item.elem_id = PRO_E_FEATURE_FORM;
    TRY(ProElempathDataSet(path, &item, 1));
    TRY(ProElemtreeElementGet(tree, path, &element));
    TRY(ProElementIntegerGet(element, NULL, &value));
    if (value != PRO_EXTRUDE) { status = PRO_TK_INVALID_TYPE; goto cleanup; }
    BridgeSetStage("read_extrusion_native_side");
    TRY(ProElempathFree(&path));
    TRY(ProElempathAlloc(&path));
    item.path_item.elem_id = PRO_E_STD_DIRECTION;
    TRY(ProElempathDataSet(path, &item, 1));
    TRY(ProElemtreeElementGet(tree, path, &element));
    TRY(ProElementIntegerGet(element, NULL, side));
    if (*side != PRO_EXT_CR_IN_SIDE_ONE && *side != PRO_EXT_CR_IN_SIDE_TWO) status = PRO_TK_INVALID_TYPE;
cleanup:
    if (tree) ProFeatureElemtreeFree(feature, tree);
    if (path) ProElempathFree(&path);
    return status;
}

ProError BridgeFlipExtrusion(ProSolid solid, int id, int preview)
{
    ProFeature feature;
    ProFeattype type;
    ProBoolean readonly;
    ProFeatureCreateOptions *options = NULL;
    int *children = NULL, count, before, after, index;
    ProError status;
    BridgeSetStage("check_independent_extrusion_direction");
    TRY(ProFeatureInit(solid, id, &feature));
    TRY(ProFeatureTypeGet(&feature, &type));
    TRY(ProFeatureIsReadonly(&feature, &readonly));
    if (readonly || (type != PRO_FEAT_PROTRUSION && type != PRO_FEAT_FIRST_FEAT && type != PRO_FEAT_DATUM_SURF))
        return PRO_TK_INVALID_TYPE;
    TRY(check_active(&feature));
    TRY(extrusion_side(&feature, &before));
    BridgeSetStage("read_extrusion_child_ids");
    TRY(ProFeatureChildrenGet(&feature, &children, &count));
    ReplyAdd(",\"feature_id\":%d,\"preview\":%s,\"previous_side\":%d,\"target_side\":%d,\"blocking_ids\":[",
             id, preview ? "true" : "false", before, -before);
    for (index = 0; index < count; ++index) ReplyAdd("%s%d", index ? "," : "", children[index]);
    ReplyAdd("]");
    if (preview) goto cleanup;
    BridgeSetStage("extrusion_must_have_no_children");
    if (count) { status = PRO_TK_BAD_CONTEXT; goto cleanup; }
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    BridgeSetStage("redefine_extrusion_side");
    status = reverse_extrusion(&feature, options);
    if (status == PRO_TK_NO_ERROR) status = BridgeRegenVerified(solid);
    if (extrusion_side(&feature, &after) != PRO_TK_NO_ERROR) {
        BridgeSetStage("extrusion_side_unknown_after_edit");
        status = PRO_TK_GENERAL_ERROR;
    } else if (status != PRO_TK_NO_ERROR && before != after) {
        if (reverse_extrusion(&feature, options) != PRO_TK_NO_ERROR || BridgeRegenVerified(solid) != PRO_TK_NO_ERROR ||
            extrusion_side(&feature, &after) != PRO_TK_NO_ERROR || before != after) {
            BridgeSetStage("extrusion_direction_rollback_failed");
            status = PRO_TK_GENERAL_ERROR;
        }
    } else if (status == PRO_TK_NO_ERROR && after != -before) status = PRO_TK_NO_CHANGE;
cleanup:
    if (children) ProArrayFree((ProArray *)&children);
    if (options) ProArrayFree((ProArray *)&options);
    return status;
}

static ProError verify_sketch_parent(ProFeature *extrusion, int sketch_id)
{
    int *parents = NULL;
    int count, index;
    ProError status;

    TRY(ProFeatureParentsGet(extrusion, &parents, &count));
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

ProError BridgeExtrudeCreate(ProSolid solid, int sketch_id, double depth_mm,
                             BridgeExtrudeDirection direction, ProFeature *feature)
{
    ProFeature sketch, created = { 0 };
    ProFeattype sketch_type;
    ProError status, rollback_status;
    ProSection sketch_section = NULL;
    ProSectionShape shape;
    ProMatrix location;
    ProElement tree = NULL, section_tree, depth, from, to, depth_value = NULL, draft;
    ProSelection placement = NULL, sketch_selection = NULL;
    ProFeatureCreateOptions *options = NULL;
    ProErrorlist errors = { 0 };
    ExtrudeCap cap = { 0 };
    int side, normal_sign, component;

    if (solid == NULL || feature == NULL || sketch_id <= 0 ||
        !_finite(depth_mm) || depth_mm <= 0.0) return PRO_TK_BAD_INPUTS;

    BridgeSetStage("validate the closed planar sketch for the extrusion");
    TRY(ProFeatureInit(solid, sketch_id, &sketch));
    TRY(ProFeatureTypeGet(&sketch, &sketch_type));
    if (sketch_type != PRO_FEAT_CURVE) return PRO_TK_INVALID_TYPE;
    TRY(check_active(&sketch));
    TRY(ProFeatureSectionCopy(&sketch, 0, &sketch_section));
    TRY(ProSectionLocationGet(sketch_section, location));
    TRY(ProSectionShapeGet(sketch_section, &shape));
    if (shape != PRO_SECSHAPE_1_CLOSED_LOOP && shape != PRO_SECSHAPE_MULTI_CLOSED_LOOPS) {
        status = PRO_TK_BAD_INPUTS;
        goto cleanup;
    }
    BridgeSetStage("resolve the extrusion direction from the sketch plane");
    TRY(BridgeResolveExtrudeDirection(location, direction, &normal_sign));
    side = normal_sign > 0 ? PRO_EXT_CR_IN_SIDE_ONE : PRO_EXT_CR_IN_SIDE_TWO;

    BridgeSetStage("define the native extrusion and link the external sketch");
    TRY(ProSelectionAlloc(NULL, &sketch, &sketch_selection));
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(add_integer(tree, PRO_E_FEATURE_FORM, PRO_EXTRUDE));
    TRY(add_integer(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE, PRO_EXT_FEAT_TYPE_SOLID));
    TRY(add_integer(tree, PRO_E_REMOVE_MATERIAL, PRO_EXT_MATERIAL_ADD));
    TRY(add_integer(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_EXT_FEAT_FORM_NO_THIN));
    TRY(add_compound(tree, PRO_E_STD_SECTION, &section_tree));
    TRY(add_reference(section_tree, PRO_E_SEC_USE_SKETCH, sketch_selection));
    TRY(add_integer(tree, PRO_E_STD_DIRECTION, side));
    TRY(add_compound(tree, PRO_E_STD_EXT_DEPTH, &depth));
    TRY(add_compound(depth, PRO_E_EXT_DEPTH_FROM, &from));
    TRY(add_integer(from, PRO_E_EXT_DEPTH_FROM_TYPE, PRO_EXT_DEPTH_FROM_NONE));
    TRY(add_compound(depth, PRO_E_EXT_DEPTH_TO, &to));
    TRY(add_integer(to, PRO_E_EXT_DEPTH_TO_TYPE, PRO_EXT_DEPTH_TO_BLIND));
    TRY(ProElementAlloc(PRO_E_EXT_DEPTH_TO_VALUE, &depth_value));
    TRY(ProElementDecimalsSet(depth_value, 8));
    TRY(ProElementDoubleSet(depth_value, depth_mm));
    TRY(ProElemtreeElementAdd(to, NULL, depth_value));
    depth_value = NULL;
    TRY(add_compound(tree, PRO_E_EXT_COMP_DRFT_ANG, &draft));
    TRY(add_integer(draft, PRO_E_EXT_DRFT_ANG, PRO_EXT_DRFT_ANG_NO_DRAFT));
    TRY(make_placement(solid, &placement));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));

    BridgeSetStage("create the linked blind solid extrusion");
    options[0] = PRO_FEAT_CR_NO_OPTS;
    TRY(ProFeatureWithoptionsCreate(placement, tree, options, EXTRUDE_REGEN_FLAGS, &created, &errors));
    TRY(check_active(&created));

    BridgeSetStage("verify the extrusion depth along the requested sketch normal");
    cap.origin = location[3];
    cap.depth = depth_mm;
    for (component = 0; component < 3; ++component) {
        cap.direction[component] = normal_sign * location[2][component];
    }
    TRY(ProFeatureGeomitemVisit(&created, PRO_SURFACE, visit_cap, NULL, &cap));
    if (!cap.requested && cap.opposite) {
        BridgeSetStage("correct and verify the Creo extrusion direction");
        TRY(reverse_extrusion(&created, options));
        cap.opposite = 0;
        TRY(ProFeatureGeomitemVisit(&created, PRO_SURFACE, visit_cap, NULL, &cap));
    }
    if (!cap.requested) {
        status = PRO_TK_E_NOT_FOUND;
        goto cleanup;
    }

    BridgeSetStage("verify the extrusion still links to the standalone sketch");
    TRY(verify_sketch_parent(&created, sketch_id));
    label_depth_dimension(solid, &created);
    *feature = created;

cleanup:
    if (depth_value != NULL) ProElementFree(&depth_value);
    if (tree != NULL) ProElementFree(&tree);
    if (placement != NULL) ProSelectionFree(&placement);
    if (sketch_selection != NULL) ProSelectionFree(&sketch_selection);
    if (sketch_section != NULL) ProSectionFree(&sketch_section);
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback_status = ProFeatureInit(solid, created.id, &created);
        if (rollback_status == PRO_TK_NO_ERROR) rollback_status = remove_failed_feature(solid, created.id);
        if (rollback_status != PRO_TK_NO_ERROR && rollback_status != PRO_TK_NOT_EXIST) {
            BridgeSetStage("remove the failed solid extrusion");
            return rollback_status;
        }
    }
    return status;
}
