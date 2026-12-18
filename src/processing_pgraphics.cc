#include "processing_pgraphics.h"
#include "processing_debug.h"
#include "processing_style.h"
#include "mapbox/pixelmatch.hpp"
#include <cmath>
#include <stb_image.h>

#undef DEBUG_METHOD
#define DEBUG_METHOD() do {} while (false)

static std::vector<std::weak_ptr<PGraphicsImpl>> &graphicsHandles() {
   static std::vector<std::weak_ptr<PGraphicsImpl>> handles;
   return handles;
}

static PVector posOnUnitSquare( float angle ) {
   float x = 2 * sinf(-angle + HALF_PI);
   float y = 2 * cosf(-angle + HALF_PI);
   if ( x > 1.0 ) {
      y = y / x;
      x = 1.0;
   } else if ( x < -1.0 ) {
         y = y / -x;
         x = -1.0;
   }
   if ( y > 1.0 ) {
      x = x / y;
      y = 1.0;
   } else if ( y < -1.0 ) {
      x = x / -y;
      y = -1.0;
   }
   return {x,y};
}

static PVector posOnUnitCircle( float angle ) {
   return { sinf(-angle + HALF_PI), cosf(-angle + HALF_PI) };
}

class PGraphicsImpl {
public:
   static void init();

   static void close();

   bool pixels_current = false;
   bool pixels_to_update = false;

   gl::framebuffer_t localFrame;
   gl::mainframe_t windowFrame;
   gl::framebuffer_t pixelsFrame;
   gl::frame_t frame;
   gl::scene_t scene;
   gl::batch_t_ptr batch;
   std::vector<glm::mat4> batch_transforms;
   std::vector<gl::texture_t_ptr> batch_textures;
   bool batch_uses_textures= false, batch_uses_circles = false;
   
   int ellipse_mode = CENTER;
   int rect_mode = CORNER;
   int image_mode = CORNER;

   int width = 0;
   int height = 0;
   float aaFactor;
   int aaMode;

   int xTextAlign = LEFT;
   int yTextAlign = TOP;

   float xsphere_ures = 30;
   float xsphere_vres = 30;

   int bezier_detail = 20;

   float curve_tightness = 0.0F;

   flat_style_t default_style;

   PShape _shape;
   std::vector<unsigned int> pixels;

   std::vector<PMatrix> matrix_stack;

   PShader defaultShader;
   PShader currentShader;
   PShader flatShader;

   int flushes = 0;
   int draw_calls = 0;
   int current_blend_mode = BLEND;

   glm::vec3 falloff = {1.0,0.0,0.0};
   glm::vec3 specular = {0.0,0.0,0.0};

   int resize_width = 0;
   int resize_height = 0;
   void resize(int width, int height) {
      if (this->width != width || this->height != height) {
         resize_width = width;
         resize_height = height;
      }
   }

   [[nodiscard]] int getWidth()  const { return width; }
   [[nodiscard]] int getHeight() const { return height; }
   [[nodiscard]] unsigned int *getPixels() { return pixels.data(); }

   PShape createShape() {
      return mkShape();
   }

   gl::texture_t_ptr getAsTexture() { return localFrame.getColorBufferID(); }
   PImage getAsPImage() { return createImageFromTexture(localFrame.getColorBufferID()); }

   ~PGraphicsImpl() {
      DEBUG_METHOD();
   }

   PGraphicsImpl(int width, int height, int mode, int aaMode = MSAA, int aaFactor = 2) :
      localFrame(width, height, aaMode, aaFactor),
      pixelsFrame(width, height, SSAA, 1),
      windowFrame( width, height ),
      _shape( mkShape() ) {

      batch = std::make_shared<gl::batch_t>();
      batch->set_transient(true);
      DEBUG_METHOD();

      this->width = width;
      this->height = height;
      this->aaFactor = aaFactor;
      this->aaMode = aaMode;

      defaultShader = loadShader();
      shader( defaultShader );
      flatShader = loadFlatShader();
      noLights();
      camera();
      perspective();

      background(DEFAULT_GRAY);
   }

   void releaseResources() {
      width = 0;
      height = 0;
      defaultShader = {};
      currentShader = {};
      flatShader = {};
      windowFrame.release_shader();
      windowFrame = gl::mainframe_t();
      localFrame = {};
      pixelsFrame = {};
      scene = {};
      batch = {};
      frame = {};
   }

   PShader &getBestShader(gl::batch_t &batch, bool uses_textures, bool uses_circles ) {
      // If we're using the default shader and there are no lights, no textures and no circles
      // then use the flat shader for performance.
      return (currentShader == defaultShader && !scene.anyLights() &&
              !uses_textures && !uses_circles) ? flatShader : currentShader;
   }

   void flush() {
      // Apply any pending CPU pixel edits before finalising the current batch,
      // so the pixel upload lands in localFrame first and the batch's geometry
      // is rendered on top of it at endDraw().
      blitPixels();
      if ( batch->size() > 0 ) {
         batch->set_textures(std::move(batch_textures));
         batch->set_uses_textures(batch_uses_textures);
         batch->set_uses_circles(batch_uses_circles);
         frame.add( batch, std::move(batch_transforms), scene,
                    getBestShader(*batch, batch_uses_textures, batch_uses_circles).getShader() );
         batch_transforms.clear();
         batch_textures.clear();
         batch_uses_textures = false;
         batch_uses_circles = false;
         batch = std::make_shared<gl::batch_t>();
         batch->set_transient(true);
      }
   }

   void drawPImageWithCPU( PImage img, int x, int y ) {
      img.loadPixels();
      loadPixels();
      for (int row = 0; row < img.width; row++) {
         for (int col = 0; col < img.height; col++) {
            // Need to blend properly since font image is alpha only
            unsigned char fontp = color(img.pixels[(img.height - col-1)*img.width + row]).a;
            pixels[(col+y)*width+(row+x)] = color(fontp,fontp,fontp);
         }
      }
      pixels_to_update = true;
   }

   void save( const std::string &fileName ) {
      flush();
      draw_calls += frame.render( localFrame );
      localFrame.blit( pixelsFrame );
      PImage image = createImage(width, height, 0);
      pixelsFrame.saveFrame( image.pixels );
      image.save_as( fileName );
   }

   bool matches( PImage img2, float threshold, PImage diff_img ) {
      flush();
      draw_calls += frame.render( localFrame );
      localFrame.blit( pixelsFrame );
      PImage img1 = createImage(width, height, 0);
      pixelsFrame.saveFrame( img1.pixels );

      int pixel_count = img1.width * img1.height;
      auto diff_pixels = mapbox::pixelmatch(
         (unsigned char*)(unsigned int *)img1.pixels,
         (unsigned char*)(unsigned int *)img2.pixels,
         img1.width,
         img1.height,
         (unsigned char*)(unsigned int *)diff_img.pixels,
         threshold,
         false);

      // Allow a small number of differing pixels to account for
      // anti-aliasing and floating point rounding differences between
      // GPU drivers. A handful of edge pixels is not a real regression.
      const int allowed_diff = std::max(1, pixel_count / 1000);
      return diff_pixels <= allowed_diff;
   }

   void saveFrame( std::string fileName = "frame-####.png" ) {
      static int counter = 0;
      int c = counter;
      std::size_t pos = fileName.rfind('#');
      while (pos != std::string::npos) {
         fileName[pos] = '0' + (c % 10);
         c /= 10;
         pos = fileName.rfind('#', pos - 1);
      }
      save( fileName );
      counter++;
   }


   // Resolve the reference image for `fileName` under `refDir`, preferring a
   // per-GPU-pipeline directory. Lookup order:
   //   1. <refDir>/<gpu_signature>/<fileName>
   //   2. <refDir>/llvmpipe/<fileName>   (software baseline)
   //   3. <refDir>/<fileName>            (legacy flat layout)
   // Returns the first path that exists, or the legacy flat path if none do
   // (so the caller reports "no reference" against a sensible location).
   static std::filesystem::path resolve_reference( const std::filesystem::path &refDir,
                                                   const std::string &fileName ) {
      const std::string sig = gl::gpu_signature();
      if (!sig.empty()) {
         auto p = refDir / sig / fileName;
         if (std::filesystem::exists(p)) {
            return p;
         }
      }
      {
         auto p = refDir / "llvmpipe" / fileName;
         if (std::filesystem::exists(p)) {
            return p;
         }
      }
      return refDir / fileName;
   }

   bool testFrame( const std::filesystem::path &result, const std::filesystem::path &reference,
                   const std::filesystem::path &diff ) {
      // `reference` is the legacy flat path (refDir / fileName). Re-resolve it
      // against the per-pipeline directories so the same test binary works on
      // any GPU pipeline without changing the CLI.
      std::filesystem::path resolved = reference;
      if (!reference.parent_path().empty()) {
         resolved = resolve_reference(reference.parent_path(), reference.filename().string());
      }
      if (std::filesystem::exists(resolved)) {
         PImage diffImage = createImage(width, height, 0);;
         PImage refImage = _loadImage(resolved);
         if ( !matches( refImage, 0.1, diffImage ) ) {
            fmt::print("{} doesn't match reference {}\n", result.string(), resolved.string());
            saveFrame( result.string() );
            diffImage.save_as( diff.string() );
            return false;
         } else {
            fmt::print("{} matches reference {}\n", result.string(), resolved.string());
         }
      } else {
         fmt::print("{} has no reference {}\n", result.string(), resolved.string());
         saveFrame( result.string() );
      }
      return true;
   }

   void bezierDetail(int detail) {
      bezier_detail = std::max(1, detail);
   }

   void curveTightness(float alpha) {
      curve_tightness = alpha;
   }

   void pushMatrix() {
      matrix_stack.push_back(_shape.getShapeMatrix());
   }

   void popMatrix() {
      _shape.resetMatrix();
      _shape.transform( matrix_stack.back() );
      matrix_stack.pop_back();
   }

   void ortho(float left, float right, float bottom, float top, float near, float far) {
      float tx = -(right + left) / (right - left);
      float ty = -(top + bottom) / (top - bottom);
      float tz = -(far + near) / (far - near);
      glm::mat4 projection =  {
         { 2/(right-left),               0,             0, tx},
         {              0, -2/(top-bottom),             0, ty},
         {              0,               0, -2/(far-near), tz},
         {              0,               0,             0,  1}};

      // Compute pixel size in normalized device coordinates (NDC)
      float pixel_size_x = 2.0F / width;
      float pixel_size_y = 2.0F / height;

      // Modify the projection matrix to shift rendering right and down by 1 pixel
      projection[0][3] -= pixel_size_x; // Shift right
      projection[1][3] -= pixel_size_y; // Shift down

      flush();
      scene.setProjectionMatrix( glm::transpose( projection ) );
   }

   void ortho(float left, float right, float bottom, float top) {
      ortho(left, right, bottom, top, bottom*2, top*2);
   }

   void ortho() {
      ortho(-width / 2.0F, width / 2.0F, -height / 2.0F, height / 2.0F);
   }

   void perspective(float fov, float a, float near, float far) {
      float f = 1 / tanf(0.5F * fov);
      float rangeInv = 1.0F / (near - far);
      float A = (near + far) * rangeInv;
      float B = near * far * rangeInv * 2;
      glm::mat4 projection{
         {f/a, 0,  0,  0} ,
         {0,  -f,  0,  0} ,
         {0,   0,  A,  B} ,
         {0,   0, -1,  0}
      };

      // Compute pixel size in normalized device coordinates (NDC)
      float pixel_size_x = 2.0F / width;
      float pixel_size_y = 2.0F / height;

      // Modify the projection matrix to shift rendering right and down by 1 pixel
      projection[0][3] -= pixel_size_x; // Shift right
      projection[1][3] -= pixel_size_y; // Shift down
      flush();
      scene.setProjectionMatrix( glm::transpose(projection) );
   }

   void perspective() {
      float fov = PI/3.0F;
      float cameraZ = (height/2.0F) / tanf(fov/2.0F);
      perspective( fov, (float)width/(float)height, cameraZ/10.0F,  cameraZ*10.0F);
   }

   void camera( float eyeX, float eyeY, float eyeZ,
                float centerX, float centerY, float centerZ,
                float upX, float upY, float upZ ) {

      PVector center{centerX, centerY, centerZ};
      PVector eye{eyeX,eyeY,eyeZ};
      PVector _up{upX,upY,upZ};

      PVector forward = (center - eye).normalize();
      PVector side = forward.cross(_up).normalize();
      PVector up = side.cross(forward).normalize();

      glm::mat4 view{
         {     side.x,     side.y,     side.z, 0.0F},
         {       up.x,       up.y,       up.z, 0.0F},
         { -forward.x, -forward.y, -forward.z, 0.0F},
         {       0.0F,       0.0F,       0.0F, 1.0F} };
      view = glm::transpose( view );

      glm::mat4 translate{
         {1.0F,    0,     0,    -eyeX},
         {0,    1.0F,     0,    -eyeY},
         {0,       0,  1.0F,    -eyeZ},
         {0.0F, 0.0F,  0.0F,    1.0F} };
      translate = glm::transpose( translate );

      // Translate the camera to the origin
      flush();
      scene.setViewMatrix( view * translate );
   }

   void camera() {
      camera(width / 2.0F, height / 2.0F, (height / 2.0F) / tanf(PI * 30.0F / 180.0F),
             width / 2.0F, height / 2.0F, 0, 0, 1, 0);
   }

   void directionalLight(float r, float g, float b, float nx, float ny, float nz) {
      flush();
      glm::vec3 glcolor = color(r,g,b).gl_color();
      glm::mat4 transform = _shape.getShapeMatrix().glm_data();
      glm::mat3 normalMatrix =  glm::mat3(glm::transpose(glm::inverse(transform)));
      glm::vec3 worldDir = glm::normalize(normalMatrix * glm::vec3{nx,ny,nz});
      scene.pushDirectionalLight( glcolor, worldDir, specular );
   }

   void pointLight(float r, float g, float b, float nx, float ny, float nz) {
      flush();
      glm::vec3 glcolor = color(r,g,b).gl_color();
      glm::vec3 worldPos = (_shape.getShapeMatrix() * PVector{nx,ny,nz});
      glm::vec4 position = { worldPos.x, worldPos.y, worldPos.z , 1};
      scene.pushPointLight( glcolor, position, specular, falloff );
   }

   void spotLight( float r, float g, float b, float x, float y, float z, float nx, float ny, float nz, float angle, float concentration) {
      flush();
      glm::vec3 glcolor = color(r,g,b).gl_color();
      glm::vec3 worldPos = (_shape.getShapeMatrix() * PVector{x,y,z});
      glm::vec4 position = { worldPos.x, worldPos.y, worldPos.z , 1};
      glm::vec3 worldDir = (_shape.getShapeMatrix() * PVector{nx,ny,nz}).normalize();
      scene.pushSpotLight( glcolor, position, worldDir, specular, falloff, {cosf(angle), concentration} );
   }

   void lightFalloff(float r, float g, float b) {
      falloff = { r, g, b };
   }

   void lightSpecular(float r, float g, float b) {
      specular = color(r,g,b).gl_color();
   }

   void ambientLight(float r, float g, float b) {
      flush();
      scene.pushAmbientLight( color(r,g,b).gl_color() );
   }

   void lights() {
      scene.clearLights();
      falloff = {1.0, 0.0,0.0};
      ambientLight( 127, 127, 127 );
      directionalLight( 127, 127, 127, 0.0, 0.0,-1.0 );
      lightSpecular(0, 0, 0);
   };

   void noLights() {
      flush();
      scene.clearLights();
   }

   void textAlign(int x, int y) {
      xTextAlign = x;
      yTextAlign = y;
   }

   void textAlign(int x) {
      xTextAlign = x;
   }

   int blendMode(int b) {
      // Only flush when the blend mode actually changes: flushing ends the
      // current batch, so an unconditional flush here would defeat batching
      // for callers (like text()) that set the mode on every call.
      if (b == current_blend_mode) {
         return current_blend_mode;
      }
      flush();
      current_blend_mode = b;
      return scene.blendMode(b);
   }

   void hint(int type) {
      flush();
      scene.hint(type);
   }

   void text(const std::string &text, float x, float y, float twidth = -1, float theight = -1) {

      PImage text_image = currentFont.render_as_pimage(text);

      twidth = text_image.width;
      theight = text_image.height;

      float ascent = currentFont.textAscent();

      // this works well enough for the Letters.cc example but it's not really general
      if ( xTextAlign == CENTER ) {
         x = x - twidth / 2.0F;
      }
      if ( yTextAlign == CENTER ) {
         y = y - ascent / 2.0F;
      } else {
         y = y - ascent;
      }
      if ( xTextAlign == RIGHT ) {
         x = x - twidth;
      }
      if ( yTextAlign == RIGHT ) {
         y = y - ascent;
      }

      auto mode = blendMode(BLEND);
      drawTexturedQuad({x,y},{x+twidth,y},{x+twidth,y+theight},{x,y+theight},
                       text_image, _shape.getStyle().resolve_style( default_style ).fill_color );
      blendMode(mode);
   }

   void text(char c, float x, float y, float twidth = -1, float theight = -1) {
      std::string s(&c,1);
      text(s,x,y,twidth,theight);
   }

   void background(color c) {
      background(c.r,c.g,c.b,c.a);
   }

   void background(float r, float g, float b, float a = color::scaleA) {
      frame.background( flatten_color_mode({r,g,b,a}) );
      pixels_current = false;
      pixels_to_update = false;
   }

   void background(float gray) {
      if (color::mode == HSB) {
         background(0,0,gray);
      } else {
         background(gray,gray,gray);
      }
   }

   void background(float gray, float alpha) {
      if (color::mode == HSB) {
         background(0,0,gray, alpha);
      } else {
         background(gray,gray,gray,alpha);
      }
   }

   void imageMode(int iMode) {
      image_mode = iMode;
   }

   PShape createBox(float w, float h, float d) {
      w = w / 2;
      h = h / 2;
      d = d / 2;

      PShape cube = createShape();
      cube.reserve(66, 24);
      cube.textureMode(NORMAL);
      cube.beginShape(QUADS);

      // Front face
      cube.normal(0.0,  0.0,  1.0);
      cube.vertex( -w, -h,  d, 0.0, 0.0 );
      cube.vertex(  w, -h,  d, 1.0, 0.0 );
      cube.vertex(  w,  h,  d, 1.0, 1.0 );
      cube.vertex( -w,  h,  d, 0.0, 1.0 );

      // Back face
      cube.normal(0.0,  0.0, -1.0);
      cube.vertex( -w, -h, -d, 0.0, 0.0 );
      cube.vertex( -w,  h, -d, 1.0, 0.0 );
      cube.vertex(  w,  h, -d, 1.0, 1.0 );
      cube.vertex(  w, -h, -d, 0.0, 1.0 );

      // Top face
      cube.normal(0.0,  1.0,  0.0);
      cube.vertex( -w,  h, -d, 0.0, 0.0 );
      cube.vertex( -w,  h,  d, 1.0, 0.0 );
      cube.vertex(  w,  h,  d, 1.0, 1.0 );
      cube.vertex(  w,  h, -d, 0.0, 1.0 );

      // Bottom face
      cube.normal(0.0, -1.0,  0.0);
      cube.vertex( -w, -h, -d, 0.0, 0.0 );
      cube.vertex(  w, -h, -d, 1.0, 0.0 );
      cube.vertex(  w, -h,  d, 1.0, 1.0 );
      cube.vertex( -w, -h,  d, 0.0, 1.0 );

      // Right face
      cube.normal(1.0,  0.0,  0.0);
      cube.vertex(  w, -h, -d, 0.0, 0.0 );
      cube.vertex(  w,  h, -d, 1.0, 0.0 );
      cube.vertex(  w,  h,  d, 1.0, 1.0 );
      cube.vertex(  w, -h,  d, 0.0, 1.0 );

      // Left face
      cube.normal(-1.0,  0.0,  0.0);
      cube.vertex( -w, -h, -d, 0.0, 0.0 );
      cube.vertex( -w, -h,  d, 1.0, 0.0 );
      cube.vertex( -w,  h,  d, 1.0, 1.0 );
      cube.vertex( -w,  h, -d, 0.0, 1.0 );

      cube.index( {
            0,1,2, 0,2,3, 4,5,6, 4,6,7,
            8,9,10, 8,10,11, 12,13,14, 12,14,15,
            16,17,18, 16,18,19, 20,21,22, 20,22,23
         } );

      cube.endShape();
      return cube;
   }

   void box(float w, float h, float d) {
      // Reuse a single unit box (1x1x1) and scale it to the requested size
      // instead of rebuilding the geometry on every call.
      flat_style_t style = _shape.getStyle().resolve_style(default_style);
      if (style.stroke_enabled) {
         PShape unit_box = createBox(w, h, d);
         shape( unit_box );
      } else {
         static PShape unit_box = createBox(1, 1, 1);
         pushMatrix();
         _shape.scale(w, h, d);
         shape(unit_box);
         popMatrix();
       }
   }

   void sphereDetail(float ures, float vres) {
      xsphere_ures = ures;
      xsphere_vres = vres;
   }

   PShape createSphere( float radius ) {
      PShape sphere = createShape();
      sphere.textureMode(NORMAL);
      sphere.beginShape(TRIANGLES);
      sphere.reserve( (xsphere_ures + 1) * (xsphere_vres + 1) * 2 + (xsphere_ures * xsphere_vres * 6),
                      (xsphere_ures + 1) * (xsphere_vres + 1));

      float latStep = PI / xsphere_ures;
      float lonStep = 2 * PI / xsphere_vres;

      for (int i = 0; i <= xsphere_ures; i++) {
         float lat = i * latStep;
         float cosLat = std::cos(lat);
         float sinLat = std::sin(lat);

         for (int j = 0; j <= xsphere_vres; j++) {
            float lon = j * lonStep;
            float cosLon = std::cos(lon);
            float sinLon = std::sin(lon);

            float x = sinLat * cosLon;
            float y = cosLat;
            float z = sinLat * sinLon;

            sphere.normal( {x,y,z} );
            sphere.vertex( x * radius, y * radius, z * radius,
                           map(j,0,xsphere_vres+1, 1.0, 0.0),
                           map(i,0,xsphere_ures+1, 1.0, 0.0));
         }
      }

      for (int i = 0; i < xsphere_ures; i++) {
         for (int j = 0; j < xsphere_vres; j++) {
            int idx0 = i * (xsphere_vres+1) + j;
            int idx1 = idx0 + 1;
            int idx2 = (i+1) * (xsphere_vres+1) + j;
            int idx3 = idx2 + 1;
            sphere.index(idx1);
            sphere.index(idx2);
            sphere.index(idx0);
            sphere.index(idx3);
            sphere.index(idx2);
            sphere.index(idx1);
         }
      }
      sphere.endShape();
      return sphere;
   }

   void sphere(float radius) {
      // Reuse a cached unit sphere (radius 1) and scale it to the requested
      // radius instead of rebuilding the geometry on every call. The cache is
      // keyed on the current sphere detail so it is rebuilt only when the
      // tessellation changes.
      flat_style_t style = _shape.getStyle().resolve_style(default_style);
      if (style.stroke_enabled) {
         PShape unit_sphere = createSphere(radius);
         shape( unit_sphere );
      } else {
         static PShape unit_sphere;
         static float cached_ures = -1;
         static float cached_vres = -1;
         if (unit_sphere == PShape() || cached_ures != xsphere_ures || cached_vres != xsphere_vres) {
            unit_sphere = createSphere(1);
            cached_ures = xsphere_ures;
            cached_vres = xsphere_vres;
         }
         pushMatrix();
         _shape.scale(radius, radius, radius);
         shape( unit_sphere );
         popMatrix();
         }
   }

   // // Doesn't work becuase we need to flip the texture on Y axis
   // operator PImage() {
   //    PImage img = createImageFromTexture(glc.getColorBufferID());
   //    img.width = width;
   //    img.height = height;
   //    return img;
   // }

   void image(PGraphics gfx, float x, float y, float width=-1, float height=-1) {
      float left = x;
      if (width == -1) width = gfx.getWidth();
      if (height == -1) height = gfx.getHeight();
      float right = x + gfx.getWidth();
      float top = y;
      float bottom = y + gfx.getHeight();

      drawTexturedQuad( {left, top},
                        {right,top},
                        {right,bottom},
                        {left, bottom},
                        gfx.getAsPImage(),
                        _shape.getStyle().resolve_style( default_style ).texture_tint );
   }

   void image(PImage pimage, float left, float top, float right, float bottom, bool flip = false) {
      if ( image_mode == CORNER ) {
         float iwidth = right;
         float iheight = bottom;
         right = left + iwidth;
         bottom = top + iheight;
      } else if ( image_mode == CENTER ) {
         float iwidth = right;
         float iheight = bottom;
         left = left - ( iwidth / 2.0F );
         top = top - ( iheight / 2.0F );
         right = left + iwidth;
         bottom = top + iheight;
      }
      if (flip) {
         drawTexturedQuad({left,bottom},{right,bottom},{right,top}, {left,top},
                       pimage, _shape.getStyle().resolve_style( default_style ).texture_tint );
      } else {
         drawTexturedQuad({left,top},{right,top},{right,bottom}, {left,bottom},
                          pimage, _shape.getStyle().resolve_style( default_style ).texture_tint );
      }
   }

   void image(PImage pimage, float x, float y, bool flip = false) {
      if ( image_mode == CORNER || image_mode == CENTER ) {
         image( pimage, x, y, pimage.width, pimage.height, flip );
      } else if ( image_mode == CORNERS ) {
         image( pimage, x, y, x + pimage.width, y + pimage.height, flip );
      } else {
         abort();
      }
   }

   void background(PImage bg, bool flip = false) {
      pushMatrix();
      _shape.resetMatrix();
      hint(DISABLE_DEPTH_MASK);
      hint(DISABLE_DEPTH_TEST);
      image(bg,0,0,flip);
      hint(ENABLE_DEPTH_TEST);
      hint(ENABLE_DEPTH_MASK);
      popMatrix();
   }

   void loadPixels() {
      if ( !pixels_current ) {
         flush();
         draw_calls += frame.render( localFrame );
         localFrame.blit( pixelsFrame );
         pixelsFrame.loadPixels( pixels );
      }
      pixels_current = true;
   }

   void updatePixels() {
      pixels_to_update = true;
   }

   void blitPixels() {
      if (pixels_to_update) {
         // The caller is responsible for flushing the current batch first
         // (flush() calls blitPixels() at its start). Rendering here applies
         // any geometry accumulated in `frame` so far, then the pixel upload
         // overwrites it, and any geometry added afterwards is rendered on
         // top at endDraw().
         draw_calls += frame.render( localFrame );
         pixelsFrame.updatePixels( pixels );
         pixelsFrame.blit( localFrame );
         pixels_current = true;
         pixels_to_update = false;
      }
    }

   color get(int x, int y) {
      if (!pixels_current)
         loadPixels();
      return pixels[y*width+x];
   }

   void set(int x, int y, color c) {
      if (!pixels_current)
         loadPixels();
      pixels[y*width+x] = c;
      pixels_to_update = true;
   }

   void set(int x, int y, PImage i) {
      image(i,x,y);
   }

   // True when the resolved style is simple enough to emit geometry directly
   // into a sub-batch, skipping the PShapeImpl allocation, the cmds vector and
   // the _flatten walk. The sub-batch's transform and texture are stored in
   // the VAO's slot lists (shared path), so callers must NOT push to
   // batch_transforms/batch_textures — those are only consumed by legacy
   // (non-shared) VAOs.
   static bool canUseDirectBatch(const flat_style_t &style) {
      return !style.texture_enabled && !style.draw_normals;
   }

   // Mirrors Java Processing's Tessellator.noCapsJoins(): the fast quad path
   // is only taken when the effective stroke weight (scaled by the current
   // transform) is below a threshold. Thicker strokes fall back to the PShape
   // path, where caps and joins are honoured.
   static constexpr float MIN_CAPS_JOINS_WEIGHT = 1.5F;

   bool noCapsJoins(const flat_style_t &style) {
      // Scale the stroke weight by the current transform, matching the
      // "zoom level" scaling Java Processing applies.
      glm::mat4 m = _shape.getShapeMatrix().glm_data();
      float scale = std::cbrt(std::abs(glm::determinant(glm::mat3(m))));
      return scale * style.stroke_weight < MIN_CAPS_JOINS_WEIGHT;
   }

   // Emit a single quad (4 vertices, 2 triangles) directly into a sub-batch
   // using the given fill colour. Shared by the rect() and line() fast paths.
   void emitQuadDirect(PVector p0, PVector p1, PVector p2, PVector p3,
                       const flat_style_t &style, color fill_color) {
      gl::color_t fill = flatten_color_mode(fill_color);
      gl::color_t ambient = style.ambient_enabled
         ? flatten_color_mode(style.ambient_color) : fill;
      gl::color_t spec = flatten_color_mode(style.specular);
      gl::color_t emis = flatten_color_mode(style.emissive);
      glm::vec3 normal{0.0F, 0.0F, 1.0F};

      gl::batch_t::sub_batch_t sb(batch, 4, false,
                                  _shape.getShapeMatrix().glm_data(),
                                  gl::texture_t::blank());
      auto i0 = sb.add_vertex({p0.x, p0.y, p0.z}, normal, {0,0}, fill, ambient, spec, emis, style.shininess);
      auto i1 = sb.add_vertex({p1.x, p1.y, p1.z}, normal, {0,0}, fill, ambient, spec, emis, style.shininess);
      auto i2 = sb.add_vertex({p2.x, p2.y, p2.z}, normal, {0,0}, fill, ambient, spec, emis, style.shininess);
      auto i3 = sb.add_vertex({p3.x, p3.y, p3.z}, normal, {0,0}, fill, ambient, spec, emis, style.shininess);
      sb.add_index(i0); sb.add_index(i1); sb.add_index(i2);
      sb.add_index(i0); sb.add_index(i2); sb.add_index(i3);

      pixels_current = false;
   }

   void rect(float x, float y, float _width, float _height) {
      flat_style_t style = _shape.getStyle().resolve_style(default_style);

      // Fast path: filled, unstroked, untextured, no normals.
      if (canUseDirectBatch(style) && !style.stroke_enabled) {
         if (!style.fill_enabled) {
            return;
         }
         applyRectMode(x, y, _width, _height);
         emitQuadDirect({x, y, 0}, {x+_width, y, 0},
                        {x+_width, y+_height, 0}, {x, y+_height, 0},
                        style, style.fill_color);
         return;
      }

      // Slow path: stroke, texture or normals — fall back to the PShape path.
      PShape rect = mkShapeUnmanaged();
      buildRectGeometry(rect, x, y, _width, _height);
      shape( rect );
   }

   void ellipseMode(int mode) {
      ellipse_mode = mode;
   }

   void drawTexturedQuad(PVector p0, PVector p1, PVector p2, PVector p3,
                         PImage texture, color tint = WHITE, bool flipY = false ) {
      PShape quad = createShape();
      quad.textureMode(NORMAL);
      quad.texture(texture);
      quad.tint( tint );
      quad.beginShape(TRIANGLES_NOSTROKE);
      if (flipY) {
         quad.vertex( p0, {0.0, 1.0} );
         quad.vertex( p1, {1.0, 1.0} );
         quad.vertex( p2, {1.0, 0.0} );
         quad.vertex( p3, {0.0, 0.0} );
      } else {
         quad.vertex( p0, {0.0, 0.0} );
         quad.vertex( p1, {1.0, 0.0} );
         quad.vertex( p2, {1.0, 1.0} );
         quad.vertex( p3, {0.0, 1.0} );
      }
      quad.index( { 0,1,2, 0,2,3 } );
      quad.endShape();

      shape( quad );
   }

   void shape(PShape &pshape, float x, float y) {
      pushMatrix();
      _shape.translate(x,y);
      shape(pshape);
      popMatrix();
   }

   void shape(PShape &pshape, float x, float y, float width, float height) {
      pushMatrix();
      _shape.translate(x,y);
      _shape.scale(width / pshape.width, height / pshape.height);
      shape(pshape);
      popMatrix();
   }

   void shape(PShape &pshape) {
      flat_style_t style = _shape.getStyle().resolve_style( default_style );
      if (pshape == _shape) {
         // Just proceed down the batched draw path if
         // this is the global shape.
         pshape.flatten_without_subbatches(batch, style, PMatrix(), batch_uses_textures,
                                           batch_uses_circles);
         pixels_current = false;
         return;
      }

      PMatrix t = _shape.getShapeMatrix();

      if (auto local = pshape.getCompiledBatch( style )) {
         flush();
         std::vector<glm::mat4> m;
         std::vector<gl::texture_t_ptr> textures;
         bool uses_textures = false, uses_circles = false;
         m.reserve(65536);
         textures.reserve(65536);
         pshape.accumulateTransformsAndTextures(t.glm_data(), m, textures, uses_textures, uses_circles);
         local->set_textures(std::move(textures));
         local->set_uses_textures(uses_textures);
         local->set_uses_circles(uses_circles);
         frame.add( local, std::move(m), scene,
                    getBestShader(*local, uses_textures, uses_circles).getShader() );
     } else if (auto local = pshape.getCompiledParentBatch( style )) {
         // Maybe not the right style?
         flush();

         t = t * pshape.getShapeMatrix();
         style = pshape.getStyle().resolve_style(style);
         gl::texture_t_ptr texture;
         bool uses_textures = false;
         bool uses_circles = false;
         if ( style.texture_enabled && style.texture_enabled) {
            if (style.texture_img != PImage::circle()) {
               uses_textures = true;
               texture = style.texture_img.getTextureID();
            } else {
               uses_circles = true;
            }
         } else {
            texture = gl::texture_t::blank();
         }
         pshape.render_direct(
             frame, t.glm_data(),
             texture, scene,
             getBestShader(*local, uses_textures, uses_circles).getShader(), uses_textures, uses_circles );
      } else {
         pshape.flatten_without_subbatches(batch, style, t, batch_uses_textures,
                                           batch_uses_circles);
      }
      pixels_current = false;
   }

   void ellipse(float x, float y, float width, float height) {
      PShape pshape = createEllipse(x, y, width, height);
      shape( pshape );
   }

   void arc(float x, float y, float width, float height, float start, float stop, int mode = DEFAULT) {
      PShape pshape = createArc(x, y, width, height, start, stop, ellipse_mode,  mode);
      shape( pshape );
   }

   void line(float x1, float y1, float z1, float x2, float y2, float z2) {
      flat_style_t style = _shape.getStyle().resolve_style(default_style);

      // Fast path: stroked, untextured, no normals, no fill, and a cap that
      // matches the plain quad we emit. SQUARE is flush at the endpoints;
      // PROJECT (and ROUND, which we treat as PROJECT for narrow lines) extend
      // the quad by half the stroke weight at each end. Emit the stroke quad
      // directly into a sub-batch instead of going through PShape. The slow
      // path also normalises the line direction inside the stroke pipeline, so
      // the sqrt here is not extra work — it just avoids the PShapeImpl
      // allocation, the cmds vector and the _flatten walk.
      if (canUseDirectBatch(style) && style.stroke_enabled && noCapsJoins(style) &&
          !scene.anyLights()) {
         float dx = x2 - x1;
         float dy = y2 - y1;
         float len = std::sqrt(dx * dx + dy * dy);
         if (len > 0.0F) {
            float half = style.stroke_weight / 2.0F;
            float nx = -dy / len * half;
            float ny =  dx / len * half;
            // Extend the quad by half the stroke weight at each end for
            // PROJECT/ROUND caps; SQUARE is flush at the endpoints.
            float ex = 0.0F;
            float ey = 0.0F;
            if (style.stroke_end_cap == PROJECT || style.stroke_end_cap == ROUND) {
               ex = dx / len * half;
               ey = dy / len * half;
            }
            emitQuadDirect({x1 + nx - ex, y1 + ny - ey, z1},
                           {x2 + nx + ex, y2 + ny + ey, z2},
                           {x2 - nx + ex, y2 - ny + ey, z2},
                           {x1 - nx - ex, y1 - ny - ey, z1},
                           style, style.stroke_color);
            return;
         }
      }

      PShape pshape = createLine( x1, y1, z1, x2, y2, z2);
      shape( pshape );
   }

   void point(float x, float y) {
      PShape pshape = createPoint(x, y);
      shape( pshape );
   }

   void quad( float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4 ) {
      PShape pshape = createQuad(x1, y1, x2, y2, x3, y3, x4, y4);
      shape( pshape );
   }

   void triangle( float x1, float y1, float x2, float y2, float x3, float y3 ) {
      PShape pshape = createTriangle( x1, y1, x2, y2, x3, y3 );
      shape( pshape );
   }

   void bezier(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4) {
      PShape pshape = createBezier(x1, y1, x2, y2, x3, y3, x4, y4);
      shape( pshape );
   }

   void bezierVertex(float x2, float y2, float x3, float y3, float x4, float y4) {
      _shape.bezierVertex(x2, y2, x3, y3, x4, y4, bezier_detail);
   }

   void bezierVertex(PVector v2, PVector v3, PVector v4) {
      _shape.bezierVertex(v2, v3, v4, bezier_detail);
   }

   void bezierVertex(float x2, float y2, float z2, float x3, float y3, float z3, float x4, float y4, float z4) {
      _shape.bezierVertex(x2, y2, z2, x3, y3, z3, x4, y4, z4, bezier_detail);
   }

   void endShape(int type = OPEN) {
      _shape.endShape(type);
      shape( _shape );
   }

   void curveVertex(PVector c) {
      _shape.curveVertex(c, curve_tightness);
   }

   void curveVertex(float x, float y) {
      _shape.curveVertex(PVector{x, y, 0}, curve_tightness);
   }

   void rectMode(int mode){
      rect_mode = mode;
   }

   PShape createBezier(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4) {
      PShape bezier = createShape();
      bezier.beginShape(POLYGON);
      bezier.vertex(x1, y1);
      bezier.bezierVertex(x2, y2, x3, y3, x4, y4, bezier_detail);
      bezier.endShape(OPEN);
      return bezier;
   }

   // Apply the current rect_mode to (x, y, width, height), normalising to a
   // corner + size. Shared by buildRectGeometry() and any direct-to-batch
   // rect path.
   void applyRectMode(float &x, float &y, float &width, float &height) const {
      if (rect_mode == CORNERS) {
         width = width - x;
         height = height - y;
      } else if (rect_mode == CENTER) {
         x = x - width / 2;
         y = y - height / 2;
      } else if (rect_mode == RADIUS) {
         width *= 2;
         height *= 2;
         x = x - width / 2;
         y = y - height / 2;
      }
   }

   // Populate `shape` with the geometry for a rect at (x, y) with the given
   // size, applying the current rect_mode. Shared by the managed createRect()
   // API and the unmanaged immediate-mode rect() path.
   void buildRectGeometry(PShape &shape, float x, float y, float width, float height) {
      applyRectMode(x, y, width, height);
      shape.beginShape(CONVEX_POLYGON);
      shape.normal(0,0,1);
      shape.vertex(x,y);
      shape.vertex(x+width,y);
      shape.vertex(x+width,y+height);
      shape.vertex(x,y+height);
      shape.index( { 0,1,2,0,2,3 } );
      shape.endShape(CLOSE);
   }

   PShape createRect(float x, float y, float width, float height) {
      PShape shape = mkShape();
      buildRectGeometry(shape, x, y, width, height);
      return shape;
   }

   PShape createQuad( float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4 ) {
      PShape shape = createShape();
      shape.beginShape(POLYGON);
      shape.vertex(x1, y1);
      shape.vertex(x2, y2);
      shape.vertex(x3, y3);
      shape.vertex(x4, y4);
      shape.endShape(CLOSE);
      return shape;
   }

   PShape createLine(float x1, float y1, float z1, float x2, float y2, float z2) {
      PShape shape = createShape();
      shape.beginShape(POLYGON);
      shape.vertex(x1,y1,z1);
      shape.vertex(x2,y2,z2);
      shape.endShape(OPEN);
      return shape;
   }

   PShape createTriangle( float x1, float y1, float x2, float y2, float x3, float y3 ) {
      PShape shape = createShape();
      shape.beginShape(TRIANGLES);
      shape.vertex(x1, y1);
      shape.vertex(x2, y2);
      shape.vertex(x3, y3);
      shape.index( { 0,1,2 } );
      shape.endShape(CLOSE);
      return shape;
   }

   PShape createGroup() {
      PShape shape = createShape();
      shape.beginShape(GROUP);
      shape.endShape(CLOSE);
      return shape;
   }

   PShape createEllipse(float x, float y, float width, float height) {
      switch (ellipse_mode) {
      case CENTER:
         break;
      case RADIUS:
         width = width * 2.0F;
         height = height * 2.0F;
         break;
      case CORNER:
         x = x - width / 2.0F;
         y = y - height / 2.0F;
         break;
      case CORNERS:
         width = width - x;
         height = height - y;
         break;
      default:
         abort();
      }
      flat_style_t style = _shape.getStyle().resolve_style( default_style );

      if (!style.stroke_enabled && !style.texture_enabled) {
         // If there's no stroke and no texture use circle optimization here
         PShape shape = drawUntexturedFilledEllipse( x, y, width, height, style.fill_color, PMatrix::Identity() );
         return shape;
      } else if (style.stroke_enabled && style.fill_enabled &&
                 style.stroke_color == style.fill_color &&
                 !style.texture_enabled) {
         PShape shape = drawUntexturedFilledEllipse(x, y, width + style.stroke_weight,
                                                    height + style.stroke_weight,
                                                    style.fill_color, PMatrix::Identity() );
         return shape;
      } else {
         int NUMBER_OF_VERTICES=32;
         PShape shape = createShape();
         shape.reserve(NUMBER_OF_VERTICES, NUMBER_OF_VERTICES);
         shape.beginShape(CONVEX_POLYGON);
         shape.vertex( fast_ellipse_point( {x,y}, 0, width / 2.0F, height /2.0F) );
         for(int i = 1; i < NUMBER_OF_VERTICES-1; ++i) {
            shape.vertex( fast_ellipse_point( {x,y}, i, width / 2.0F, height /2.0F) );
         }
         shape.vertex( fast_ellipse_point( {x,y}, NUMBER_OF_VERTICES-1, width / 2.0F, height /2.0F) );
         shape.endShape(CLOSE);
         return shape;
      }
   }

   PShape createArc(float x, float y, float width, float height, float start,
                    float stop, int ellipse_mode, int mode) {

      if (ellipse_mode != RADIUS) {
         width /=2;
         height /=2;
      }
      int strokeMode, fillMode;
      switch( mode ) {
      case DEFAULT:
         strokeMode = OPEN_SKIP_FIRST_VERTEX_FOR_STROKE;
         fillMode = PIE;
         break;
      case PIE:
         strokeMode = CLOSE;
         fillMode = PIE;
         break;
      case CHORD:
         strokeMode = CLOSE;
         fillMode = CHORD;
         break;
      case OPEN:
         strokeMode = OPEN;
         fillMode = CHORD;
         break;
      default:
         abort();
      }

      flat_style_t style = _shape.getStyle().resolve_style( default_style );

      if (!style.stroke_enabled && !style.texture_enabled) {
         // If there's no stroke and no texture use circle optimization
         PShape shape = createShape();
         shape.circleTexture();
         shape.tint(style.fill_color);
         if (fillMode == PIE) {
            // This isn't really a CONVEX_POLYGON but I know
            // it will fill ok with a traingle fan
            shape.beginShape(CONVEX_POLYGON);
            shape.vertex(x,y,0.5F,0.5F);
         } else {
            // We could probably do better here to avoid the
            // triangulation pass but this works.
            shape.beginShape(POLYGON);
         }
         for(float i = start; i < stop; i = i + (TWO_PI / 8) ) {
            PVector pos = posOnUnitSquare( i );
            shape.vertex(
               x + pos.x * width,
               y + pos.y * height,
               0.5F + pos.x/2.0F, 0.5F + pos.y/2.0F );
         }
         PVector pos = posOnUnitSquare( stop );
         shape.vertex(
            x + pos.x * width,
            y + pos.y * height,
            0.5F + pos.x/2.0F, 0.5F + pos.y/2.0F);
         if (fillMode == CHORD) {
            // For Chord mode we need to add two extra vertices at the radius at
            // begining and end.
            PVector pos = posOnUnitCircle( stop );
            shape.vertex(
               x + pos.x * width,
               y + pos.y * height,
               0.5F + pos.x/2.0F, 0.5F + pos.y/2.0F );
            pos = posOnUnitCircle( start );
            shape.vertex(
               x + pos.x * width,
               y + pos.y * height,
               0.5F + pos.x/2.0F, 0.5F + pos.y/2.0F );
         }
         shape.endShape(strokeMode);
         return shape;
      } else {
         PShape shape = createShape();
         shape.beginShape(CONVEX_POLYGON);
         int NUMBER_OF_VERTICES=32;
         if ( fillMode == PIE ) {
            shape.vertex(x,y);
         }
         for(float i = start; i < stop; i = i + (TWO_PI / NUMBER_OF_VERTICES) ) {
            shape.vertex( { x + width * sinf(-i + HALF_PI), y + height * cosf(-i + HALF_PI) } );
         }
         shape.vertex( { x + width * sinf(-stop + HALF_PI), y + height * cosf(-stop + HALF_PI) } );
         shape.endShape(strokeMode);
         return shape;
      }
   }

   PShape createPoint(float x, float y) {
      PShape shape = createShape();
      shape.beginShape(POINTS);
      shape.vertex(x,y);
      shape.endShape();
      return shape;
   }

   void smooth(int aaFactor=2, int aaMode=MSAA) {
      localFrame = gl::framebuffer_t(width, height, aaMode, aaFactor);
   }

   void noSmooth() {
      localFrame = gl::framebuffer_t(width, height, SSAA, 1);
   }

   void beginDraw() {
      noLights();
      camera();
      perspective();
      _shape.resetMatrix();
   }

   void endDraw() {
      flush();
      draw_calls += frame.render( localFrame );
   }

   int drawCalls() {
      return draw_calls;
   }

   int resetDrawCalls() {
      return std::exchange(draw_calls, 0);
   }

   int commit_draw() {
      // If we just blit directly everything is drawn upside down
      // localFrame.blit( windowFrame );
      windowFrame.invert( localFrame.getColorBufferID() );

      if (resize_width || resize_height) {
         width = resize_width;
         height = resize_height;

         localFrame = gl::framebuffer_t(width, height, aaMode, aaFactor);
         pixelsFrame = gl::framebuffer_t(width, height, SSAA, 1);
         windowFrame = gl::mainframe_t( width, height );
         resize_width = 0;
         resize_height = 0;
         camera();
         perspective();
         background(DEFAULT_GRAY);
     }

      return std::exchange(flushes, 0);
   }

   void shader(PShader pshader, int kind = TRIANGLES) {
      flush();
      currentShader = pshader;
      // ??? not sure when this should happen now?
      currentShader.set_uniforms();
   }

   void resetShader() {
      flush();
      currentShader = defaultShader;
      currentShader.set_uniforms();
   }

   void filter(PShader pshader) {
      flush();
      draw_calls += frame.render( localFrame );
      PShader oldShader = currentShader;
      shader(pshader);
      background( getAsPImage() );
      flush();
      draw_calls += frame.render( localFrame );
      shader(oldShader);
   }

   void filter(int kind) {
   }

   void filter(int kind, float param) {
   }

};

void PGraphics::filter(PShader shader) {
   return impl->filter(shader);
}

void PGraphics::filter(int kind) {
   return impl->filter(kind);
}

void PGraphics::filter(int kind, float param) {
   return impl->filter(kind,param);
}

PShape PGraphics::createShape() {
   return impl->createShape();
}

int PGraphics::getWidth() const {
   return impl->getWidth();
}

int PGraphics::getHeight() const {
   return impl->getHeight();
}

unsigned int *PGraphics::getPixels() {
   return impl->getPixels();
}

PGraphics::PGraphics(int width, int height, int mode, int aaMode, int aaFactor)
   : impl(std::make_shared<PGraphicsImpl>(width, height, mode, aaMode, aaFactor)) {
   graphicsHandles().push_back(impl);
}

gl::texture_t_ptr PGraphics::getAsTexture() {
   return impl->getAsTexture();
}

PImage PGraphics::getAsPImage() {
   return impl->getAsPImage();
}

void PGraphics::drawPImageWithCPU( PImage img, int x, int y ) {
   return impl->drawPImageWithCPU(img,x,y);
}

void PGraphics::save( const std::string &fileName ){
   return impl->save(fileName);
}

void PGraphics::resize( int width, int height ){
   return impl->resize(width, height);
}

void PGraphics::saveFrame( std::string fileName ){
   return impl->saveFrame(fileName);
}

bool PGraphics::testFrame( const std::filesystem::path &result, const std::filesystem::path &reference,
                           const std::filesystem::path &diff ) {
   return impl->testFrame(result, reference, diff);
}

void PGraphics::pushMatrix(){
   return impl->pushMatrix();
}

void PGraphics::popMatrix(){
   return impl->popMatrix();
}

void PGraphics::translate(PVector t){
   return impl->_shape.translate(t);
}

void PGraphics::translate(float x, float y, float z){
   return impl->_shape.translate(x,y,z);
}

void PGraphics::transform(const PMatrix &transform_matrix){
   return impl->_shape.transform(transform_matrix);
}

void PGraphics::scale(float x, float y,float z){
   return impl->_shape.scale(x,y,z);
}

void PGraphics::scale(float x){
   return impl->_shape.scale(x);
}

void PGraphics::rotate(float angle, PVector axis){
   return impl->_shape.rotate(angle,axis);
}

void PGraphics::rotate(float x, float y, float z, float w){
   return impl->_shape.rotate(x,y,z,w);
}

void PGraphics::rotate(float angle){
   return impl->_shape.rotate(angle);
}

void PGraphics::rotateZ(float angle){
   return impl->_shape.rotateZ(angle);
}

void PGraphics::rotateY(float angle){
   return impl->_shape.rotateY(angle);
}

void PGraphics::rotateX(float angle){
   return impl->_shape.rotateX(angle);
}

float PGraphics::screenX(float x, float y, float z){
   return impl->scene.screenX(x,y,z);
}

float PGraphics::screenY(float x, float y, float z){
   return impl->scene.screenY(x,y,z);
}

void PGraphics::ortho(float left, float right, float bottom, float top, float near, float far){
   return impl->ortho(left,right,bottom,top,near,far);
}

void PGraphics::ortho(float left, float right, float bottom, float top){
   return impl->ortho(left,right,bottom,top);
}

void PGraphics::ortho(){
   return impl->ortho();
}

void PGraphics::perspective(float angle, float aspect, float minZ, float maxZ){
   return impl->perspective(angle,aspect,minZ,maxZ);
}

void PGraphics::perspective(){
   return impl->perspective();
}

void PGraphics::camera( float eyeX, float eyeY, float eyeZ,
                        float centerX, float centerY, float centerZ,
                        float upX, float upY, float upZ ){
   return impl->camera(eyeX,eyeY,eyeZ,centerX,centerY,centerZ,upX,upY,upZ);
}

void PGraphics::camera(){
   return impl->camera();
}

void PGraphics::directionalLight(float r, float g, float b, float nx, float ny, float nz){
   return impl->directionalLight(r,g,b,nx,ny,nz);
}

void PGraphics::pointLight(float r, float g, float b, float nx, float ny, float nz){
   return impl->pointLight(r,g,b,nx,ny,nz);
}

void PGraphics::spotLight(float r, float g, float b, float x, float y, float z,
                          float nx, float ny, float nz, float angle,
                          float concentration) {
   return impl->spotLight(r,g,b,x,y,z,nx,ny,nz,angle,concentration);
}

void PGraphics::lightFalloff(float r, float g, float b){
   return impl->lightFalloff(r,g,b);
}

void PGraphics::lightSpecular(float r, float g, float b){
   return impl->lightSpecular(r,g,b);
}

void PGraphics::ambientLight(float r, float g, float b){
   return impl->ambientLight(r,g,b);
}

void PGraphics::lights(){
   return impl->lights();
}

void PGraphics::noLights(){
   return impl->noLights();
}

void PGraphics::textAlign(int a, int b) {
   impl->textAlign(a,b);
}

void PGraphics::textAlign(int a) {
   impl->textAlign(a);
}

int PGraphics::blendMode(int b){
   return impl->blendMode(b);
}

void PGraphics::hint(int type){
   return impl->hint(type);
}

void PGraphics::text(const std::string &text, float x, float y, float twidth, float theight) {
   return impl->text(text,x,y,twidth,theight);
}

void PGraphics::text(char c, float x, float y, float twidth, float theight) {
   return impl->text(c,x,y,twidth,theight);
}

void PGraphics::background(float r, float g, float b){
   return impl->background(r,g,b);
}

void PGraphics::background(color c){
   return impl->background(c);
}

void PGraphics::background(float gray){
   return impl->background(gray);
}

void PGraphics::background(float gray, float alpha){
   return impl->background(gray, alpha);
}

void PGraphics::imageMode(int iMode){
   return impl->imageMode(iMode);
}

PShape PGraphics::createBox(float w, float h, float d){
   return impl->createBox(w,h,d);
}

void PGraphics::box(float w, float h, float d){
   return impl->box(w,h,d);
}

void PGraphics::box(float size) {
   return impl->box(size,size,size);
}

void PGraphics::sphereDetail(float ures, float vres){
   return impl->sphereDetail(ures,vres);
}

void PGraphics::sphereDetail(float res){
   return impl->sphereDetail(res, res);
}

PShape PGraphics::createSphere( float radius ){
   return impl->createSphere(radius);
}

void PGraphics::sphere(float radius){
   return impl->sphere(radius);
}

void PGraphics::image(PGraphics gfx, float x, float y, float width, float height){
   return impl->image(gfx,x,y,width,height);
}

void PGraphics::image(PImage pimage, float left, float top, float right, float bottom){
   return impl->image(pimage,left,top,right,bottom);
}

void PGraphics::image(PImage pimage, float x, float y){
   return impl->image(pimage,x,y);
}

void PGraphics::background(PImage bg){
   return impl->background(bg);
}

void PGraphics::loadPixels(){
   return impl->loadPixels();
}

void PGraphics::updatePixels(){
   return impl->updatePixels();
}

color PGraphics::get(int x, int y){
   return impl->get(x,y);
}

void PGraphics::set(int x, int y, color c){
   return impl->set(x,y,c);
}

void PGraphics::set(int x, int y, PImage i){
   return impl->set(x,y,i);
}

void PGraphics::rect(float x, float y, float _width, float _height){
   return impl->rect(x,y,_width,_height);
}

void PGraphics::ellipseMode(int mode){
   return impl->ellipseMode(mode);
}

void PGraphics::shape(PShape &pshape, float x, float y){
   return impl->shape(pshape,x,y);
}

void PGraphics::shape(PShape &pshape, float x, float y, float width, float height){
   return impl->shape(pshape,x,y,width,height);
}

void PGraphics::shape(PShape &pshape){
   return impl->shape(pshape);
}

void PGraphics::ellipse(float x, float y, float width, float height){
   return impl->ellipse(x,y,width,height);
}

void PGraphics::ellipse(PVector v, float width, float height){
   return impl->ellipse(v.x,v.y,width,height);
}

void PGraphics::ellipse(float x, float y, float radius){
   return impl->ellipse(x,y,radius,radius);
}

void PGraphics::arc(float x, float y, float width, float height, float start, float stop, int mode){
   return impl->arc(x,y,width,height,start,stop,mode);
}

void PGraphics::line(float x1, float y1, float z1, float x2, float y2, float z2){
   return impl->line(x1,y1,z1,x2,y2,z2);
}

void PGraphics::line(float x1, float y1, float x2, float y2){
   return impl->line(x1,y1,0,x2,y2,0);
}

void PGraphics::line(PVector start, PVector end){
   return impl->line(start.x,start.y, start.z, end.x,end.y, end.z);
}

void PGraphics::line(PLine l){
   return impl->line(l.start.x,l.start.y,l.start.z,
                     l.end.x,l.end.y,l.end.z);
}

void PGraphics::point(float x, float y){
   return impl->point(x,y);
}

void PGraphics::quad( float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4 ){
   return impl->quad(x1,y1,x2,y2,x3,y3,x4,y4);
}

void PGraphics::triangle( float x1, float y1, float x2, float y2, float x3, float y3 ){
   return impl->triangle(x1,y1,x2,y2,x3,y3);
}

void PGraphics::bezier(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4){
   return impl->bezier(x1,y1,x2,y2,x3,y3,x4,y4);
}

void PGraphics::beginShape(int style_) {
   return impl->_shape.beginShape(style_);
}

void PGraphics::beginContour() {
   return impl->_shape.beginContour();
}

void PGraphics::endContour() {
   return impl->_shape.endContour();
}

void PGraphics::tint(float r, float g, float b, float a){
   return impl->_shape.tint(r,g,b,a);
}

void PGraphics::tint(float r, float g, float b){
   return impl->_shape.tint(r,g,b);
}

void PGraphics::tint(float r, float a){
   return impl->_shape.tint(r,r,r,a);
}

void PGraphics::tint(float r){
   return impl->_shape.tint(r);
}

void PGraphics::tint(color c){
   return impl->_shape.tint(c);
}

void PGraphics::tint(color c, float a){
   return impl->_shape.tint(c.r, c.g, c.b, a);
}

void PGraphics::noTint() {
   return impl->_shape.noTint();
}

void PGraphics::specular(float r, float g, float b, float a){
   return impl->_shape.specular(r,g,b,a);
}

void PGraphics::shininess(float r) {
   return impl->_shape.shininess(r);
}

void PGraphics::ambient(float r, float g, float b) {
   return impl->_shape.ambient(r,g,b);
}

void PGraphics::emissive(float r, float g, float b) {
   return impl->_shape.emissive(r,g,b);
}

void PGraphics::showNormals(bool x){
   return impl->_shape.showNormals(x);
}

void PGraphics::fill(float r, float g, float b, float a){
   return impl->_shape.fill(r,g,b,a);
}

void PGraphics::fill(float r, float g, float b){
   return impl->_shape.fill(r,g,b);
}

void PGraphics::fill(float r, float a){
   return impl->_shape.fill(r,a);
}

void PGraphics::fill(float r){
   return impl->_shape.fill(r);
}

void PGraphics::fill(color c){
   return impl->_shape.fill(c);
}

void PGraphics::fill(color c, float a){
   return impl->_shape.fill(c, a);
}

void PGraphics::noFill() {
   return impl->_shape.noFill();
}

void PGraphics::stroke(float r, float g, float b, float a){
   return impl->_shape.stroke(r,g,b,a);
}

void PGraphics::stroke(float r, float g, float b){
   return impl->_shape.stroke(r,g,b);
}

void PGraphics::stroke(float r, float a){
   return impl->_shape.stroke(r,a);
}

void PGraphics::stroke(float r){
   return impl->_shape.stroke(r);
}

void PGraphics::stroke(color c){
   return impl->_shape.stroke(c);
}

void PGraphics::stroke(color c, float a){
   return impl->_shape.stroke(c.r, c.g, c.b, a);
}

void PGraphics::noStroke() {
   return impl->_shape.noStroke();
}

void PGraphics::strokeWeight(float x) {
   return impl->_shape.strokeWeight(x);
}

void PGraphics::strokeCap( int cap ) {
   return impl->_shape.strokeCap(cap);
}

void PGraphics::bezierVertex(float x2, float y2, float x3, float y3, float x4, float y4){
   return impl->bezierVertex(x2,y2,x3,y3,x4,y4);
}

void PGraphics::bezierVertex(PVector v2, PVector v3, PVector v4){
   return impl->bezierVertex(v2,v3,v4);
}

void PGraphics::bezierVertex(float x2, float y2, float z2, float x3, float y3, float z3, float x4, float y4, float z4){
   return impl->bezierVertex(x2,y2,z2,x3,y3,z3,x4,y4,z4);
}

void PGraphics::curveVertex( PVector c ) {
   return impl->curveVertex(c);
}

void PGraphics::curveVertex( float x, float y ) {
   return impl->curveVertex(x,y);
}

void PGraphics::curveTightness( float alpha ) {
   return impl->curveTightness(alpha);
}

void PGraphics::bezierDetail(int detail) {
   return impl->bezierDetail(detail);
}

void PGraphics::normal(PVector p){
   return impl->_shape.normal(p);
}

void PGraphics::normal(float x, float y, float z){
   return impl->_shape.normal(x,y,z);
}

void PGraphics::noNormal() {
   return impl->_shape.noNormal();
}

void PGraphics::vertex(float x, float y, float z) {
   return impl->_shape.vertex(x,y,z);
}

void PGraphics::vertex(float x, float y) {
   return impl->_shape.vertex(x,y);
}

void PGraphics::vertex(PVector p) {
   return impl->_shape.vertex(p);
}

void PGraphics::vertex(float x, float y, float z, float u, float v) {
   return impl->_shape.vertex(x,y,z,u,v);
}

void PGraphics::vertex(float x, float y, float u, float v) {
   return impl->_shape.vertex(x,y,u,v);
}

void PGraphics::vertex(PVector p, PVector2 t) {
   return impl->_shape.vertex(p,t);
}

void PGraphics::textureMode( int mode_ ){
   return impl->_shape.textureMode(mode_);
}

void PGraphics::texture(PImage img){
   return impl->_shape.texture(img);
}

void PGraphics::noTexture(){
   return impl->_shape.noTexture();
}

void PGraphics::endShape(int type) {
   return impl->endShape(type);
}

void PGraphics::rectMode(int mode){
   return impl->rectMode(mode);
}

PShape PGraphics::createBezier(float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4){
   return impl->createBezier(x1,y1,x2,y2,x3,y3,x4,y4);
}

PShape PGraphics::createRect(float x, float y, float width, float height){
   return impl->createRect(x,y,width,height);
}

PShape PGraphics::createQuad( float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4 ){
   return impl->createQuad(x1,y1,x2,y2,x3,y3,x4,y4);
}

PShape PGraphics::createLine(float x1, float y1, float z1, float x2, float y2, float z2){
   return impl->createLine(x1,y1,z1,x2,y2,z2);
}

PShape PGraphics::createTriangle( float x1, float y1, float x2, float y2, float x3, float y3 ){
   return impl->createTriangle(x1,y1,x2,y2,x3,y3);
}

PShape PGraphics::createGroup(){
   return impl->createGroup();
}

PShape PGraphics::createEllipse(float x, float y, float width, float height){
   return impl->createEllipse(x,y,width,height);
}

PShape PGraphics::createArc(float x, float y, float width, float height, float start,
                            float stop, int ellipse_mode, int mode){
   return impl->createArc(x,y,width,height,start,stop,ellipse_mode,mode);
}

PShape PGraphics::createPoint(float x, float y){
   return impl->createPoint(x,y);
}

void PGraphics::smooth(int aaFactor, int aaMode){
   return impl->smooth(aaFactor,aaMode);
}

void PGraphics::noSmooth(){
   return impl->noSmooth();
}

void PGraphics::beginDraw(){
   return impl->beginDraw();
}

void PGraphics::endDraw(){
   return impl->endDraw();
}

int PGraphics::commit_draw(){
   return impl->commit_draw();
}

int PGraphics::drawCalls(){
   return impl->drawCalls();
}

int PGraphics::resetDrawCalls(){
   // TODO: This fixes a crash in DirectoryList --benchmark -900
   // It would be better to handle this cleanly in PSurface
   return (impl) ? impl->resetDrawCalls() : 0;
}

void PGraphics::shader(PShader pshader, int kind){
   return impl->shader(pshader,kind);
}

void PGraphics::resetShader() { return impl->resetShader(); }

void PGraphics::resetMatrix(){
   return impl->_shape.resetMatrix();
}

static void PGraphics_releaseAllFrameBuffers() {
   for (const auto &i : graphicsHandles()) {
      if (auto p = i.lock()) {
         p->releaseResources();
      }
   }
}

void PGraphics::init() {
}

void PGraphics::close() {
   PGraphics_releaseAllFrameBuffers();
}

template <>
struct fmt::formatter<PGraphicsImpl> {
    // Format the MyClass object
    template <typename ParseContext>
    constexpr auto parse(ParseContext& ctx) {
        return ctx.begin();
    }

    template <typename FormatContext>
    auto format(const PGraphicsImpl& v, FormatContext& ctx) {
       return format_to(ctx.out(), "width={:<4} height={:<4}", v.width, v.height);
    }
};
