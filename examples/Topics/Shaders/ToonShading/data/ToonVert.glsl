// Toon shader using per-pixel lighting. Based on the glsl 
// tutorial from lighthouse 3D:
// http://www.lighthouse3d.com/tutorials/glsl-tutorial/toon-shader-version-ii/

#define PROCESSING_LIGHT_SHADER

in int mindex;
uniform mat4 PVmatrix;
uniform mat4 Mmatrix[16];
uniform mat3 Nmatrix[16];

uniform vec3 lightNormal[8];
in vec3 position;

attribute vec3 normal;

varying vec3 vertNormal;
varying vec3 vertLightDir;

void main() {
  // Vertex in clip coordinates
  gl_Position = PVmatrix * Mmatrix[mindex] * vec4(position,1.0);

  // Normal vector in eye coordinates is passed
  // to the fragment shader
  vertNormal = normalize(Nmatrix[mindex] * normal);

  // Assuming that there is only one directional light.
  // Its normal vector is passed to the fragment shader
  // in order to perform per-pixel lighting calculation.
  vertLightDir = -lightNormal[0];
}