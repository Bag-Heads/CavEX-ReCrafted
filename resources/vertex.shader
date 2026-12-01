#version 110

uniform mat4 mv;
uniform mat4 proj;
uniform mat4 texm;

uniform bool enable_lighting;
uniform float lighting[256];

attribute vec3 a_pos;
attribute vec4 a_color;
attribute vec2 a_texcoord;
attribute vec2 a_light;

varying vec3 v_pos;
varying vec4 v_color;
// SEASONAL leaf lights: the same colour WITHOUT the biome tint (light only),
// for the texels the tint mask marks. Equal to v_color for untinted geometry.
varying vec4 v_untinted;
varying vec2 v_texcoord;

void main() {
	if(enable_lighting) {
		// Grayscale light (day/night LUT) modulated by the per-vertex biome
		// tint in a_color. Untinted geometry feeds a constant white a_color, so
		// this stays identical to plain lighting there.
		v_color = vec4(vec3(lighting[int(a_light.x) + int(a_light.y) * 16])
						   * a_color.rgb,
					   1.0);
		v_untinted = vec4(vec3(lighting[int(a_light.x) + int(a_light.y) * 16]),
						  1.0);
	} else {
		v_color = a_color;
		v_untinted = a_color;
	}

	v_pos = a_pos;
	v_texcoord = (texm * vec4(a_texcoord, 0.0, 1.0)).xy;
	gl_Position = proj * mv  * vec4(a_pos, 1.0);
}
