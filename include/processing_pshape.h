#ifndef PROCESSING_PSHAPE_H
#define PROCESSING_PSHAPE_H

#include "processing_java_compatability.h"
#include "processing_math.h"
#include "processing_color.h"
#include "processing_style.h"
#include "processing_enum.h"
#include "processing_pimage.h"
#include "processing_pmaterial.h"

#include <vector>
#include <string_view>
#include <memory>

class PShapeImpl;

namespace gl {
   class batch_t;
   typedef std::shared_ptr<batch_t> batch_t_ptr;
}

struct command_t {
   enum class type_t {
      NOP,
      VERTEX,
      INDEX,
      CONTOUR,
      FILL,
      TINT,
      NOTINT,
      STROKE,
      AMBIENT,
      SPECULAR,
      EMISSIVE,
      SHININESS,
      NOFILL,
      NOSTROKE,
      NORMAL,
      NONORMAL,
      STROKE_WEIGHT,
   } type;
   float a,b,c,d,e;
   int f;
   PImage tex;
};

template <>
struct fmt::formatter<command_t::type_t> {
   // Format the MyClass object
   template <typename ParseContext>
   constexpr auto parse(ParseContext& ctx) {
      return ctx.begin();
   }

   template <typename FormatContext>
   auto format(const command_t::type_t& v, FormatContext& ctx) const {
      switch(v) {
      case command_t::type_t::NOP:
         return fmt::format_to(ctx.out(), "NOP");
      case command_t::type_t::VERTEX:
         return fmt::format_to(ctx.out(), "VERTEX");
      case command_t::type_t::INDEX:
         return fmt::format_to(ctx.out(), "INDEX");
      case command_t::type_t::CONTOUR:
         return fmt::format_to(ctx.out(), "CONTOUR");
      case command_t::type_t::FILL:
         return fmt::format_to(ctx.out(), "FILL");
      case command_t::type_t::TINT:
         return fmt::format_to(ctx.out(), "TINT");
      case command_t::type_t::NOTINT:
         return fmt::format_to(ctx.out(), "NOTINT");
      case command_t::type_t::STROKE:
         return fmt::format_to(ctx.out(), "STROKE");
      case command_t::type_t::AMBIENT:
         return fmt::format_to(ctx.out(), "AMBIENT");
      case command_t::type_t::SPECULAR:
         return fmt::format_to(ctx.out(), "SPECULAR");
      case command_t::type_t::EMISSIVE:
         return fmt::format_to(ctx.out(), "EMISSIVE");
      case command_t::type_t::SHININESS:
         return fmt::format_to(ctx.out(), "SHININESS");
      case command_t::type_t::NOFILL:
         return fmt::format_to(ctx.out(), "NOFILL");
      case command_t::type_t::NOSTROKE:
         return fmt::format_to(ctx.out(), "NOSTROKE");
      case command_t::type_t::NORMAL:
         return fmt::format_to(ctx.out(), "NORMAL");
      case command_t::type_t::NONORMAL:
         return fmt::format_to(ctx.out(), "NONORMAL");
      case command_t::type_t::STROKE_WEIGHT:
         return fmt::format_to(ctx.out(), "STROKE_WEIGHT");
      }
      abort();
      return fmt::format_to(ctx.out(), "ABORT");
   }
};
template <>

struct fmt::formatter<command_t> {
   // Format the MyClass object
   template <typename ParseContext>
   constexpr auto parse(ParseContext& ctx) {
      return ctx.begin();
   }

   template <typename FormatContext>
   auto format(const command_t& v, FormatContext& ctx) const {
      return fmt::format_to(ctx.out(), "{} {} {} {} {} {} {}", v.type, v.a, v.b, v.c, v.d, v.e, v.f);
   }
};


class PShape {
   friend PShapeImpl;
   std::shared_ptr<PShapeImpl> impl;
   PShape( std::shared_ptr<PShapeImpl> impl_ , bool );
   friend PShape mkShape();
 public:
   static void init();
   static void optimize();
   static void gc();
   static void close();

   float width=0, height=0;

   PShape();
   PShape(const PShape&);
   PShape(PShape&&);
   PShape& operator=(const PShape&);
   PShape& operator=(PShape&&) noexcept;

   bool operator==(const PShape &x) const {
      return impl == x.impl;
   };

   bool operator!=(const PShape &x) const {
      return !(x==*this);
   };

   struct vInfoExtra {
      color stroke;
      float weight;
   };

   const PMatrix& getShapeMatrix();

   void addChild( const PShape &shape );

   PShape getChild( int i );

   PShape getChild( std::string_view i );

   bool isGroup() const;

   void setID( std::string_view );

   bool usesGlobalStyle() const;

   void showNormals(bool x);

   void enableStyle();

   void disableStyle();

   void reserve(int cmds, int vertices);

   void copyStyle( const PShape &other );

   void clear();

   void rotate(float angle);

   void rotateZ(float angle);

   void rotateY(float angle);

   void rotateX(float angle);

   void rotate(float angle, PVector axis);

   void rotate(float x, float y, float z, float w);

   void translate(PVector t);

   void translate(float x, float y, float z=0);

   void scale(float x, float y,float z = 1);

   void scale(float x);

   void transform(const PMatrix &transform);

   void resetMatrix();

   void beginShape(int style_ = POLYGON);

   void beginContour();

   void endContour();

   void textureMode( int mode_ );

   void material(PMaterial &mat);

   void texture(const PImage &img);

   void circleTexture();

   void noTexture();

   void noNormal();

   void normal(PVector p);

   void normal(float x, float y, float z);

   void vertex(float x, float y, float z);

   void vertex(float x, float y);

   void vertex(PVector p);

   void vertex(float x, float y, float z, float u, float v);

   void vertex(float x, float y, float u, float v);

   void vertex(PVector p, PVector2 t);

   void index(unsigned short i);

   void index( std::vector<unsigned short> &&i );

   void bezierVertex(float x2, float y2, float x3, float y3, float x4, float y4);

   void bezierVertex(float x2, float y2, float x3, float y3, float x4, float y4, int detail);

   void bezierVertex(PVector v2, PVector v3, PVector v4);

   void bezierVertex(PVector v2, PVector v3, PVector v4, int detail);

   void bezierVertex(float x2, float y2, float z2, float x3, float y3, float z3, float x4, float y4, float z4);

   void bezierVertex(float x2, float y2, float z2, float x3, float y3, float z3, float x4, float y4, float z4, int detail);

   void bezierVertexQuadratic(PVector control, PVector anchor2);

   void curveTightness(float alpha);

   void curveVertex(PVector c);

   void curveVertex(PVector c, float tightness);

   void drawCurve();

   void curveVertex(float x, float y, float z);
   void curveVertex(float x, float y);

   void endShape(int type_ = OPEN);

   unsigned short getCurrentIndex();

   void ambient(float r,float g, float b);

   void ambient(float r,float g, float b, float a);

   void emissive(float r,float g, float b);

   void specular(float r,float g, float b, float a);

   void shininess(float r);

   void noAmbient();

   void fill(float r,float g,  float b, float a);

   void fill(float r,float g, float b);

   void fill(float r,float a);

   void fill(float r);

   void fill(class color color);

   void fill(class color color, float a);

   void stroke(float r,float g,  float b, float a);

   void stroke(float r,float g, float b);

   void stroke(float r,float a);

   void stroke(float r);

   void stroke(color c);

   void strokeWeight(float x);

   void noStroke();

   void noFill();

   bool isStroked(const flat_style_t &parent_style) const;

   bool isFilled(const flat_style_t &parent_style) const;

   void tint(float r,float g,  float b, float a);

   void tint(float r,float g, float b);

   void tint(float r,float a);

   void tint(float r);

   void tint(color c);

   void noTint();

   void strokeCap(int cap);

   void setStroke(bool c);

   void setStroke(color c);

   void setStrokeWeight(float w);

   void setTexture( PImage img );

   void setFill(bool z);

   void setFill(color c);

   void setTint(color c);

   void compile(const flat_style_t &global_style);

   bool isCompiled(const flat_style_t &global_style);

   bool shouldCompile() const;

   gl::batch_t_ptr getCompiledBatch(const flat_style_t &style);

   gl::batch_t_ptr getCompiledParentBatch(const flat_style_t &style);

   // Compile this shape (and its children, if it's a group) against the
   // default style, without drawing it. Used to pre-populate a group's
   // cached batch and its leaves' sub-batches so that subsequent direct
   // draws of the leaves can use the sub-batch path.
   void compile();

   bool hasSubBatches() const;

   int drawSubBatches( gl::framebuffer_t &fb, const PMatrix &parent_transform,
                       gl::scene_t scene, const gl::shader_t &shader,
                       bool uses_textures, bool uses_circles );

   int drawSubBatchesWith( gl::framebuffer_t &fb,
                           const std::vector<glm::mat4> &transforms,
                           const std::vector<gl::texture_t_ptr> &textures,
                           gl::scene_t scene, const gl::shader_t &shader,
                           bool uses_textures, bool uses_circles );

   int render_direct( gl::framebuffer_t &fb, gl::batch_t_ptr batch,
                      std::vector<glm::mat4> &&transforms,
                      std::vector<gl::texture_t_ptr> &&textures,
                      gl::scene_t scene, const gl::shader_t &shader,
                      bool uses_textures, bool uses_circles );

   style_t getStyle();

   gl::batch_t_ptr getBatch() ;

   void clearSubBatches();

   void flatten(gl::batch_t_ptr parent_batch, const flat_style_t &global_shape);

   void flatten_without_subbatches(
      gl::batch_t_ptr batch, const flat_style_t &style, const PMatrix &t,
      bool &uses_textures,
      bool &uses_circles);

   int getChildCount() const;

   int getVertexCount() const;

   PVector getVertex(int i) const;

   PShape copy() const;

   void accumulateTransformsAndTextures(const PMatrix &parent_transform, std::vector<glm::mat4> &transforms, std::vector<gl::texture_t_ptr> &textures, bool &uses_textures, bool &uses_circles);

   // Return the topmost shape in this shape's group (or this shape if it has
   // no parent). Used as a cache key for per-group accumulation.
   const void *getGroupRoot() const;

   // Accumulate transforms/textures starting from this shape's group root,
   // applying `parent_transform` at the root. Equivalent to walking up to the
   // root and calling accumulateTransformsAndTextures() there.
   void accumulateGroupTransformsAndTextures(const PMatrix &parent_transform,
                                             std::vector<glm::mat4> &transforms,
                                             std::vector<gl::texture_t_ptr> &textures,
                                             bool &uses_textures, bool &uses_circles);

   void setVertex(int i, PVector v);

   void setVertex(int i, float x, float y , float z = 0);

   PVector getVertex(int i, PVector &x) const;

   void attribPosition(std::string_view name, float x, float y, float z=0.0, float w=0.0);
};

void bezierDetail(int detail);

PVector fast_ellipse_point(const PVector &center, int index, float xradius, float yradius);
PShape drawUntexturedFilledEllipse(float x, float y, float width, float height, color color, const PMatrix &transform);

PShape loadShapeOBJ(std::string_view objPath);
PShape loadShape(std::string_view objPath);
PShape mkShape();

#endif
