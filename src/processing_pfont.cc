#include "processing_pfont.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include "processing_math.h"
#include "processing_pimage.h"

#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <fmt/core.h>

static FT_Library ft;

static PShape buildPShapeFromFace(FT_Face face, char c);

class PFontImpl {

public:
   const char *name;
   int size;
   FT_Face face;

   std::map<char,PShape> glyphs;
   std::map<char,float> m_advance;

   PShape &glyph( char x ) {
      if (glyphs.find(x) == glyphs.end()) {
         glyphs.emplace(x, buildPShapeFromFace( face, x ));
         m_advance[x] = face->glyph->advance.x;
      }
      return glyphs.find(x)->second;
   }

   int em_size() const {
      return face->units_per_EM;
   }

   float advance(char x) const {
      return m_advance.at(x);
   }

   PVector getKerning(char prev, char next, FT_UInt mode) const {
      FT_Vector kerning;
      FT_Get_Kerning( face,
                      FT_Get_Char_Index(face,prev),
                      FT_Get_Char_Index(face,next),
                      mode, &kerning);
      return { (float)kerning.x, (float)kerning.y };
   }

   std::unordered_map<std::string, PImage> words;

   PFontImpl() : name(nullptr), size(0) {}

   PFontImpl(const char *name_, int size_);

   ~PFontImpl() {
      if (size)
         releaseFace();
   }

   void releaseFace() {
      name = nullptr;
      size = 0;
      FT_Done_Face(face);
   }

   PShape render_as_pshape(std::string_view text);
   PImage render_as_pimage(std::string_view text);

   float textAscent() const;
   float textDescent() const;
   float textWidth(std::string_view text);
};


static std::map<std::string, std::string> fontFileMap;

static void bezierVertexQuadratic(PVector control, PVector anchor2, std::vector<PVector> &out) {
   float anchor1_x = out.back().x;
   float anchor1_y = out.back().y;
   // Choose the number of segments based on the length of the control
   // polygon so short segments don't get over-tessellated while long
   // ones stay smooth. Clamp to a reasonable range.
   auto dist = [](const PVector &a, const PVector &b) {
      float dx = a.x - b.x;
      float dy = a.y - b.y;
      return std::sqrt(dx * dx + dy * dy);
   };
   float approx_len = dist(control, PVector(anchor1_x, anchor1_y))
                    + dist(anchor2, control);
   int segments = static_cast<int>(approx_len / 2.0F);
   segments = std::clamp(segments, 4, 32);
   for (int i = 1; i <= segments; ++i) {
      float t = static_cast<float>(i) / segments;
      // Compute the Bezier curve points
      float x = bezierPointQuadratic( anchor1_x, control.x, anchor2.x, t );
      float y = bezierPointQuadratic( anchor1_y, control.y, anchor2.y, t );
      out.emplace_back( x, y );
   }
}

static PShape buildPShapeFromFace(FT_Face face, char c) {
   // Load and unpack FT glyph outline data
   if (FT_Load_Char(face, c, FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING | FT_LOAD_NO_SCALE))
   {
      fmt::print("Failed to load glyph for character: {}\n",c);
      abort();
   }
   FT_Outline outline = face->glyph->outline;
   FT_Vector* points = outline.points;
   unsigned char* tags = outline.tags;
   int numPoints = outline.n_points;

   // Create our PShape for this glyph
   PShape glyph_shape = mkShape();
   glyph_shape.beginShape(POLYGON);
   int vertex_index = 0;
   for (int i = 0 ; i < outline.n_contours ; i ++) {
      std::optional<PVector> prev_control;
      std::vector<PVector> contour;

      for (; vertex_index <= outline.contours[i] ; ++vertex_index) {
         // Check if it's an 'on' point (start or end of a contour)
         PVector pos{(float)points[vertex_index].x, -(float)points[vertex_index].y};
         bool anchor = tags[vertex_index] & 1;
         if (anchor && !prev_control) {
            contour.push_back(pos);
         } else if (anchor && prev_control) {
            bezierVertexQuadratic( prev_control.value(), pos, contour);
            prev_control.reset();
         } else if (!anchor && !prev_control) {
            prev_control = pos;
         } else { // if (!anchor && prev_control)
            PVector anchor = ( pos + prev_control.value() ) / 2;
            bezierVertexQuadratic( prev_control.value(), anchor, contour);
            prev_control = pos;
         }
      }
      if (prev_control) {
         bezierVertexQuadratic( prev_control.value(), contour[0], contour );
      }

      glyph_shape.beginContour();
      for (auto &v : contour ) {
         glyph_shape.vertex( v );
      }
      glyph_shape.endContour();
   }
   glyph_shape.endShape();
   return glyph_shape;
}


static void search_directory(const std::string& path, const std::string& suffix) {
   // The directory is optional (e.g. the user-supplied "data" folder may not
   // exist). Use the non-throwing iterator overload so a missing or
   // unreadable directory is skipped instead of throwing.
   std::error_code ec;
   std::filesystem::recursive_directory_iterator it(path, ec), end;
   if (ec) {
      return;
   }
   for (; it != end; it.increment(ec)) {
      if (ec) {
         break;
      }
      const auto& entry = *it;
      if (!entry.is_directory() && entry.path().extension() == suffix) {
         fontFileMap[entry.path().filename().string()] = entry.path().string();
      }
   }
}

std::vector<std::string>  PFont::list() {
#ifdef _WIN32
   std::string path_to_search = "C:\\Windows\\Fonts";
#else
   std::string path_to_search = "/usr/share/fonts/truetype";
#endif
   std::string suffix_to_find = ".ttf";
   search_directory(path_to_search, suffix_to_find);
   path_to_search = "data";
   search_directory(path_to_search, suffix_to_find);
   std::vector<std::string> keys;
   keys.reserve(fontFileMap.size());
   for (auto const& [key, value] : fontFileMap) {
      keys.push_back(key);
   }
   if (keys.size() == 0) {
      abort();
   };
   return keys;
}


PFontImpl::PFontImpl(const char *name_, int size_) : name(name_), size(size_) {
   if (fontFileMap.size() == 0) {
      PFont::list();
   }
   const auto *const fontPath = fontFileMap[name].c_str();
   if (FT_New_Face(ft, fontPath, 0, &face) != 0) {
      fmt::print("Failed to load face\n");
      fmt::print("FT_New_Face failed: {},{}\n", name, size);
      abort();
   }
   if (FT_Set_Pixel_Sizes(face,0, size)) {
      fmt::print("Failed to set size\n");
      abort();
   }
}

PShape PFontImpl::render_as_pshape(std::string_view text) {
   PShape group = mkShape();
   group.beginShape(GROUP);
   // TODO: This translate draws the font to the right and underneath
   // the point requested like other draw commands.
   group.translate( 0, size, 0);
   // Font is font.em_size() virtual units tall and
   // we want it to be size units tall.
   float scale_factor = (0.0F + size) / em_size();
   group.scale( scale_factor );
   float x = 0;
   float y = 0;
   char prev = 0;
   for ( auto c : text ) {
      if (c == '\n') {
         x = 0;
         y += face->size->metrics.height/64.0F / ( scale_factor );
         prev = 0;
      } else {
         if (prev) {
            // Advances here are unscaled font units, so use unscaled kerning.
            x += getKerning(prev, c, FT_KERNING_UNSCALED).x;
         }
         auto shape = glyph(c).copy();
         shape.translate( x, y, 0 );
         group.addChild( shape );
         x += advance(c);
         prev = c;
      }
   }
   group.endShape();
   return group;
}

float PFontImpl::textAscent() const {
   return face->size->metrics.ascender / 64.0F;
}

float PFontImpl::textDescent() const {
   return face->size->metrics.descender / 64.0F;
}

float PFontImpl::textWidth(std::string_view text) {
  return render_as_pimage(text).width;
}

PImage PFontImpl::render_as_pimage(std::string_view text_) {

   std::string text = std::string(text_);
   auto existing = words.find( text );
   if ( existing != words.end() ) {
      return existing->second;
   }

   // Get the width and height of the bitmap. This pass must apply the same
   // kerning as the drawing pass below, otherwise the computed width is too
   // small and kerned pairs (e.g. "AV", "LT") get clipped. We also track the
   // minimum x, which can be negative when kerning pulls a glyph left, so the
   // image can be shifted to keep the leftmost ink visible.
   int width = 0;
   int height = 0;
   int minX = 0;
   {
      int x = 0; // Current X position
      int y = 0; // Current Y position
      char prev = 0;

      for (size_t i = 0; text[i] != '\0'; i++) {
         if (text[i] == '\n') {
            x = 0;
            y += face->size->metrics.height;
            prev = 0;
         } else {
            if (prev) {
               x += static_cast<int>(getKerning(prev, text[i], FT_KERNING_DEFAULT).x);
            }
            FT_Load_Char(face, text[i], FT_LOAD_RENDER);
            auto baseline_offset = (face->size->metrics.ascender);

            int oX = (x/64) + face->glyph->bitmap_left;
            int oY = (baseline_offset/64) + (y/64) - face->glyph->bitmap_top;

            int destY = oY + face->glyph->bitmap.rows;
            height = std::max( destY, height );
            int destX = oX + face->glyph->bitmap.width;
            width = std::max( destX, width );
            minX = std::min( oX, minX );

            x += face->glyph->advance.x;
            prev = text[i];
         }
      }
   }

   // Shift everything right by -minX so negative-x ink isn't clipped.
   int x_offset = -minX;
   width += x_offset;

   PImage image = createImage(width, height, CLAMP);

   // Makesure texture is clear
   std::fill( image._pixels(), image._pixels() + (width * height), 0);

   int x = 0; // Current X position
   int y = 0; // Current Y position
   char prev = 0;

   for (size_t i = 0; text[i] != '\0'; i++) {
      if (text[i] == '\n') {
         x = 0;
         y += face->size->metrics.height;
         prev = 0;
      } else {
         if (prev) {
            // Advances here are 26.6 fixed-point, so use default (scaled)
            // kerning with no extra scaling.
            x += static_cast<int>(getKerning(prev, text[i], FT_KERNING_DEFAULT).x);
         }
         FT_Load_Char(face, text[i], FT_LOAD_RENDER);

         auto baseline_offset = (face->size->metrics.ascender);

         int oX = (x/64) + face->glyph->bitmap_left + x_offset;
         int oY = (baseline_offset/64) + (y/64) - face->glyph->bitmap_top;

         // Render the text into the PImage
         for (int row = 0; row < face->glyph->bitmap.rows; row++) {
            int destY = oY + row;
            for (int col = 0; col < face->glyph->bitmap.width; col++) {
               int destX = oX + col;
               int srcIndex = col + row * face->glyph->bitmap.pitch;
               int destIndex = destX + destY * width;
               unsigned char alpha = face->glyph->bitmap.buffer[srcIndex];
               // Skip fully transparent pixels so a glyph's bounding box
               // doesn't erase ink from an overlapping (kerned) neighbour.
               // Guard both bounds: destX/destY can be negative when kerning
               // pulls a glyph left of the image origin.
               if (alpha != 0 && destX >= 0 && destY >= 0 &&
                   destX < width && destY < height) {
                  image.pixels[destIndex] = color( 255,255,255, alpha);
               }
            }
         }

         // Advance to the next position
         x += face->glyph->advance.x;
         prev = text[i];
      }
   }
   words[text] = image;
   return image;
}

PFont currentFont;

void textFont(PFont font) {
   currentFont = font;
}

void textSize(int size) {
   currentFont = createFont(currentFont.getName(), size);
}


static std::vector<std::shared_ptr<PFontImpl>> &fontHandles() {
   static std::vector<std::shared_ptr<PFontImpl>> handles;
   return handles;
}

static void PFont_releaseAllFonts() {
   for (const auto &i : fontHandles()) {
      i->releaseFace();
   }
}

PFont createFont(const char *name, int size) {
   if (fontHandles().size() > 256) {
      PFont_releaseAllFonts();
      fontHandles().clear();
   }

   for (const auto &p : fontHandles()) {
      if (strcmp(name, p->name) == 0 && size == p->size) {
         return {p};
      }
   }
   return {name, size};
}


void PFont::init() {
   FT_Error err = FT_Init_FreeType(&ft);
   if (err != 0) {
      fmt::print("Failed to initialize FreeType\n");
      abort();
   }
   FT_Int major, minor, patch;
   FT_Library_Version(ft, &major, &minor, &patch);
}


void PFont::close() {
   PFont_releaseAllFonts();
   FT_Done_FreeType(ft);
}

PFont::PFont() = default;

PFont::~PFont() = default;

PFont::PFont(const char *name_, int size_)
   : impl(std::make_shared<PFontImpl>(name_,size_)) {
  fontHandles().push_back( impl );
}

PFont::PFont(std::shared_ptr<PFontImpl> _impl)
   : impl(std::move(_impl)) {
}

const char *PFont::getName() const {
   return impl->name;
}

PShape PFont::render_as_pshape(std::string_view text) const {
   return impl->render_as_pshape(text);
}

PImage PFont::render_as_pimage(std::string_view text) {
   return impl->render_as_pimage(text);
}

float PFont::textAscent() const {
   return impl->textAscent();
}

float PFont::textDescent() const {
   return impl->textDescent();
}

float PFont::textWidth(std::string_view text) {
   return impl->textWidth(text);
}
