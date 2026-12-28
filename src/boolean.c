/* Cutting and joining closed meshes.

   Both meshes are split where they meet, every piece is judged by whether it
   lies inside the other mesh, and the pieces that stay are put together again
   as large flat faces.

   Rounding is what makes this hard. Two rules keep the meshes in agreement:
   meeting points are found from the simplest case to the hardest (corner on
   corner, corner on edge, edge on edge, then faces), and a harder case is only
   looked at when no simpler one has already joined the two parts. Each point is
   stored once, and all faces around it refer to it by number. */
#include "mesh.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

typedef struct { double x, y, z; } vec;

static vec v_from(g3d_vec3 a) { vec v = { a.x, a.y, a.z }; return v; }
static vec v_add(vec a, vec b) { vec v = { a.x + b.x, a.y + b.y, a.z + b.z }; return v; }
static vec v_sub(vec a, vec b) { vec v = { a.x - b.x, a.y - b.y, a.z - b.z }; return v; }
static vec v_mul(vec a, double s) { vec v = { a.x * s, a.y * s, a.z * s }; return v; }
static double v_dot(vec a, vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static vec v_cross(vec a, vec b)
{
    vec v = { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    return v;
}
static double v_length(vec a) { return sqrt(v_dot(a, a)); }
static vec v_unit(vec a)
{
    double length = v_length(a);
    return length > 0 ? v_mul(a, 1 / length) : a;
}

/* ---- Small collections ---- */

typedef struct { int *items, count, capacity; } list;

static void list_add(list *l, int item)
{
    G3D_RESERVE(l->items, l->capacity, l->count + 1);
    l->items[l->count++] = item;
}

static bool list_has(const list *l, int item)
{
    for (int i = 0; i < l->count; i++)
        if (l->items[i] == item)
            return true;
    return false;
}

static void list_add_new(list *l, int item)
{
    if (!list_has(l, item))
        list_add(l, item);
}

/* Remembers a number for a pair of numbers. */
typedef struct { int a, b, value; } pair_slot; /* a is stored + 1, so 0 is empty */
typedef struct { pair_slot *slots; int size, count; } pair_map;

static pair_slot *pair_find(const pair_map *map, int a, int b)
{
    unsigned mask = (unsigned)map->size - 1;
    unsigned at = g3d_hash((uint32_t)a * 0x9e3779b1U ^ g3d_hash((uint32_t)b)) & mask;
    while (map->slots[at].a && (map->slots[at].a != a + 1 || map->slots[at].b != b))
        at = (at + 1) & mask;
    return &map->slots[at];
}

static const int *pair_get(const pair_map *map, int a, int b)
{
    if (!map->size)
        return NULL;
    const pair_slot *slot = pair_find(map, a, b);
    return slot->a ? &slot->value : NULL;
}

static void pair_set(pair_map *map, int a, int b, int value)
{
    if (map->count * 2 >= map->size) {
        pair_map bigger = { NULL, map->size ? map->size * 2 : 64, map->count };
        bigger.slots = g3d_alloc((size_t)bigger.size, sizeof *bigger.slots);
        for (int i = 0; i < map->size; i++)
            if (map->slots[i].a)
                *pair_find(&bigger, map->slots[i].a - 1, map->slots[i].b) = map->slots[i];
        free(map->slots);
        *map = bigger;
    }
    pair_slot *slot = pair_find(map, a, b);
    map->count += !slot->a;
    slot->a = a + 1;
    slot->b = b;
    slot->value = value;
}

static void edge_mark(pair_map *map, int a, int b) { pair_set(map, a < b ? a : b, a < b ? b : a, 1); }
static bool edge_marked(const pair_map *map, int a, int b) { return pair_get(map, a < b ? a : b, a < b ? b : a) != NULL; }

/* ---- The two meshes as triangles ---- */

typedef struct { int a, b; list points; } edge;  /* points lie between the ends */
typedef struct {
    int v[3], e[3];  /* e[i] joins v[i] and v[i + 1] */
    int face;        /* counted over both meshes */
    vec normal;
    list points;     /* inside the triangle, not on its edges */
    pair_map lines;  /* cuts across the triangle */
    double min[3], max[3];
} triangle;

typedef struct { const g3d_mesh *mesh; int first_vertex, first_edge, edge_count, first_triangle, triangle_count, first_face; } side;

typedef struct {
    side sides[2];
    vec *points;
    int point_count, point_capacity;
    int *alias; /* corner of either mesh -> point */
    edge *edges;
    int edge_count, edge_capacity;
    triangle *triangles;
    int triangle_count;
    list pairs;     /* triangles of both meshes whose boxes meet, two by two */
    pair_map walls; /* edges where the surfaces meet, so sides may change across them */
    double tolerance;
} work;

static int add_point(work *w, vec p)
{
    G3D_RESERVE(w->points, w->point_capacity, w->point_count + 1);
    w->points[w->point_count] = p;
    return w->point_count++;
}

static void load_side(work *w, int index, const g3d_mesh *mesh, int first_vertex, int first_face, triangle *out)
{
    side *s = &w->sides[index];
    pair_map known = { 0 };
    s->mesh = mesh;
    s->first_vertex = first_vertex;
    s->first_face = first_face;
    s->first_edge = w->edge_count;
    s->first_triangle = w->triangle_count;
    for (int v = 0; v < mesh->vert_count; v++)
        w->alias[first_vertex + v] = add_point(w, v_from(mesh->verts[v]));
    for (int f = 0; f < mesh->face_count; f++) {
        const g3d_face *face = &mesh->faces[f];
        int *corners = g3d_alloc((size_t)(face->count - 2) * 3, sizeof *corners);
        g3d_face_triangulate(mesh, f, corners);
        for (int t = 0; t < face->count - 2; t++) {
            triangle *triangle = &out[w->triangle_count++];
            triangle->face = first_face + f;
            for (int i = 0; i < 3; i++)
                triangle->v[i] = first_vertex + mesh->corners[face->first + corners[3 * t + i]].vertex;
            for (int i = 0; i < 3; i++) {
                int a = triangle->v[i], b = triangle->v[(i + 1) % 3], low = a < b ? a : b, high = a < b ? b : a;
                const int *found = pair_get(&known, low, high);
                if (found) {
                    triangle->e[i] = *found;
                    continue;
                }
                G3D_RESERVE(w->edges, w->edge_capacity, w->edge_count + 1);
                edge e = { low, high, { NULL, 0, 0 } };
                w->edges[w->edge_count] = e;
                triangle->e[i] = w->edge_count;
                pair_set(&known, low, high, w->edge_count++);
            }
        }
        free(corners);
    }
    s->edge_count = w->edge_count - s->first_edge;
    s->triangle_count = w->triangle_count - s->first_triangle;
    free(known.slots);
}

static void measure(work *w, triangle *t)
{
    vec p[3];
    for (int i = 0; i < 3; i++)
        p[i] = w->points[t->v[i]];
    t->normal = v_unit(v_cross(v_sub(p[1], p[0]), v_sub(p[2], p[0])));
    for (int axis = 0; axis < 3; axis++) {
        t->min[axis] = DBL_MAX;
        t->max[axis] = -DBL_MAX;
        for (int i = 0; i < 3; i++) {
            double x = axis == 0 ? p[i].x : axis == 1 ? p[i].y : p[i].z;
            t->min[axis] = fmin(t->min[axis], x - 2 * w->tolerance);
            t->max[axis] = fmax(t->max[axis], x + 2 * w->tolerance);
        }
    }
}

typedef struct { double min; int index; } sweep;

static int by_min(const void *a, const void *b)
{
    const sweep *x = a, *y = b;
    return x->min < y->min ? -1 : x->min > y->min ? 1 : x->index - y->index;
}

static void find_pairs(work *w)
{
    const side *a = &w->sides[0], *b = &w->sides[1];
    sweep *order = g3d_alloc((size_t)w->triangle_count, sizeof *order);
    double widest[2] = { 0, 0 };
    for (int i = 0; i < w->triangle_count; i++) {
        const triangle *t = &w->triangles[i];
        order[i].min = t->min[0];
        order[i].index = i;
        int of = i >= b->first_triangle;
        widest[of] = fmax(widest[of], t->max[0] - t->min[0]);
    }
    qsort(order + b->first_triangle, (size_t)b->triangle_count, sizeof *order, by_min);
    for (int i = 0; i < a->triangle_count; i++) {
        const triangle *t = &w->triangles[i];
        int low = b->first_triangle, high = w->triangle_count;
        while (low < high) {
            int middle = low + (high - low) / 2;
            if (order[middle].min < t->min[0] - widest[1])
                low = middle + 1;
            else
                high = middle;
        }
        for (; low < w->triangle_count && order[low].min <= t->max[0]; low++) {
            const triangle *u = &w->triangles[order[low].index];
            bool meet = true;
            for (int axis = 0; axis < 3; axis++)
                meet = meet && t->min[axis] <= u->max[axis] && u->min[axis] <= t->max[axis];
            if (meet) {
                list_add(&w->pairs, i);
                list_add(&w->pairs, order[low].index);
            }
        }
    }
    free(order);
}

/* ---- Finding the points where the meshes meet ---- */

static bool on_edge(const edge *e, int p) { return e->a == p || e->b == p || list_has(&e->points, p); }

static bool on_triangle(const work *w, const triangle *t, int p)
{
    for (int i = 0; i < 3; i++)
        if (on_edge(&w->edges[t->e[i]], p))
            return true;
    return list_has(&t->points, p);
}

static bool edges_joined(const edge *e, const edge *f)
{
    if (on_edge(f, e->a) || on_edge(f, e->b))
        return true;
    for (int i = 0; i < e->points.count; i++)
        if (on_edge(f, e->points.items[i]))
            return true;
    return false;
}

static bool edge_joined(const work *w, const edge *e, const triangle *t)
{
    if (on_triangle(w, t, e->a) || on_triangle(w, t, e->b))
        return true;
    for (int i = 0; i < e->points.count; i++)
        if (on_triangle(w, t, e->points.items[i]))
            return true;
    return false;
}

static void corner_on_edge(work *w, int p, edge *e)
{
    if (on_edge(e, p))
        return;
    vec a = w->points[e->a], d = v_sub(w->points[e->b], a), to = v_sub(w->points[p], a);
    double length = v_length(d), along = length > 0 ? v_dot(to, d) / length : 0;
    if (along > 0 && along < length && v_length(v_sub(to, v_mul(d, along / length))) < w->tolerance)
        list_add(&e->points, p);
}

static void edge_on_edge(work *w, edge *e, edge *f)
{
    if (edges_joined(e, f))
        return;
    vec p = w->points[e->a], q = w->points[f->a], d = v_sub(w->points[e->b], p), g = v_sub(w->points[f->b], q);
    vec n = v_cross(d, g), r = v_sub(q, p);
    double nn = v_dot(n, n);
    if (nn < 1e-12 * v_dot(d, d) * v_dot(g, g)) /* parallel: their ends have been looked at */
        return;
    double s = v_dot(v_cross(r, g), n) / nn, t = v_dot(v_cross(r, d), n) / nn;
    if (s <= 0 || s >= 1 || t <= 0 || t >= 1 || fabs(v_dot(r, n)) >= w->tolerance * sqrt(nn))
        return;
    int point = add_point(w, v_mul(v_add(v_add(p, v_mul(d, s)), v_add(q, v_mul(g, t))), 0.5));
    list_add(&e->points, point);
    list_add(&f->points, point);
}

/* On which side the line p-q passes the edge. Always worked out in the same
   direction, so that both triangles beside the edge get the same answer. */
static double passes(const work *w, vec p, vec q, const triangle *t, int i)
{
    const edge *e = &w->edges[t->e[i]];
    vec a = v_sub(w->points[e->a], p), b = v_sub(w->points[e->b], p);
    double volume = v_dot(v_cross(a, b), v_sub(q, p));
    return e->a == t->v[i] ? volume : -volume;
}

static void corner_on_face(work *w, int p, triangle *t)
{
    vec at = w->points[p];
    if (fabs(v_dot(v_sub(at, w->points[t->v[0]]), t->normal)) >= w->tolerance || on_triangle(w, t, p))
        return;
    for (int i = 0; i < 3; i++)
        if (passes(w, at, v_add(at, t->normal), t, i) <= 0)
            return;
    list_add(&t->points, p);
}

static void edge_through_face(work *w, edge *e, triangle *t)
{
    vec p = w->points[e->a], q = w->points[e->b], base = w->points[t->v[0]];
    double from = v_dot(v_sub(p, base), t->normal), to = v_dot(v_sub(q, base), t->normal);
    if ((from > 0) == (to > 0) || from == to || edge_joined(w, e, t))
        return;
    int left = 0, right = 0;
    for (int i = 0; i < 3; i++) {
        double side = passes(w, p, q, t, i);
        left += side > 0;
        right += side < 0;
    }
    if (left && right)
        return;
    int point = add_point(w, v_add(p, v_mul(v_sub(q, p), from / (from - to))));
    list_add(&e->points, point);
    list_add(&t->points, point);
}

/* Joins corners of the second mesh to corners of the first in the same place. */
static void weld(work *w)
{
    for (int i = 0; i < w->pairs.count; i += 2) {
        const triangle *t = &w->triangles[w->pairs.items[i]], *u = &w->triangles[w->pairs.items[i + 1]];
        for (int j = 0; j < 3; j++)
            for (int k = 0; k < 3; k++)
                if (v_length(v_sub(w->points[t->v[j]], w->points[u->v[k]])) < w->tolerance && w->alias[u->v[k]] == u->v[k])
                    w->alias[u->v[k]] = t->v[j];
    }
    for (int i = 0; i < w->edge_count; i++) {
        w->edges[i].a = w->alias[w->edges[i].a];
        w->edges[i].b = w->alias[w->edges[i].b];
    }
    for (int i = 0; i < w->triangle_count; i++)
        for (int j = 0; j < 3; j++)
            w->triangles[i].v[j] = w->alias[w->triangles[i].v[j]];
}

static void find_points(work *w)
{
    weld(w);
    for (int step = 0; step < 4; step++)
        for (int i = 0; i < w->pairs.count; i += 2)
            for (int swap = 0; swap < 2; swap++) {
                triangle *t = &w->triangles[w->pairs.items[i + swap]], *u = &w->triangles[w->pairs.items[i + 1 - swap]];
                for (int j = 0; j < 3; j++) {
                    if (step == 2)
                        corner_on_face(w, t->v[j], u);
                    else if (step == 3)
                        edge_through_face(w, &w->edges[t->e[j]], u);
                    else
                        for (int k = 0; k < 3; k++)
                            if (step == 0)
                                corner_on_edge(w, t->v[j], &w->edges[u->e[k]]);
                            else if (!swap)
                                edge_on_edge(w, &w->edges[t->e[j]], &w->edges[u->e[k]]);
                }
            }
}

/* ---- Drawing the cuts on each triangle ---- */

typedef struct { double along; int point; } placed;

static int by_place(const void *a, const void *b)
{
    const placed *x = a, *y = b;
    return x->along < y->along ? -1 : x->along > y->along ? 1 : x->point - y->point;
}

/* The numbers of all points on an edge, from one given end to the other. */
static list edge_chain(const work *w, const edge *e, int from)
{
    int count = e->points.count + 2;
    placed *order = g3d_alloc((size_t)count, sizeof *order);
    vec base = w->points[from], d = v_sub(w->points[e->a == from ? e->b : e->a], base);
    for (int i = 0; i < e->points.count; i++) {
        order[i].point = e->points.items[i];
        order[i].along = v_dot(v_sub(w->points[order[i].point], base), d);
    }
    order[count - 2].point = from;
    order[count - 2].along = -DBL_MAX;
    order[count - 1].point = e->a == from ? e->b : e->a;
    order[count - 1].along = DBL_MAX;
    qsort(order, (size_t)count, sizeof *order, by_place);
    list chain = { 0 };
    for (int i = 0; i < count; i++)
        list_add(&chain, order[i].point);
    free(order);
    return chain;
}

/* Marks the line through a set of points as a cut on a triangle. */
static void draw_line(work *w, triangle *t, const list *points)
{
    if (points->count < 2)
        return;
    /* If all are on one edge, there is nothing to cut, but the surfaces do meet there. */
    for (int i = 0; i < 3; i++) {
        const edge *e = &w->edges[t->e[i]];
        int inside = 0;
        for (int j = 0; j < points->count; j++)
            inside += on_edge(e, points->items[j]);
        if (inside < points->count)
            continue;
        list chain = edge_chain(w, e, e->a);
        int first = -1, last = 0;
        for (int j = 0; j < chain.count; j++)
            if (list_has(points, chain.items[j])) {
                first = first < 0 ? j : first;
                last = j;
            }
        for (int j = first; j < last; j++)
            edge_mark(&w->walls, chain.items[j], chain.items[j + 1]);
        free(chain.items);
        return;
    }
    vec base = w->points[points->items[0]], d = { 0, 0, 0 };
    for (int i = 0; i < points->count; i++)
        for (int j = 0; j < i; j++) {
            vec apart = v_sub(w->points[points->items[i]], w->points[points->items[j]]);
            if (v_dot(apart, apart) > v_dot(d, d))
                d = apart;
        }
    placed *order = g3d_alloc((size_t)points->count, sizeof *order);
    for (int i = 0; i < points->count; i++) {
        order[i].point = points->items[i];
        order[i].along = v_dot(v_sub(w->points[order[i].point], base), d);
    }
    qsort(order, (size_t)points->count, sizeof *order, by_place);
    for (int i = 0; i + 1 < points->count; i++) {
        edge_mark(&t->lines, order[i].point, order[i + 1].point);
        edge_mark(&w->walls, order[i].point, order[i + 1].point);
    }
    free(order);
}

static list shared_points(const work *w, const triangle *t, const triangle *u)
{
    list shared = { 0 };
    for (int i = 0; i < 3; i++) {
        const edge *e = &w->edges[t->e[i]];
        for (int j = -2; j < e->points.count; j++) {
            int p = j == -2 ? e->a : j == -1 ? e->b : e->points.items[j];
            if (on_triangle(w, u, p))
                list_add_new(&shared, p);
        }
    }
    for (int i = 0; i < t->points.count; i++)
        if (on_triangle(w, u, t->points.items[i]))
            list_add_new(&shared, t->points.items[i]);
    return shared;
}

static bool in_line(const work *w, const list *points)
{
    vec base = w->points[points->items[0]], d = { 0, 0, 0 };
    for (int i = 1; i < points->count; i++) {
        vec to = v_sub(w->points[points->items[i]], base);
        if (v_dot(to, to) > v_dot(d, d))
            d = to;
    }
    d = v_unit(d);
    for (int i = 1; i < points->count; i++)
        if (v_length(v_cross(v_sub(w->points[points->items[i]], base), d)) > 8 * w->tolerance)
            return false;
    return true;
}

static bool lies_flat(const work *w, const triangle *t, const triangle *u)
{
    for (int i = 0; i < 3; i++)
        if (fabs(v_dot(v_sub(w->points[u->v[i]], w->points[t->v[0]]), t->normal)) > 2 * w->tolerance)
            return false;
    return true;
}

static void draw_cuts(work *w)
{
    for (int i = 0; i < w->pairs.count; i += 2) {
        triangle *t = &w->triangles[w->pairs.items[i]], *u = &w->triangles[w->pairs.items[i + 1]];
        list shared = shared_points(w, t, u);
        if (shared.count > 1 && !lies_flat(w, t, u) && !lies_flat(w, u, t) && in_line(w, &shared)) {
            draw_line(w, t, &shared);
            draw_line(w, u, &shared);
        } else if (shared.count > 1) {
            /* Both lie in one plane, so each outline cuts the other. */
            for (int k = 0; k < 6; k++) {
                const edge *e = &w->edges[k < 3 ? t->e[k] : u->e[k - 3]];
                list part = { 0 };
                for (int j = 0; j < shared.count; j++)
                    if (on_edge(e, shared.items[j]))
                        list_add(&part, shared.items[j]);
                draw_line(w, k < 3 ? u : t, &part);
                free(part.items);
            }
        }
        free(shared.items);
    }
}

/* ---- Turning outlines into polygons ---- */

typedef struct { int from, to; } step;

/* A flat drawing seen from the front. */
typedef struct { const work *w; int axis; bool turned; } sheet;

static sheet sheet_new(const work *w, vec normal)
{
    double x = fabs(normal.x), y = fabs(normal.y), z = fabs(normal.z);
    sheet s = { w, x > y && x > z ? 0 : y > z ? 1 : 2, false };
    s.turned = (s.axis == 0 ? normal.x : s.axis == 1 ? normal.y : normal.z) < 0;
    return s;
}

static g3d_point2 flatten(const sheet *s, int point)
{
    vec p = s->w->points[point];
    g3d_point2 flat = { s->axis == 0 ? p.y : s->axis == 1 ? p.z : p.x, s->axis == 0 ? p.z : s->axis == 1 ? p.x : p.y };
    if (s->turned)
        flat.x = -flat.x;
    return flat;
}

static double loop_area(const sheet *s, const int *loop, int count)
{
    double area = 0;
    g3d_point2 base = flatten(s, loop[0]);
    for (int i = 1; i + 1 < count; i++) {
        g3d_point2 a = flatten(s, loop[i]), b = flatten(s, loop[i + 1]);
        area += (a.x - base.x) * (b.y - base.y) - (a.y - base.y) * (b.x - base.x);
    }
    return area / 2;
}

static bool loop_contains(const sheet *s, const list *loop, g3d_point2 p)
{
    bool inside = false;
    for (int i = 0, j = loop->count - 1; i < loop->count; j = i++) {
        g3d_point2 a = flatten(s, loop->items[i]), b = flatten(s, loop->items[j]);
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
            inside = !inside;
    }
    return inside;
}

static double turn(g3d_point2 a, g3d_point2 b, g3d_point2 c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

static bool lines_cross(const sheet *s, int a, int b, int c, int d)
{
    if (a == c || a == d || b == c || b == d)
        return false;
    g3d_point2 p = flatten(s, a), q = flatten(s, b), r = flatten(s, c), t = flatten(s, d);
    double r_side = turn(p, q, r), t_side = turn(p, q, t), p_side = turn(r, t, p), q_side = turn(r, t, q);
    return !((r_side > 0 && t_side > 0) || (r_side < 0 && t_side < 0) || (p_side > 0 && q_side > 0) ||
             (p_side < 0 && q_side < 0));
}

static bool crosses_loop(const sheet *s, const list *loop, int a, int b)
{
    for (int i = 0; i < loop->count; i++)
        if (lines_cross(s, a, b, loop->items[i], loop->items[(i + 1) % loop->count]))
            return true;
    return false;
}

/* Runs the outline into a hole and back along the shortest free line. */
static bool open_hole(const sheet *s, list *outline, const list *loops, const int *owner, int count, int hole)
{
    const list *h = &loops[hole];
    double best = DBL_MAX;
    int from = -1, into = -1;
    for (int i = 0; i < outline->count; i++)
        for (int j = 0; j < h->count; j++) {
            vec apart = v_sub(s->w->points[outline->items[i]], s->w->points[h->items[j]]);
            double length = v_dot(apart, apart);
            if (length >= best || crosses_loop(s, outline, outline->items[i], h->items[j]))
                continue;
            /* Where the outline passes a point twice, only one passage faces the hole. */
            g3d_point2 at = flatten(s, outline->items[i]), to = flatten(s, h->items[j]);
            g3d_point2 before = flatten(s, outline->items[(i + outline->count - 1) % outline->count]);
            g3d_point2 after = flatten(s, outline->items[(i + 1) % outline->count]);
            bool left_in = turn(before, at, to) > 0, left_out = turn(at, after, to) > 0;
            if (turn(before, at, after) > 0 ? !(left_in && left_out) : !(left_in || left_out))
                continue;
            bool free_line = true;
            for (int k = 0; k < count && free_line; k++)
                free_line = owner[k] != owner[hole] || !crosses_loop(s, &loops[k], outline->items[i], h->items[j]);
            if (!free_line)
                continue;
            best = length;
            from = i;
            into = j;
        }
    if (from < 0)
        return false;
    list joined = { 0 };
    for (int i = 0; i <= from; i++)
        list_add(&joined, outline->items[i]);
    for (int j = 0; j <= h->count; j++)
        list_add(&joined, h->items[(into + j) % h->count]);
    for (int i = from; i < outline->count; i++)
        list_add(&joined, outline->items[i]);
    free(outline->items);
    *outline = joined;
    return true;
}

typedef struct { int from, to; double angle; bool used; } spoke;

static int by_from(const void *a, const void *b)
{
    const spoke *x = a, *y = b;
    if (x->from != y->from)
        return x->from - y->from;
    return x->angle < y->angle ? -1 : x->angle > y->angle ? 1 : x->to - y->to;
}

static int first_spoke(const spoke *spokes, int count, int from)
{
    int low = 0, high = count;
    while (low < high) {
        int middle = low + (high - low) / 2;
        if (spokes[middle].from < from)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

/* Finds the areas to the left of a set of directed lines, one outline each.
   Holes are joined to their outline. Outlines are added to `out` as a length
   followed by point numbers. */
static bool trace(const sheet *s, const step *steps, int count, list *out)
{
    spoke *spokes = g3d_alloc((size_t)count, sizeof *spokes);
    for (int i = 0; i < count; i++) {
        g3d_point2 a = flatten(s, steps[i].from), b = flatten(s, steps[i].to);
        spoke k = { steps[i].from, steps[i].to, atan2(b.y - a.y, b.x - a.x), false };
        spokes[i] = k;
    }
    qsort(spokes, (size_t)count, sizeof *spokes, by_from);
    list *loops = g3d_alloc((size_t)count + 1, sizeof *loops);
    double *area = g3d_alloc((size_t)count + 1, sizeof *area);
    int loop_count = 0;
    bool ok = true;
    for (int i = 0; i < count && ok; i++) {
        if (spokes[i].used)
            continue;
        list *loop = &loops[loop_count];
        int at = i;
        while (!spokes[at].used) {
            spokes[at].used = true;
            list_add(loop, spokes[at].from);
            /* Turn as sharply left as possible: the first line clockwise from
               the one we came along. */
            int here = spokes[at].to, first = first_spoke(spokes, count, here), next = -1, last = first;
            g3d_point2 a = flatten(s, here), b = flatten(s, spokes[at].from);
            double back = atan2(b.y - a.y, b.x - a.x);
            for (; last < count && spokes[last].from == here; last++)
                if (spokes[last].to != spokes[at].from && spokes[last].angle <= back)
                    next = last;
            if (next < 0)
                for (int k = first; k < last; k++)
                    if (spokes[k].to != spokes[at].from)
                        next = k;
            if (next < 0 && first < last)
                next = first;
            if (next < 0) {
                ok = false; /* a line that leads nowhere */
                break;
            }
            at = next;
        }
        ok = ok && at == i;
        area[loop_count] = loop_area(s, loop->items, loop->count);
        loop_count++;
    }
    int *owner = g3d_alloc((size_t)loop_count + 1, sizeof *owner);
    double least = s->w->tolerance * s->w->tolerance;
    for (int i = 0; i < loop_count && ok; i++) {
        owner[i] = -1;
        if (area[i] >= 0 || -area[i] < least)
            continue;
        for (int k = 0; k < loop_count; k++) {
            if (area[k] <= least || (owner[i] >= 0 && area[k] >= area[owner[i]]))
                continue;
            int probe = 0;
            while (probe < loops[i].count && list_has(&loops[k], loops[i].items[probe]))
                probe++;
            if (probe < loops[i].count && loop_contains(s, &loops[k], flatten(s, loops[i].items[probe])))
                owner[i] = k;
        }
        ok = owner[i] >= 0;
    }
    for (int i = 0; i < loop_count && ok; i++) {
        if (area[i] <= least)
            continue;
        for (int k = 0; k < loop_count && ok; k++)
            if (owner[k] == i)
                ok = open_hole(s, &loops[i], loops, owner, loop_count, k);
        list_add(out, loops[i].count);
        for (int j = 0; j < loops[i].count; j++)
            list_add(out, loops[i].items[j]);
    }
    for (int i = 0; i <= count; i++)
        free(loops[i].items);
    free(owner);
    free(area);
    free(loops);
    free(spokes);
    return ok;
}

/* Triangles as point numbers, three per triangle. */
static void outline_triangles(const sheet *s, const int *outline, int count, list *out)
{
    g3d_point2 *flat = g3d_alloc((size_t)count, sizeof *flat);
    int *corners = g3d_alloc((size_t)(count - 2) * 3, sizeof *corners);
    for (int i = 0; i < count; i++)
        flat[i] = flatten(s, outline[i]);
    g3d_polygon_triangulate(flat, count, corners);
    for (int i = 0; i < (count - 2) * 3; i++)
        list_add(out, outline[corners[i]]);
    free(corners);
    free(flat);
}

/* ---- Splitting, judging and putting together ---- */

typedef struct { int v[3], triangle, root, group; bool keep; } shard;

static int shard_root(shard *shards, int i)
{
    while (shards[i].root != i)
        i = shards[i].root = shards[shards[i].root].root;
    return i;
}

static bool split_triangle(const work *w, int index, list *out)
{
    const triangle *t = &w->triangles[index];
    list border = { 0 }, inner = { 0 }; /* pairs of point numbers */
    for (int i = 0; i < 3; i++) {
        list chain = edge_chain(w, &w->edges[t->e[i]], t->v[i]);
        for (int j = 0; j + 1 < chain.count; j++) {
            list_add(&border, chain.items[j]);
            list_add(&border, chain.items[j + 1]);
        }
        free(chain.items);
    }
    pair_map outside = { 0 };
    for (int i = 0; i < border.count; i += 2)
        edge_mark(&outside, border.items[i], border.items[i + 1]);
    for (int i = 0; i < t->lines.size; i++) {
        const pair_slot *slot = &t->lines.slots[i];
        if (slot->a && !edge_marked(&outside, slot->a - 1, slot->b)) {
            list_add(&inner, slot->a - 1);
            list_add(&inner, slot->b);
        }
    }
    free(outside.slots);
    /* Lines that end inside the triangle cut nothing off. */
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < inner.count; i += 2)
            for (int end = 0; end < 2; end++) {
                int p = inner.items[i + end], uses = 0;
                for (int j = 0; j < inner.count; j++)
                    uses += inner.items[j] == p;
                if (uses > 1 || list_has(&border, p))
                    continue;
                inner.items[i] = inner.items[inner.count - 2];
                inner.items[i + 1] = inner.items[inner.count - 1];
                inner.count -= 2;
                again = true;
                i -= 2;
                break;
            }
    }
    bool ok = true;
    if (border.count == 6 && !inner.count) {
        for (int i = 0; i < 3; i++)
            list_add(out, t->v[i]);
    } else {
        step *steps = g3d_alloc((size_t)(border.count / 2 + inner.count), sizeof *steps);
        int count = 0;
        for (int i = 0; i < border.count; i += 2) {
            step line = { border.items[i], border.items[i + 1] };
            steps[count++] = line;
        }
        for (int i = 0; i < inner.count; i += 2) {
            step line = { inner.items[i], inner.items[i + 1] }, back = { line.to, line.from };
            steps[count++] = line;
            steps[count++] = back;
        }
        sheet s = sheet_new(w, t->normal);
        list outlines = { 0 };
        ok = trace(&s, steps, count, &outlines);
        for (int i = 0; i < outlines.count && ok; i += outlines.items[i] + 1)
            outline_triangles(&s, outlines.items + i + 1, outlines.items[i], out);
        free(outlines.items);
        free(steps);
    }
    free(inner.items);
    free(border.items);
    return ok;
}

/* How often a mesh wraps around a point: 1 inside (-1 if turned over), 0 outside. Unlike shooting
   a ray, this has no unlucky directions. */
static double winding(const work *w, const side *s, vec p)
{
    double sum = 0;
    for (int i = s->first_triangle; i < s->first_triangle + s->triangle_count; i++) {
        const triangle *t = &w->triangles[i];
        vec a = v_sub(w->points[t->v[0]], p), b = v_sub(w->points[t->v[1]], p), c = v_sub(w->points[t->v[2]], p);
        double la = v_length(a), lb = v_length(b), lc = v_length(c);
        sum += atan2(v_dot(a, v_cross(b, c)), la * lb * lc + v_dot(a, b) * lc + v_dot(b, c) * la + v_dot(c, a) * lb);
    }
    return sum / (2 * 3.14159265358979323846);
}

/* 1 or -1 when the point lies on the mesh, facing the same or the other way. */
static int lies_on(const work *w, const side *s, vec p, vec normal)
{
    for (int i = s->first_triangle; i < s->first_triangle + s->triangle_count; i++) {
        const triangle *t = &w->triangles[i];
        double facing = v_dot(normal, t->normal);
        if (fabs(facing) < 0.999 || fabs(v_dot(v_sub(p, w->points[t->v[0]]), t->normal)) > 2 * w->tolerance)
            continue;
        bool inside = true;
        for (int k = 0; k < 3 && inside; k++)
            inside = passes(w, p, v_add(p, t->normal), t, k) >= 0;
        if (inside)
            return facing > 0 ? 1 : -1;
    }
    return 0;
}

static bool wanted(g3d_boolean_type type, int of, bool inside, int on)
{
    if (on) /* both have a surface here: keep one if they agree, and none if they cancel out */
        return of == 0 && on > 0;
    if (type == G3D_UNION)
        return !inside;
    return type == G3D_INTERSECT ? inside : inside == (of == 1);
}

static vec shard_cross(const work *w, const shard *s)
{
    return v_cross(v_sub(w->points[s->v[1]], w->points[s->v[0]]), v_sub(w->points[s->v[2]], w->points[s->v[0]]));
}

/* Pieces that are connected without crossing a cut are all on the same side,
   so only the largest of each patch is looked at. */
static void judge(work *w, shard *shards, int count, g3d_boolean_type type)
{
    for (int of = 0; of < 2; of++) {
        pair_map half = { 0 };
        for (int i = 0; i < count; i++) {
            if ((shards[i].triangle >= w->sides[1].first_triangle) != of)
                continue;
            for (int k = 0; k < 3; k++) {
                int a = shards[i].v[k], b = shards[i].v[(k + 1) % 3];
                const int *other = pair_get(&half, b, a);
                if (other && !edge_marked(&w->walls, a, b))
                    shards[shard_root(shards, i)].root = shard_root(shards, *other);
                pair_set(&half, a, b, i);
            }
        }
        free(half.slots);
    }
    int *largest = g3d_alloc((size_t)count, sizeof *largest);
    double *size = g3d_alloc((size_t)count, sizeof *size);
    for (int i = 0; i < count; i++) {
        int root = shard_root(shards, i);
        double area = v_length(shard_cross(w, &shards[i]));
        if (area > size[root] || !size[root]) {
            size[root] = area;
            largest[root] = i;
        }
    }
    for (int i = 0; i < count; i++) {
        if (shards[i].root != i)
            continue;
        const shard *s = &shards[largest[i]];
        int of = s->triangle >= w->sides[1].first_triangle;
        vec p = v_mul(v_add(v_add(w->points[s->v[0]], w->points[s->v[1]]), w->points[s->v[2]]), 1.0 / 3);
        const side *other = &w->sides[1 - of];
        int on = lies_on(w, other, p, w->triangles[s->triangle].normal);
        shards[i].keep = wanted(type, of, !on && fabs(winding(w, other, p)) > 0.5, on);
    }
    for (int i = 0; i < count; i++)
        shards[i].keep = shards[shard_root(shards, i)].keep;
    free(size);
    free(largest);
}

typedef struct { int from, to, group; } border;

static int by_group(const void *a, const void *b)
{
    const border *x = a, *y = b;
    return x->group != y->group ? x->group - y->group : x->from != y->from ? x->from - y->from : x->to - y->to;
}

/* Points in the middle of a straight line between two faces are left over from
   the cutting. */
static int straighten(const work *w, border *borders, int count)
{
    int *uses = g3d_alloc((size_t)w->point_count, sizeof *uses);
    int (*touch)[4] = g3d_alloc((size_t)w->point_count, sizeof *touch);
    pair_map half = { 0 };
    for (int i = 0; i < count; i++) {
        int ends[2] = { borders[i].from, borders[i].to };
        pair_set(&half, borders[i].from, borders[i].to, i);
        for (int k = 0; k < 2; k++) {
            if (uses[ends[k]] < 4)
                touch[ends[k]][uses[ends[k]]] = i;
            uses[ends[k]]++;
        }
    }
    for (int p = 0; p < w->point_count; p++) {
        if (uses[p] != 4)
            continue;
        int in[2], outward[2], ins = 0, outs = 0;
        for (int k = 0; k < 4; k++) {
            int b = touch[p][k];
            if (borders[b].to == p && ins < 2)
                in[ins++] = b;
            else if (borders[b].from == p && outs < 2)
                outward[outs++] = b;
        }
        if (ins != 2 || outs != 2)
            continue;
        if (borders[in[0]].group != borders[outward[0]].group) {
            int swap = outward[0];
            outward[0] = outward[1];
            outward[1] = swap;
        }
        int a = borders[in[0]].from, b = borders[outward[0]].to;
        if (borders[in[0]].group != borders[outward[0]].group || borders[in[1]].group != borders[outward[1]].group ||
            borders[in[0]].group == borders[in[1]].group || borders[in[1]].from != b || borders[outward[1]].to != a || a == b)
            continue;
        const int *known = pair_get(&half, a, b), *back = pair_get(&half, b, a);
        vec d = v_sub(w->points[b], w->points[a]), to = v_sub(w->points[p], w->points[a]);
        double length = v_length(d), along = length > 0 ? v_dot(to, d) / length : 0;
        if ((known && *known >= 0) || (back && *back >= 0) || along <= 0 || along >= length ||
            v_length(v_sub(to, v_mul(d, along / length))) > 2 * w->tolerance)
            continue;
        for (int k = 0; k < 2; k++) {
            int kept = in[k], dropped = outward[k], end = borders[dropped].to;
            pair_set(&half, borders[kept].from, p, -1);
            pair_set(&half, p, end, -1);
            borders[kept].to = end;
            borders[dropped].from = borders[dropped].to = -1;
            pair_set(&half, borders[kept].from, end, kept);
            for (int j = 0; j < 4 && uses[end] == 4; j++)
                if (touch[end][j] == dropped)
                    touch[end][j] = kept;
        }
    }
    free(half.slots);
    free(touch);
    free(uses);
    int left = 0;
    for (int i = 0; i < count; i++)
        if (borders[i].from >= 0)
            borders[left++] = borders[i];
    return left;
}

static const g3d_face *source_face(const work *w, const triangle *t, int *of)
{
    *of = t->face >= w->sides[1].first_face;
    return &w->sides[*of].mesh->faces[t->face - w->sides[*of].first_face];
}

typedef struct {
    int source; /* a triangle of the original face */
    int patch;
    bool flat;
} group_info;

static g3d_vec2 uv_at(const work *w, int triangle_index, vec p)
{
    int of, face_id = w->triangles[triangle_index].face, best = triangle_index;
    double best_inside = -DBL_MAX, weights[3] = { 1, 0, 0 };
    /* Triangles of a face follow each other. */
    int first = triangle_index;
    while (first > 0 && w->triangles[first - 1].face == face_id)
        first--;
    for (int i = first; i < w->triangle_count && w->triangles[i].face == face_id; i++) {
        const triangle *t = &w->triangles[i];
        double at[3], total = 0, least = DBL_MAX;
        for (int k = 0; k < 3; k++) {
            vec a = v_sub(w->points[t->v[(k + 1) % 3]], p), b = v_sub(w->points[t->v[(k + 2) % 3]], p);
            at[k] = v_dot(v_cross(a, b), t->normal);
            total += at[k];
        }
        for (int k = 0; k < 3 && total > 0; k++)
            least = fmin(least, at[k] / total);
        if (total > 0 && least > best_inside) {
            best_inside = least;
            best = i;
            for (int k = 0; k < 3; k++)
                weights[k] = at[k] / total;
        }
    }
    const triangle *t = &w->triangles[best];
    const g3d_face *face = source_face(w, t, &of);
    const g3d_mesh *mesh = w->sides[of].mesh;
    g3d_vec2 uv = { 0, 0 };
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < face->count; i++) {
            const g3d_corner *corner = &mesh->corners[face->first + i];
            if (w->alias[w->sides[of].first_vertex + corner->vertex] == t->v[k]) {
                uv.x += corner->uv.x * (float)weights[k];
                uv.y += corner->uv.y * (float)weights[k];
                break;
            }
        }
    return uv;
}

static void add_face(const work *w, g3d_mesh *out, int *vertex, const int *points, int count, const group_info *info)
{
    int of;
    const g3d_face *like = source_face(w, &w->triangles[info->source], &of);
    int *ids = g3d_alloc((size_t)count, sizeof *ids);
    for (int i = 0; i < count; i++) {
        if (!vertex[points[i]]) {
            vec p = w->points[points[i]];
            vertex[points[i]] = g3d_mesh_vertex(out, g3d_v3((float)p.x, (float)p.y, (float)p.z)) + 1;
        }
        ids[i] = vertex[points[i]] - 1;
    }
    int face = g3d_mesh_face(out, ids, count, like);
    free(ids);
    if (face < 0)
        return;
    out->faces[face].selected = like->selected;
    out->faces[face].patch = info->patch;
    if (out->uv_method == G3D_UV_IMPORTED && w->sides[of].mesh->uv_method == G3D_UV_IMPORTED)
        for (int i = 0; i < out->faces[face].count; i++) {
            g3d_corner *corner = &out->corners[out->faces[face].first + i];
            corner->uv = uv_at(w, info->source, v_from(out->verts[corner->vertex]));
        }
}

/* Two outlines that share exactly one run of lines become one, if no point
   would be passed twice. */
static bool merge_outlines(const list *a, const list *b, list *out)
{
    int shared = 0, start = -1;
    for (int i = 0; i < a->count; i++) {
        int from = a->items[i], to = a->items[(i + 1) % a->count];
        for (int j = 0; j < b->count; j++)
            if (b->items[j] == to && b->items[(j + 1) % b->count] == from) {
                shared++;
                start = i;
            }
    }
    if (!shared)
        return false;
    int common = 0;
    for (int i = 0; i < a->count; i++)
        common += list_has(b, a->items[i]);
    if (shared != 1 || common != 2)
        return false;
    out->count = 0;
    for (int i = 0; i < a->count; i++)
        list_add(out, a->items[(start + 1 + i) % a->count]);
    int at = 0;
    while (b->items[at] != a->items[start])
        at++;
    for (int i = 1; i + 1 < b->count; i++)
        list_add(out, b->items[(at + i) % b->count]);
    return true;
}

/* Adds an area whose outline passes some points twice, as few plain faces. */
static void add_pinched(const work *w, const sheet *s, g3d_mesh *out, int *vertex, const int *outline, int count,
                        const group_info *info)
{
    list corners = { 0 };
    outline_triangles(s, outline, count, &corners);
    int pieces = corners.count / 3;
    list *parts = g3d_alloc((size_t)pieces, sizeof *parts), joined = { 0 };
    for (int i = 0; i < corners.count; i++)
        list_add(&parts[i / 3], corners.items[i]);
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < pieces; i++)
            for (int j = i + 1; j < pieces && parts[i].count; j++)
                if (parts[j].count && merge_outlines(&parts[i], &parts[j], &joined)) {
                    list swap = parts[i];
                    parts[i] = joined;
                    joined = swap;
                    parts[j].count = 0;
                    again = true;
                }
    }
    for (int i = 0; i < pieces; i++) {
        if (parts[i].count)
            add_face(w, out, vertex, parts[i].items, parts[i].count, info);
        free(parts[i].items);
    }
    free(joined.items);
    free(parts);
    free(corners.items);
}

static bool face_is_flat(const work *w, int first, int end)
{
    for (int i = first; i < end; i++)
        for (int k = 0; k < 3; k++)
            if (fabs(v_dot(v_sub(w->points[w->triangles[i].v[k]], w->points[w->triangles[first].v[0]]),
                           w->triangles[first].normal)) > 4 * w->tolerance || v_dot(w->triangles[i].normal, w->triangles[first].normal) < 0.999)
                return false;
    return true;
}

static bool rebuild(const work *w, shard *shards, int count, g3d_mesh *out)
{
    /* One group per original face, or per triangle if the face is not flat. */
    group_info *groups = g3d_alloc((size_t)w->triangle_count, sizeof *groups);
    int highest[2] = { 0, 0 };
    for (int k = 0; k < 2; k++)
        for (int f = 0; f < w->sides[k].mesh->face_count; f++)
            highest[k] = w->sides[k].mesh->faces[f].patch > highest[k] ? w->sides[k].mesh->faces[f].patch : highest[k];
    int *group_of = g3d_alloc((size_t)w->triangle_count, sizeof *group_of);
    for (int first = 0, end; first < w->triangle_count; first = end) {
        for (end = first; end < w->triangle_count && w->triangles[end].face == w->triangles[first].face; end++) {}
        bool flat = face_is_flat(w, first, end);
        for (int i = first; i < end; i++) {
            group_of[i] = flat ? first : i;
            groups[i].source = i;
            groups[i].flat = flat;
            int of;
            const g3d_face *face = source_face(w, &w->triangles[i], &of);
            groups[i].patch = !flat ? 0 : face->patch ? face->patch + (of ? highest[0] : 0) : highest[0] + highest[1] + first + 1;
        }
    }
    pair_map half = { 0 };
    for (int i = 0; i < count; i++)
        for (int k = 0; k < 3 && shards[i].keep; k++)
            pair_set(&half, shards[i].v[k], shards[i].v[(k + 1) % 3], i);
    /* Where the two meshes are flush and look the same, no line should stay. */
    for (int i = 0; i < count; i++)
        for (int k = 0; k < 3 && shards[i].keep && out->uv_method != G3D_UV_IMPORTED; k++) {
            const int *other = pair_get(&half, shards[i].v[(k + 1) % 3], shards[i].v[k]);
            if (!other)
                continue;
            const triangle *t = &w->triangles[shards[i].triangle], *u = &w->triangles[shards[*other].triangle];
            int of, of_other, g = group_of[shards[i].triangle], h = group_of[shards[*other].triangle];
            const g3d_face *f = source_face(w, t, &of), *e = source_face(w, u, &of_other);
            if (of == of_other || g == h || !groups[g].flat || !groups[h].flat || f->material != e->material ||
                f->strip != e->strip || memcmp(&f->along, &e->along, sizeof f->along) ||
                v_dot(t->normal, u->normal) < 0.5 || v_length(v_cross(t->normal, u->normal)) > 1e-5)
                continue;
            for (int j = 0; j < w->triangle_count; j++)
                if (group_of[j] == h)
                    group_of[j] = g;
        }
    for (int i = 0; i < count; i++)
        shards[i].group = group_of[shards[i].triangle];
    border *borders = g3d_alloc((size_t)count * 3, sizeof *borders);
    int border_count = 0;
    for (int i = 0; i < count; i++)
        for (int k = 0; k < 3 && shards[i].keep; k++) {
            int a = shards[i].v[k], b = shards[i].v[(k + 1) % 3];
            const int *other = pair_get(&half, b, a);
            if (other && shards[*other].group == shards[i].group)
                continue;
            border line = { a, b, shards[i].group };
            borders[border_count++] = line;
        }
    free(half.slots);
    border_count = straighten(w, borders, border_count);
    qsort(borders, (size_t)border_count, sizeof *borders, by_group);
    int *vertex = g3d_alloc((size_t)w->point_count, sizeof *vertex);
    bool ok = true;
    for (int first = 0, end; first < border_count && ok; first = end) {
        for (end = first; end < border_count && borders[end].group == borders[first].group; end++) {}
        const group_info *info = &groups[borders[first].group];
        step *steps = g3d_alloc((size_t)(end - first), sizeof *steps);
        for (int i = first; i < end; i++) {
            steps[i - first].from = borders[i].from;
            steps[i - first].to = borders[i].to;
        }
        sheet s = sheet_new(w, w->triangles[info->source].normal);
        list outlines = { 0 };
        ok = trace(&s, steps, end - first, &outlines);
        for (int i = 0; i < outlines.count && ok; i += outlines.items[i] + 1) {
            list outline = { outlines.items + i + 1, outlines.items[i], 0 };
            bool plain = true;
            for (int k = 0; k < outline.count && plain; k++)
                for (int j = 0; j < k && plain; j++)
                    plain = outline.items[j] != outline.items[k];
            if (plain)
                add_face(w, out, vertex, outline.items, outline.count, info);
            else
                add_pinched(w, &s, out, vertex, outline.items, outline.count, info);
        }
        free(outlines.items);
        free(steps);
    }
    free(vertex);
    free(borders);
    free(group_of);
    free(groups);
    return ok;
}

/* Combines two meshes that do not cross themselves. */
static bool combine(const g3d_mesh *a, const g3d_mesh *b, g3d_boolean_type type, g3d_mesh *out)
{
    work w = { 0 };
    g3d_bounds bounds = g3d_mesh_bounds(a), other = g3d_mesh_bounds(b);
    g3d_bounds_add(&bounds, other.min);
    g3d_bounds_add(&bounds, other.max);
    double reach = 0;
    for (int i = 0; i < 3; i++)
        reach = fmax(reach, fmax(fabs((double)g3d_axis(bounds.min, i)), fabs((double)g3d_axis(bounds.max, i))));
    w.tolerance = 2e-6 * reach; /* a little more than positions can be trusted */
    w.alias = g3d_alloc((size_t)(a->vert_count + b->vert_count), sizeof *w.alias);
    w.triangles = g3d_alloc((size_t)(g3d_mesh_triangles(a) + g3d_mesh_triangles(b)), sizeof *w.triangles);
    load_side(&w, 0, a, 0, 0, w.triangles);
    load_side(&w, 1, b, a->vert_count, a->face_count, w.triangles);
    for (int i = 0; i < w.triangle_count; i++)
        measure(&w, &w.triangles[i]);
    find_pairs(&w);
    find_points(&w);
    draw_cuts(&w);

    shard *shards = NULL;
    int count = 0, capacity = 0;
    list pieces = { 0 };
    bool ok = true;
    for (int i = 0; i < w.triangle_count && ok; i++) {
        pieces.count = 0;
        ok = split_triangle(&w, i, &pieces);
        G3D_RESERVE(shards, capacity, count + pieces.count / 3);
        for (int k = 0; k < pieces.count && ok; k += 3) {
            shard s = { { pieces.items[k], pieces.items[k + 1], pieces.items[k + 2] }, i, count, 0, false };
            shards[count++] = s;
        }
    }
    if (ok) {
        judge(&w, shards, count, type);
        ok = rebuild(&w, shards, count, out);
    }
    free(pieces.items);
    free(shards);
    for (int i = 0; i < w.edge_count; i++)
        free(w.edges[i].points.items);
    for (int i = 0; i < w.triangle_count; i++) {
        free(w.triangles[i].points.items);
        free(w.triangles[i].lines.slots);
    }
    free(w.triangles);
    free(w.edges);
    free(w.points);
    free(w.alias);
    free(w.pairs.items);
    free(w.walls.slots);
    return ok;
}

static int find_piece(int *parent, int i)
{
    while (parent[i] != i)
        i = parent[i] = parent[parent[i]];
    return i;
}

/* Separates the unconnected pieces of a mesh, which may overlap each other. A
   mesh with a hollow inside, which is a piece facing inwards, stays whole. */
static int split_pieces(const g3d_mesh *mesh, g3d_mesh **out)
{
    int *parent = g3d_alloc((size_t)mesh->vert_count, sizeof *parent), count = 0;
    int *piece = g3d_alloc((size_t)mesh->vert_count, sizeof *piece);
    for (int v = 0; v < mesh->vert_count; v++)
        parent[v] = v;
    for (int f = 0; f < mesh->face_count; f++)
        for (int i = 1; i < mesh->faces[f].count; i++)
            parent[find_piece(parent, mesh->corners[mesh->faces[f].first].vertex)] =
                find_piece(parent, mesh->corners[mesh->faces[f].first + i].vertex);
    for (int f = 0; f < mesh->face_count; f++) {
        int root = find_piece(parent, mesh->corners[mesh->faces[f].first].vertex);
        if (!piece[root])
            piece[root] = ++count;
    }
    g3d_mesh *pieces = g3d_alloc((size_t)count, sizeof *pieces);
    bool hollow = false;
    for (int i = 0; i < count; i++) {
        pieces[i] = g3d_mesh_clone(mesh);
        pieces[i].face_count = 0;
        for (int f = 0; f < mesh->face_count; f++)
            if (piece[find_piece(parent, mesh->corners[mesh->faces[f].first].vertex)] == i + 1)
                pieces[i].faces[pieces[i].face_count++] = mesh->faces[f];
        g3d_mesh_remove_unused(&pieces[i]);
        hollow = hollow || g3d_mesh_volume(&pieces[i]) < 0;
    }
    if (hollow) {
        for (int i = 0; i < count; i++)
            g3d_mesh_free(&pieces[i]);
        count = 1;
        pieces[0] = g3d_mesh_clone(mesh);
    }
    free(piece);
    free(parent);
    *out = pieces;
    return count;
}

static bool boxes_meet(const g3d_mesh *a, const g3d_mesh *b)
{
    g3d_bounds x = g3d_mesh_bounds(a), y = g3d_mesh_bounds(b);
    for (int i = 0; i < 3; i++) {
        float room = 1e-5f * (fabsf(g3d_axis(x.min, i)) + fabsf(g3d_axis(x.max, i)));
        if (g3d_axis(x.min, i) > g3d_axis(y.max, i) + room || g3d_axis(y.min, i) > g3d_axis(x.max, i) + room)
            return false;
    }
    return true;
}

static bool closed(const g3d_mesh *mesh)
{
    g3d_check check = g3d_mesh_check(mesh);
    return !check.open_edges && !check.bad_edges;
}

/* Replaces `a` by the combination. */
static bool apply(g3d_mesh *a, const g3d_mesh *b, g3d_boolean_type type)
{
    if (!a->face_count || !b->face_count || !boxes_meet(a, b)) {
        if (type == G3D_UNION)
            g3d_mesh_append(a, b);
        else if (type == G3D_INTERSECT)
            a->face_count = a->corner_count = a->vert_count = 0;
        return true;
    }
    g3d_mesh out = g3d_mesh_new();
    out.smooth_angle = a->smooth_angle;
    out.uv_method = a->uv_method;
    out.uv_scale = a->uv_scale;
    out.uv_axis = a->uv_axis;
    if (!combine(a, b, type, &out) || !closed(&out)) {
        g3d_mesh_free(&out);
        return g3d_fail("could not make a closed shape; the shapes may only touch along an edge or at a corner, or cross "
                        "at a very flat angle: move one by a millimetre or make it a little larger");
    }
    g3d_mesh_free(a);
    *a = out;
    return true;
}

static bool usable(const g3d_mesh *mesh, const char *which)
{
    if (g3d_mesh_has_cards(mesh))
        return g3d_fail("the %s has leaves or decals on it; cut the solid shape first, and add those afterwards", which);
    g3d_check check = g3d_mesh_check(mesh);
    if (check.open_edges || check.bad_edges)
        return g3d_fail("the %s is not a closed shape; 'inspect' lists what is wrong with it", which);
    return check.volume > 0 || g3d_fail("the %s is inside out; use 'flip'", which);
}

bool g3d_boolean(g3d_mesh *a, const g3d_mesh *b, g3d_boolean_type type)
{
    if (!usable(a, "object") || (b && !usable(b, "other shape")))
        return false;
    g3d_mesh *ours, *theirs = NULL, result = g3d_mesh_clone(a);
    int our_count, their_count = 0;
    bool ok = true;
    result.face_count = result.corner_count = result.vert_count = 0;
    for (int f = 0; f < a->face_count; f++)
        a->faces[f].selected = false;
    our_count = split_pieces(a, &ours);
    if (b) {
        their_count = split_pieces(b, &theirs);
        for (int i = 0; i < their_count; i++)
            for (int f = 0; f < theirs[i].face_count; f++)
                theirs[i].faces[f].selected = true;
    }
    if (type == G3D_UNION) {
        for (int i = 0; i < our_count + their_count && ok; i++)
            ok = apply(&result, i < our_count ? &ours[i] : &theirs[i - our_count], type);
    } else if (type == G3D_SUBTRACT) {
        for (int k = 0; k < their_count; k++)
            g3d_mesh_flip(&theirs[k]); /* the walls of a cut are the cutter seen from inside */
        for (int i = 0; i < our_count && ok; i++) {
            for (int k = 0; k < their_count && ok; k++)
                ok = apply(&ours[i], &theirs[k], type);
            g3d_mesh_append(&result, &ours[i]);
        }
    } else {
        for (int k = 1; k < their_count && ok; k++)
            ok = apply(&theirs[0], &theirs[k], G3D_UNION);
        for (int i = 0; i < our_count && ok; i++) {
            ok = apply(&ours[i], &theirs[0], type);
            g3d_mesh_append(&result, &ours[i]);
        }
    }
    if (ok && !result.face_count)
        ok = g3d_fail(type == G3D_SUBTRACT ? "nothing would be left; the cutter covers the whole object"
                                           : "nothing would be left; the shapes do not overlap");
    for (int i = 0; i < our_count; i++)
        g3d_mesh_free(&ours[i]);
    for (int i = 0; i < their_count; i++)
        g3d_mesh_free(&theirs[i]);
    free(ours);
    free(theirs);
    if (!ok) {
        g3d_mesh_free(&result);
        return false;
    }
    result.uv_valid = result.uv_method == G3D_UV_IMPORTED;
    g3d_mesh_free(a);
    *a = result;
    return true;
}
