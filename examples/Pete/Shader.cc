#include "processing_pshader_builder.h"

PShader basic;

// GLSL_Output vTindex  { GLSL_Type::INT,  "vTindex",   GLSL_Interpolation::FLAT   };
// GLSL_Output vTexture { GLSL_Type::VEC2, "vTexture",  GLSL_Interpolation::SMOOTH };
// GLSL_Output vColor   { GLSL_Type::VEC4, "vColor",    GLSL_Interpolation::SMOOTH };
// GLSL_Output vNormal  { GLSL_Type::VEC3, "vNormal",   GLSL_Interpolation::SMOOTH };
// GLSL_Output vPosition{ GLSL_Type::VEC4, "vPosition", GLSL_Interpolation::SMOOTH };

void setup() {
   size(800, 600);

   GLSL_Input position{GLSL_Type::VEC3, "position", GLSL_Interpolation::NONE };
   GLSL_Input color {GLSL_Type::VEC4, "color", GLSL_Interpolation::NONE };
   GLSL_Input mIndex {GLSL_Type::INT, "mindex", GLSL_Interpolation::NONE };
   GLSL_Output vertColor{GLSL_Type::VEC4, "vertColor", GLSL_Interpolation::SMOOTH };
   GLSL_Output gl_Position{GLSL_Type::VEC4, "gl_Position", GLSL_Interpolation::SMOOTH };
   GLSL_Uniform pvMatrix{GLSL_Type::MAT4, "PVmatrix",  1};
   GLSL_Uniform mMatrix{GLSL_Type::MAT4, "Mmatrix",  16};
   GLSL_Function vec4{"vec4"};

   Shader basicVertex {{
         gl_Position = pvMatrix * mMatrix[mIndex] * vec4(position,1.0f) ,
         vertColor = color,
      }};

   GLSL_Input vertColor2{GLSL_Type::VEC4, "vertColor", GLSL_Interpolation::SMOOTH };
   GLSL_Output fragColor{GLSL_Type::VEC4, "fragColor", GLSL_Interpolation::NONE };

   Shader basicFragment {{
         fragColor = vertColor2
      }};

   std::string basicVertexShader = basicVertex.print();
   std::string basicFragmentShader = basicFragment.print();

   fmt::print("Vertex Shader:\n\n{}\n\n\nFragment Shader:\n\n{}\n", basicVertexShader, basicFragmentShader);
   basic = PShader(0, basicVertexShader.c_str(), basicFragmentShader.c_str());
   shader(basic);

   noStroke();
   colorMode(RGB, 1);
}

float xmag, ymag = 0;
float newXmag, newYmag = 0;

void draw()  {
  background(0.5);

  pushMatrix();
  translate(width/2, height/2, -30);

  newXmag = (float)mouseX/float(width) * TWO_PI;
  newYmag = (float)mouseY/float(height) * TWO_PI;

  float diff = xmag-newXmag;
  if (abs(diff) >  0.01) {
    xmag -= diff/4.0;
  }

  diff = ymag-newYmag;
  if (abs(diff) >  0.01) {
    ymag -= diff/4.0;
  }

  rotateX(-ymag);
  rotateY(-xmag);

  scale(90);
  beginShape(QUADS);

  fill(0, 1, 1); vertex(-1,  1,  1);
  fill(1, 1, 1); vertex( 1,  1,  1);
  fill(1, 0, 1); vertex( 1, -1,  1);
  fill(0, 0, 1); vertex(-1, -1,  1);

  fill(1, 1, 1); vertex( 1,  1,  1);
  fill(1, 1, 0); vertex( 1,  1, -1);
  fill(1, 0, 0); vertex( 1, -1, -1);
  fill(1, 0, 1); vertex( 1, -1,  1);

  fill(1, 1, 0); vertex( 1,  1, -1);
  fill(0, 1, 0); vertex(-1,  1, -1);
  fill(0, 0, 0); vertex(-1, -1, -1);
  fill(1, 0, 0); vertex( 1, -1, -1);

  fill(0, 1, 0); vertex(-1,  1, -1);
  fill(0, 1, 1); vertex(-1,  1,  1);
  fill(0, 0, 1); vertex(-1, -1,  1);
  fill(0, 0, 0); vertex(-1, -1, -1);

  fill(0, 1, 0); vertex(-1,  1, -1);
  fill(1, 1, 0); vertex( 1,  1, -1);
  fill(1, 1, 1); vertex( 1,  1,  1);
  fill(0, 1, 1); vertex(-1,  1,  1);

  fill(0, 0, 0); vertex(-1, -1, -1);
  fill(1, 0, 0); vertex( 1, -1, -1);
  fill(1, 0, 1); vertex( 1, -1,  1);
  fill(0, 0, 1); vertex(-1, -1,  1);

  endShape();

  popMatrix();
}
