#ifndef PROCESSING_ENUM_H
#define PROCESSING_ENUM_H

#ifdef _WINDOWS_
// windows.h has conflicting definitions
#undef DIFFERENCE
#undef OPAQUE
#define POINTS PROCESSING_POINTS
#define GROUP PROCESSING_GROUP
#endif


// All the enums in one place!
enum {
   CODED = -1,

   REPEAT,
   CLAMP,

   LANDSCAPE,
   PORTRAIT,

   TOP,
   LEFT,
   RIGHT,
   UP,
   DOWN,
   ENTER,

   P2D,
   P3D,

   RGB,
   HSB,

   THRESHOLD,
   GRAY,
   OPAQUE,
   INVERT,
   POSTERIZE,
   BLUR,
   ERODE,
   DILATE,

   ARGB,
   ALPHA,

   POINTS,
   POLYGON,
   OPEN_SKIP_FIRST_VERTEX_FOR_STROKE,
   LINES,
   GROUP,
   QUADS,
   QUAD,
   QUAD_STRIP,
   TRIANGLE_STRIP,
   TRIANGLE_STRIP_NOSTROKE,
   TRIANGLE_FAN,
   CONVEX_POLYGON,
   TRIANGLES,
   TRIANGLES_NOSTROKE,
   OPEN,
   CLOSE,
   CORNERS,
   CORNER,
   CENTER,
   RADIUS,
   ROUND,
   SQUARE,
   PROJECT,
   CHORD,
   PIE,
   DEFAULT,
   DIAMETER,
   NORMAL,
   IMAGE,
};


#endif


