program EffectsMesh;
variant DITHER;

uniform mat4 uProjectionMatrix;
uniform mat4 uViewMatrix;

layout (std140) uniform InstanceBlock
{
	mat4 modelMatrix;
	vec4 color;
	vec4 texRect;
	vec2 spriteSize;
};

attribute vec2 aPosition;
attribute vec2 aTexCoords;
attribute vec4 aColor;

// Zero inside a solid shape, -1 to 1 across a soft one (see Effects::EffectSystem)
varying vec2 vShape;
varying vec4 vColor;

void vertex() {
	gl_Position = uProjectionMatrix * uViewMatrix * modelMatrix * vec4(aPosition.x, aPosition.y, 0.0, 1.0);
	vShape = aTexCoords;
	vColor = aColor;
}

#if DITHER
float bayer2(vec2 pixel) {
	pixel = floor(pixel);
	return fract(pixel.x * 0.5 + pixel.y * pixel.y * 0.75);
}

float bayer4(vec2 pixel) {
	return bayer2(pixel * 0.5) * 0.25 + bayer2(pixel);
}
#endif

void fragment() {
	float falloff = clamp(1.0 - dot(vShape, vShape), 0.0, 1.0);
	float alpha = vColor.a * falloff * falloff;
#if DITHER
	// Colors in twelve steps per channel with an ordered pattern between them, the translucency stays smooth
	vec3 rgb = floor(vColor.rgb * 12.0 + bayer4(mod(gl_FragCoord.xy, 4.0))) * (1.0 / 12.0);
	COLOR = vec4(min(rgb, vec3(1.0)), alpha);
#else
	COLOR = vec4(vColor.rgb, alpha);
#endif
}
