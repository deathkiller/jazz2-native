program Antialiasing;
// The interface drawn over the scene, premultiplied, its coverage is filtered along with the colors
variant OVERLAY;

uniform mat4 uProjectionMatrix;
uniform mat4 uViewMatrix;

uniform sampler2D uTexture : texture_unit(0);

layout (std140) uniform InstanceBlock
{
	mat4 modelMatrix;
	vec4 color;
	vec4 texRect;
	vec2 spriteSize;
};

varying vec2 vPixelCoords;
varying vec2 vTexSizeInv;

void vertex() {
	vec2 aPosition = vec2(1.0 - float(gl_VertexID >> 1), float(gl_VertexID % 2));
	vec4 position = vec4(aPosition.x * spriteSize.x, aPosition.y * spriteSize.y, 0.0, 1.0);

	gl_Position = uProjectionMatrix * uViewMatrix * modelMatrix * position;
	vPixelCoords = aPosition * texRect.xy + 0.5;
	vTexSizeInv = 1.0 / texRect.xy;
}

// Only the overlay filters the coverage too
#if OVERLAY
#define PIX vec4
#else
#define PIX vec3
#endif

PIX Fetch(vec2 uv) {
#if OVERLAY
	return texture(uTexture, uv);
#else
	return texture(uTexture, uv).rgb;
#endif
}

PIX cubicHermite(PIX A, PIX B, PIX C, PIX D, float t) {
	float t2 = t*t;
	float t3 = t*t*t;
	PIX a = -A/2.0 + (3.0*B)/2.0 - (3.0*C)/2.0 + D/2.0;
	PIX b = A - (5.0*B)/2.0 + 2.0*C - D / 2.0;
	PIX c = -A/2.0 + C/2.0;
	PIX d = B;
	return a*t3 + b*t2 + c*t + d;
}

void fragment() {
	vec2 frac = fract(vPixelCoords);
	vec2 pixel = floor(vPixelCoords) * vTexSizeInv - vec2(vTexSizeInv * 0.5);
	vec2 vTexSizeInv2 = 2.0 * vTexSizeInv;

	PIX C00 = Fetch(pixel + vec2(-vTexSizeInv.x, -vTexSizeInv.y));
	PIX C10 = Fetch(pixel + vec2(0.0, -vTexSizeInv.y));
	PIX C20 = Fetch(pixel + vec2(vTexSizeInv.x, -vTexSizeInv.y));
	PIX C30 = Fetch(pixel + vec2(vTexSizeInv2.x, -vTexSizeInv.y));

	PIX C01 = Fetch(pixel + vec2(-vTexSizeInv.x, 0.0));
	PIX C11 = Fetch(pixel + vec2(0.0, 0.0));
	PIX C21 = Fetch(pixel + vec2(vTexSizeInv.x, 0.0));
	PIX C31 = Fetch(pixel + vec2(vTexSizeInv2.x, 0.0));

	PIX C02 = Fetch(pixel + vec2(-vTexSizeInv.x , vTexSizeInv.y));
	PIX C12 = Fetch(pixel + vec2(0.0, vTexSizeInv.y));
	PIX C22 = Fetch(pixel + vec2(vTexSizeInv.x , vTexSizeInv.y));
	PIX C32 = Fetch(pixel + vec2(vTexSizeInv2.x, vTexSizeInv.y));

	PIX C03 = Fetch(pixel + vec2(-vTexSizeInv.x, vTexSizeInv2.y));
	PIX C13 = Fetch(pixel + vec2(0.0, vTexSizeInv2.y));
	PIX C23 = Fetch(pixel + vec2(vTexSizeInv.x, vTexSizeInv2.y));
	PIX C33 = Fetch(pixel + vec2(vTexSizeInv2.x, vTexSizeInv2.y));

	PIX CP0X = cubicHermite(C00, C10, C20, C30, frac.x);
	PIX CP1X = cubicHermite(C01, C11, C21, C31, frac.x);
	PIX CP2X = cubicHermite(C02, C12, C22, C32, frac.x);
	PIX CP3X = cubicHermite(C03, C13, C23, C33, frac.x);

	PIX result = cubicHermite(CP0X, CP1X, CP2X, CP3X, frac.y);
#if OVERLAY
	// The curve may overshoot; colors aren't limited by the coverage, light drawn additively has none
	COLOR = clamp(result, vec4(0.0), vec4(1.0));
#else
	COLOR = vec4(result, 1.0);
#endif
}
