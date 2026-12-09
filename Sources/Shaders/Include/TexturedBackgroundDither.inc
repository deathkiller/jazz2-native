// The DITHER variant of a textured background: drawn as the 16-bit renderer of JJ2+ draws it, a texel of the texture unfiltered
// in the colors of Dither565.inc - a sky dithered from the 8 bits of each channel (at most 247), a tunnel, a cylinder and a wave
// only cut down to the steps
#if DITHER && !SOFTWARE_RENDERER && !LOW_POWER_GPU
#include "Dither565.inc"

// Texels across and down the texture
#define DITHER_TEXTURE_SIZE 256.0

// The texel a position in the texture falls in
vec4 textureTexel(vec2 texturePos) {
	return texture(TEXTURE, (floor(texturePos * DITHER_TEXTURE_SIZE) + vec2(0.5)) / DITHER_TEXTURE_SIZE);
}

// A color of a sky reduced to the steps with the dither, from its 8 bits per channel - a tunnel, a cylinder and a wave take
// truncateColorBytes() instead
vec3 reduceTexelColors(vec3 rgb, vec2 pixel) {
	return ditherToSteps(min(rgb, vec3(247.0 / 255.0)), pixel) / DITHER_LEVELS;
}
#endif
