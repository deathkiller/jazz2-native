// The colors of the 16-bit renderer of JJ2+: 5, 6 and 5 bits per channel with its ordered dither of 8x8 pixels - one matrix,
// read for each channel from its own place, so the channels don't step together and it shows as fine grain rather than as a
// pattern (measured in JJ2+, from the top left of the view)
#if !SOFTWARE_RENDERER && !LOW_POWER_GPU
// Steps of each channel
#define DITHER_LEVELS vec3(31.0, 63.0, 31.0)

// The rows of the matrix, values from 0 to 15, two columns in each component (the even one + 16 * the odd one)
#define DITHER_ROW0 vec4(176.0, 226.0, 192.0, 243.0)
#define DITHER_ROW1 vec4(55.0, 106.0, 72.0, 123.0)
#define DITHER_ROW2 vec4(209.0, 192.0, 226.0, 193.0)
#define DITHER_ROW3 vec4(89.0, 72.0, 106.0, 89.0)
#define DITHER_ROW4 vec4(176.0, 227.0, 176.0, 227.0)
#define DITHER_ROW5 vec4(72.0, 106.0, 55.0, 106.0)
#define DITHER_ROW6 vec4(210.0, 193.0, 210.0, 192.0)
#define DITHER_ROW7 vec4(105.0, 89.0, 89.0, 72.0)

// The value of the matrix in a row and a column, from 0 to 7 each
float ditherMatrix(float row, float column) {
	float rowBit0 = mod(row, 2.0);
	float rowBit1 = mod(floor(row * 0.5), 2.0);
	vec4 upper = mix(mix(DITHER_ROW0, DITHER_ROW1, rowBit0), mix(DITHER_ROW2, DITHER_ROW3, rowBit0), rowBit1);
	vec4 lower = mix(mix(DITHER_ROW4, DITHER_ROW5, rowBit0), mix(DITHER_ROW6, DITHER_ROW7, rowBit0), rowBit1);
	vec4 pairs = mix(upper, lower, step(4.0, row));
	float pair = dot(pairs, step(abs(vec4(floor(column * 0.5)) - vec4(0.0, 1.0, 2.0, 3.0)), vec4(0.5)));
	float odd = floor(pair / 16.0);
	return (mod(column, 2.0) > 0.5 ? odd : pair - odd * 16.0);
}

// How far each channel of a pixel is pushed toward its next step, from 0 to 15/16 of one (7/8 in green), @p pixel is its place in
// the pattern - mod(gl_FragCoord.xy, 8.0) taken at the full precision of gl_FragCoord
vec3 ditherOffsets(vec2 pixel) {
	pixel = floor(pixel);
	float shiftedRow = mod(pixel.y + 5.0, 8.0);
	float red = mod(ditherMatrix(shiftedRow, mod(pixel.x + 3.0, 8.0)) + 12.0, 16.0);
	float green = floor(mod(ditherMatrix(shiftedRow, mod(pixel.x + 1.0, 8.0)) + 9.0, 16.0) * 0.5);
	float blue = mod(ditherMatrix(pixel.y, pixel.x) + 3.0, 16.0);
	return vec3(red / 16.0, green / 8.0, blue / 16.0);
}

// Any color reduced to the steps with the dither, a color already in them stays as it is
vec3 reduceColors(vec3 rgb, vec2 pixel) {
	return floor(rgb * DITHER_LEVELS + ditherOffsets(pixel)) / DITHER_LEVELS;
}

// The steps of a color from its 8 bits per channel with the dither, as JJ2+ reduces what it dithers
vec3 ditherToSteps(vec3 rgb, vec2 pixel) {
	return min(floor(floor(rgb * 255.0 + vec3(0.5)) / vec3(8.0, 4.0, 8.0) + ditherOffsets(pixel)), DITHER_LEVELS);
}

// The steps of a color from its 8 bits per channel without a dither, as JJ2+ reduces anything it doesn't dither
vec3 truncateToSteps(vec3 rgb) {
	return floor(floor(rgb * 255.0 + vec3(0.5)) / vec3(8.0, 4.0, 8.0));
}

// A color cut down to the steps without a dither
vec3 truncateColorBytes(vec3 rgb) {
	return truncateToSteps(rgb) / DITHER_LEVELS;
}
#endif
